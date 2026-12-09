#include "GfxRenderer.h"

#include <BidiUtils.h>
#include <BoardConfig.h>
#include <BuildScratch.h>
#include <ComplexShaper.h>
#include <FontDecompressor.h>
#include <HalGPIO.h>
#include <IndicReorder.h>
#include <IndicScripts.h>
#include <Logging.h>
#include <MemoryManager.h>
#include <SdCardFont.h>
#include <ShapingTokens.h>
#include <TextScan.h>
#include <TtfEpdFont.h>
#include <Utf8.h>

#include <algorithm>
#include <vector>

#if CROSSPOINT_GRAY_UI
#include <esp_heap_caps.h>
#endif

#include "../Memory/Memory.h"
#include "FontCacheManager.h"
#include "GlyphBitmap.h"
#include "ScaledGlyph.h"

namespace {
// Small caps draw lowercase letters as capitals from the reader font at this scale,
// which puts their cap height a little above the body x-height. Without a smaller
// font size, they are synthesized from the full-size capitals (see ScaledGlyph.h).
constexpr float SMALL_CAPS_FONT_SCALE = 0.8f;
}  // namespace

namespace {
constexpr int trackingBetween(const uint32_t leftCp, const uint32_t rightCp, const int8_t tracking) {
  const auto isSpace = [](const uint32_t cp) { return cp == ' ' || cp == 0xA0 || cp == 0x3000; };
  return leftCp == 0 || isSpace(leftCp) || isSpace(rightCp) ? 0 : tracking;
}

/**
 * Resolves the requested style to the best available style in the given SD card font.
 * Falls back gracefully when the font lacks the requested variant.
 */
uint8_t resolveSdCardStyle(const SdCardFont& font, const EpdFontFamily::Style style) {
  return font.resolveStyle(static_cast<uint8_t>(style));
}

uint16_t getSdCardSpaceAdvance(SdCardFont& font, const EpdFontFamily::Style style) {
  const uint8_t resolvedStyle = resolveSdCardStyle(font, style);
  const uint16_t advance = font.getAdvance(' ', resolvedStyle);
  if (advance != 0) return advance;

  // Zero means uncached (full table, style not prewarmed, or failed
  // preparation): read the glyph, as the per-codepoint slow path does.
  const EpdFont* epdFont = font.getEpdFont(resolvedStyle);
  EpdGlyph scratch;
  const EpdGlyph* glyph = epdFont ? epdFont->getGlyph(' ', scratch) : nullptr;
  return glyph ? glyph->advanceX : 0;
}
}  // namespace

namespace {
// A string ready for the draw and measure loops. `shaped` when it may carry
// ShapingTokens.h tokens: the shaper's output or a stored display form (made
// by resolveVisualText, so free of token-plane text). Other text has had
// token-plane codepoints replaced, and the loops skip token handling for it.
struct VisualText {
  const char* text;
  bool shaped;
};

VisualText resolveVisualText(const char* text, std::string& visualBuffer, BidiUtils::BidiBaseDir baseDir,
                             const std::map<int, EpdFontFamily>& fonts, int fontId, EpdFontFamily::Style style);
VisualText resolveComplexText(const char* text, std::string& visualBuffer, const EpdFontFamily* font,
                              EpdFontFamily::Style style);
const char* replaceTokenPlanes(const char* text, std::string& visualBuffer);
VisualText resolveLaidOutText(const GfxRenderer::LaidOutText& text, std::string& visualBuffer,
                              BidiUtils::BidiBaseDir baseDir, const std::map<int, EpdFontFamily>& fonts, int fontId,
                              EpdFontFamily::Style style);

// The shaper already applied the font's kerning; letter spacing inside a
// shaped run would pull marks off their bases. Only a `shaped` string
// (VisualText) holds glyph tokens.
int8_t kernUnlessShaped(const EpdFontFamily& font, const uint32_t leftCp, const uint32_t rightCp,
                        const EpdFontFamily::Style style, const bool shaped) {
  if (shaped && (shaping::isGlyphToken(leftCp) || shaping::isGlyphToken(rightCp))) return 0;
  return font.getKerning(leftCp, rightCp, style);
}
int trackingUnlessShaped(const uint32_t leftCp, const uint32_t rightCp, const int8_t tracking, const bool shaped) {
  if (shaped && shaping::isGlyphToken(leftCp) && shaping::isGlyphToken(rightCp)) return 0;
  return trackingBetween(leftCp, rightCp, tracking);
}

// Appends the shaped visual form of every RTL token in `text` to `shapedOut`.
// getTextAdvanceX() measures the bidi-reordered, Arabic-shaped codepoint stream,
// so the SD advance table must be warmed with the presentation forms as well as
// the logical codepoints — otherwise every RTL word measurement misses the fast
// path and falls through to onGlyphMiss(), which opens the .cpfont and reads
// glyph metadata + bitmap into the 8-slot overflow ring, once per glyph.
// Tokens without RTL lead bytes (0xD6-0xDB) are skipped with a byte scan, so
// pure-LTR text pays almost nothing.
void appendShapedRtlTokens(const char* text, std::string& shapedOut) {
  const auto isBreak = [](const char c) { return c == ' ' || c == '\n' || c == '\r' || c == '\t'; };
  std::string token;
  std::string visual;
  const char* p = text;
  while (*p) {
    while (*p && isBreak(*p)) ++p;
    const char* start = p;
    bool hasRtlBytes = false;
    while (*p && !isBreak(*p)) {
      const auto b = static_cast<unsigned char>(*p);
      hasRtlBytes = hasRtlBytes || (b >= 0xD6 && b <= 0xDB);
      ++p;
    }
    if (!hasRtlBytes) continue;
    token.assign(start, p - start);
    if (BidiUtils::applyBidiVisual(token.c_str(), visual, static_cast<int>(BidiUtils::BidiBaseDir::AUTO))) {
      shapedOut += visual;
    }
  }
}
}  // namespace

const uint8_t* GfxRenderer::getGlyphBitmap(const GlyphBitmapSource& source, const EpdGlyph* glyph) const {
  const auto* fontData = source.font;
  // Vector (TTF) fonts: the glyph bitmap lives in the font's own cache, keyed by
  // the EpdGlyph the miss handler returned. Checked first so it never reaches the
  // SdCardFont overflow cast below. nullptr = zero-width glyph (e.g. space).
  if (fontData->vectorBitmapHandler != nullptr) {
    return fontData->vectorBitmapHandler(fontData->glyphMissCtx, glyph);
  }
  if (fontData->groups != nullptr) {
    auto* fd = fontCacheManager_ ? fontCacheManager_->getDecompressor() : nullptr;
    if (!fd) {
      LOG_ERR("GFX", "Compressed font but no FontDecompressor set");
      return nullptr;
    }
    // For page-buffer hits the pointer is stable for the page lifetime.
    // For hot-group hits it is valid only until the next getBitmap() call — callers
    // must consume it (draw the glyph) before requesting another bitmap.
    return fd->getBitmap(fontData, glyph, source.index);
  }
  // For SD card fonts, check if the glyph was loaded on demand into the overflow
  // buffer.  getOverflowBitmap() returns:
  //   - bitmap pointer for overflow glyphs with bitmap data
  //   - nullptr for overflow glyphs without bitmap data (e.g. space: width=0, height=0)
  //   - nullptr for non-overflow glyphs (normal prewarmed path)
  // We distinguish overflow-with-no-bitmap from non-overflow by checking isOverflowGlyph().
  if (fontData->glyphMissCtx) {
    auto* sdFont = SdCardFont::fromMissCtx(fontData->glyphMissCtx);
    if (sdFont->isOverflowGlyph(glyph)) {
      return sdFont->getOverflowBitmap(glyph);  // may be nullptr for zero-width glyphs
    }
  }
  if (!fontData->bitmap) return nullptr;
  return &fontData->bitmap[glyph->dataOffset];
}

void GfxRenderer::ensureSdCardFontReady(int fontId, const char* utf8Text, uint8_t styleMask) const {
  auto it = sdCardFonts_.find(fontId);
  if (it != sdCardFonts_.end()) {
    std::string shaped;
    appendShapedRtlTokens(utf8Text, shaped);
    int missed = it->second->buildAdvanceTable(utf8Text, styleMask, shaped.empty() ? nullptr : shaped.c_str());
    if (missed > 0) {
      LOG_DBG("GFX", "ensureSdCardFontReady: %d glyph(s) not found", missed);
    }
    return;
  }
  // TTF (vector) fonts need nothing here: getGlyph faults glyphs in on demand
  // (glyphMissHandler), and the page's set is batch-warmed by the render scan's
  // prewarmCache(). Pre-faulting a whole chapter's text during layout would just
  // thrash the page-bounded cache, so it is intentionally omitted.
}

void GfxRenderer::ensureSdCardFontReady(const int fontId, const char* const* segments, const size_t* segmentLens,
                                        const size_t segmentCount, const bool includeSpace, const bool includeHyphen,
                                        const uint8_t styleMask, const bool includeSmallCaps) const {
  auto it = sdCardFonts_.find(fontId);
  if (it != sdCardFonts_.end()) {
    // Augment the persistent advance-only table for layout measurement.
    // The table survives across paragraphs/sections (capped per font), so
    // repeated indexing of the same SD font amortizes glyph-metric SD reads.
    std::string shaped;
    for (size_t seg = 0; seg < segmentCount; seg++) {
      const char* p = segments[seg];
      const char* const end = p + segmentLens[seg];
      while (p < end) {
        appendShapedRtlTokens(p, shaped);
        p += strlen(p) + 1;
      }
    }
    int missed =
        it->second->buildAdvanceTablePacked(segments, segmentLens, segmentCount, includeSpace, includeHyphen, styleMask,
                                            shaped.empty() ? nullptr : shaped.c_str(), includeSmallCaps);
    if (missed > 0) {
      LOG_DBG("GFX", "ensureSdCardFontReady: %d glyph(s) not found", missed);
    }
    return;
  }
  // TTF (vector) fonts: nothing to do — glyphs fault in on demand at getGlyph
  // and the page is batch-warmed by the render scan (see the other overload).
}

void GfxRenderer::begin() {
  uiScale_ = BoardConfig::ACTIVE.uiScale;
  uiScaleActive_ = uiScale_ != 1.0f;
  frameBuffer = display.getFrameBuffer();
  if (!frameBuffer) {
    LOG_ERR("GFX", "!! No framebuffer");
    assert(false);
  }
  panelWidth = display.getDisplayWidth();
  panelHeight = display.getDisplayHeight();
  panelWidthBytes = display.getDisplayWidthBytes();
  frameBufferSize = display.getBufferSize();
  bwBufferChunks.assign((frameBufferSize + BW_BUFFER_CHUNK_SIZE - 1) / BW_BUFFER_CHUNK_SIZE, nullptr);

  // Evictable-cache sinks for the SDK memory manager: layout's OOM choke
  // points (WordStore/TextBlock) call ensureFree() to flush these and retry
  // before failing a section build. Both caches rebuild transparently from SD
  // or flash on the next glyph access. The SD-font persistent advance table is
  // deliberately NOT a sink: evicting it mid-paragraph would make later
  // measurements in the same layout pass return 0-width advances.
  auto& memoryManager = freeink::MemoryManager::instance();
  memoryManager.registerSink({"gfx.renderGlyphCache", 50, [this](size_t) -> size_t {
                                if (!fontCacheManager_ || fontCacheManager_->isScanning()) return 0;
                                const size_t before = freeink::MemoryManager::instance().freeBytes();
                                fontCacheManager_->clearCache();
                                const size_t after = freeink::MemoryManager::instance().freeBytes();
                                return after > before ? after - before : 0;
                              }});
  // Complex-script shaping state (layout tables, shaping plans, the shaped
  // run cache) rebuilds from the font file on the next run that needs it.
  // Released last: a rebuild costs an SD read of the layout tables.
  memoryManager.registerSink({"gfx.complexShaping", 80, [](size_t) -> size_t { return ComplexShaper::releaseAll(); }});
  memoryManager.registerSink({"gfx.sdFontMini", 60, [this](size_t) -> size_t {
                                const size_t before = freeink::MemoryManager::instance().freeBytes();
                                for (auto& entry : sdCardFonts_) {
                                  if (entry.second) entry.second->clearCache();
                                }
                                const size_t after = freeink::MemoryManager::instance().freeBytes();
                                return after > before ? after - before : 0;
                              }});
#if CROSSPOINT_VECTOR_FONTS
  // TTF glyph arenas are safe to shed mid-layout, unlike the SD-font advance
  // table: metrics re-fault through FreeType with identical values, so layout
  // cannot silently corrupt — the cost is re-rasterizing on the next draw.
  memoryManager.registerSink({"gfx.ttfGlyphArenas", 70, [this](size_t) -> size_t {
                                const size_t before = freeink::MemoryManager::instance().freeBytes();
                                for (auto& entry : ttfFonts_) {
                                  if (entry.second) entry.second->releaseResidentCaches();
                                }
                                const size_t after = freeink::MemoryManager::instance().freeBytes();
                                return after > before ? after - before : 0;
                              }});
#endif
}

void GfxRenderer::releaseFrameBufferForBuild() {
  // Lend the framebuffer's bytes IN PLACE: the allocation is never freed, so
  // it cannot move and repeated loans cannot fragment the heap (the previous
  // free+realloc model measurably decayed the max contiguous block over a
  // session). The bytes are deposited in the build-scratch registry so
  // memory-hungry build phases (e.g. InflateStream's tinfl state + window)
  // can claim them instead of allocating.
  uint32_t size = 0;
  uint8_t* scratch = display.lendFrameBufferStorage(&size);
  frameBuffer = nullptr;
  frameBufferLoans++;
  if (scratch) {
    buildscratch::lend(scratch, size);
  }
}

bool GfxRenderer::restoreFrameBufferAfterBuild() {
  buildscratch::reclaim();
  display.returnFrameBufferStorage();  // cannot fail: the allocation was never freed
  frameBuffer = display.getFrameBuffer();
  return frameBuffer != nullptr;
}

GfxRenderer::FrameBufferLoan::FrameBufferLoan(GfxRenderer& renderer) : renderer_(renderer) {
  // Nesting guard: if the framebuffer is already lent out (an outer loan),
  // stay inert so this end() cannot return storage the outer loan still owns.
  if (!renderer_.hasFrameBuffer()) return;
  renderer_.releaseFrameBufferForBuild();
  active_ = true;
}

void GfxRenderer::FrameBufferLoan::end() {
  if (!active_) return;
  active_ = false;
  if (!renderer_.restoreFrameBufferAfterBuild()) {
    // Only reachable if the framebuffer never existed, which begin() already
    // asserts against; kept as a backstop since running blind helps nobody.
    LOG_ERR("GFX", "Framebuffer restore failed - restarting");
    ESP.restart();
  }
}

bool GfxRenderer::isFontCacheScanning() const { return fontCacheManager_ && fontCacheManager_->isScanning(); }

void GfxRenderer::insertFont(const int fontId, EpdFontFamily font) {
  auto result = fontMap.insert({fontId, font});
  if (!result.second) {
    LOG_ERR("GFX", "Font ID %d already registered, ignoring duplicate", fontId);
  }
  relinkGlyphFallbacks();
}

void GfxRenderer::setGlyphFallbackFont(const int fontId, const int fallbackFontId) {
  glyphFallbackIds_[fontId] = fallbackFontId;
  relinkGlyphFallbacks();
}

void GfxRenderer::relinkGlyphFallbacks() {
  for (const auto& [fontId, fallbackId] : glyphFallbackIds_) {
    const auto font = fontMap.find(fontId);
    if (font == fontMap.end()) continue;
    const auto fallback = fontMap.find(fallbackId);
    font->second.setGlyphFallback(fallback != fontMap.end() && fallbackId != fontId ? &fallback->second : nullptr,
                                  /*omitMissing=*/false);
  }
}

void GfxRenderer::insertUiFont(const int fontId, const EpdFontFamily& font) {
  if (uiScale_ == 1.0f || fontMap.count(fontId) != 0) {
    insertFont(fontId, font);
    return;
  }
  // One scaled face per distinct source face; a style the family lacks stays
  // null so the scaled family falls back the same way the source does.
  const EpdFontData* regularData = font.getData(EpdFontFamily::REGULAR);
  const EpdFont* faces[4] = {};
  const EpdFontFamily::Style styles[4] = {EpdFontFamily::REGULAR, EpdFontFamily::BOLD, EpdFontFamily::ITALIC,
                                          EpdFontFamily::BOLD_ITALIC};
  for (int i = 0; i < 4; ++i) {
    const EpdFontData* data = font.getData(styles[i]);
    if (i > 0 && data == regularData) continue;
    auto face = std::make_unique<ScaledFont>();
    if (!face->init(*this, *data, uiScale_)) {
      LOG_ERR("GFX", "Font %d: cannot scale, drawing it unscaled", fontId);
      insertFont(fontId, font);
      return;
    }
    faces[i] = face->font();
    scaledFaces_.push_back(std::move(face));
  }
  const auto pointSize = static_cast<uint16_t>(font.getSizeInPixels() * uiScale_ * 72.0f / FONT_RASTER_DPI + 0.5f);
  insertFont(fontId, EpdFontFamily(pointSize, faces[0], faces[1], faces[2], faces[3]));
}

int GfxRenderer::resolveTextFontId(const int fontId, const char* text, const EpdFontFamily::Style style) const {
  if (fallbackFontMap_.empty() || text == nullptr || *text == '\0') {
    return fontId;
  }
  const auto fbIt = fallbackFontMap_.find(fontId);
  if (fbIt == fallbackFontMap_.end()) {
    return fontId;  // no fallback registered for this font
  }
  const int fallbackFontId = fbIt->second;
  const auto fontIt = fontMap.find(fontId);
  const auto fallbackIt = fontMap.find(fallbackFontId);
  if (fontIt == fontMap.end() || fallbackIt == fontMap.end()) {
    return fontId;  // unknown primary or fallback not loaded — let the caller handle it
  }
  const EpdFontFamily& primary = fontIt->second;
  if (primary.hasGlyphFallback()) return fontId;
  const EpdFontFamily& fallback = fallbackIt->second;
  const char* cursor = text;
  uint32_t cp;
  while ((cp = utf8NextCodepoint(reinterpret_cast<const uint8_t**>(&cursor)))) {
    // Redirect whenever the primary font cannot draw a codepoint the fallback
    // can — otherwise the string renders with holes. Not just CJK: Greek,
    // Cyrillic, or any script the built-in UI fonts lack qualifies. ASCII is
    // skipped outright (every registered font covers it), keeping Latin
    // strings on the fast path, and a partial-coverage fallback is not worth
    // dragging the whole string into for glyphs it would also miss.
    if (cp >= 0x80 && !primary.hasCodepoint(cp, style) && fallback.hasCodepoint(cp, style)) {
      return fallbackFontId;
    }
  }
  return fontId;
}

void GfxRenderer::prewarmFallbackText(const int fontId, const TextGetter getter, const void* ctx,
                                      const uint32_t textCount, const EpdFontFamily::Style style) const {
  if (getter == nullptr || textCount == 0) {
    return;
  }
  int fallbackFontId = fontId;
  const auto primary = fontMap.find(fontId);
  if (primary == fontMap.end()) return;
  if (!primary->second.hasGlyphFallback()) {
    // Default can redirect a whole string to the reader's SD font.
    for (uint32_t i = 0; i < textCount && fallbackFontId == fontId; i++) {
      const char* text = getter(ctx, i);
      if (!text || !*text) continue;
      fallbackFontId = resolveTextFontId(fontId, text, style);
    }
    if (fallbackFontId == fontId) return;
  }
  const auto sdIt = sdCardFonts_.find(fallbackFontId);
  if (sdIt == sdCardFonts_.end()) {
    return;
  }
  const uint8_t styleMask = static_cast<uint8_t>(1u << (static_cast<uint8_t>(style) & 0x03));
  // Append one virtual index for U+2026: truncation measures every long row
  // as "label…", so an ellipsis missing from the batch forces a union rebuild
  // on the first repaint.
  struct WrapCtx {
    TextGetter getter;
    const void* ctx;
    uint32_t count;
  } wrap{getter, ctx, textCount};
  const auto withEllipsis = [](const void* wc, uint32_t i) -> const char* {
    const auto* w = static_cast<const WrapCtx*>(wc);
    return i < w->count ? w->getter(w->ctx, i) : "\xe2\x80\xa6";
  };
  // loadKernLig=false: see ensureSdGlyphsResident below.
  sdIt->second->prewarm(withEllipsis, &wrap, textCount + 1, styleMask, /*metadataOnly=*/false,
                        /*loadKernLig=*/false);
}

void GfxRenderer::ensureSdGlyphsResident(const int fontId, const char* text, const EpdFontFamily::Style style,
                                         const bool metadataOnly) const {
  const auto sdIt = sdCardFonts_.find(fontId);
  if (sdIt == sdCardFonts_.end()) {
    return;
  }
  // SUP/SUB bits don't select a distinct .cpfont style bitstream — mask to the
  // base style. resolveStyleMask() inside prewarm folds absent styles.
  // loadKernLig=false: redirected fallback strings (non-Latin titles,
  // filenames) have no useful kern pairs, and the ~3KB class-table load plus
  // per-rebuild mini-matrix build cost heap and SD time exactly where these
  // strings live (heap-tight UI screens). The reader's PrewarmScope path keeps
  // kern; a kern-wanting request that subset-hits a kern-free mini tops the
  // matrix up in prewarmStyle without re-reading glyphs.
  const uint8_t styleMask = static_cast<uint8_t>(1u << (static_cast<uint8_t>(style) & 0x03));
  sdIt->second->prewarm(text, styleMask, metadataOnly, /*loadKernLig=*/false);
}

// Translate logical (x,y) coordinates to physical panel coordinates based on current orientation
// This should always be inlined for better performance
static inline void rotateCoordinates(const GfxRenderer::Orientation orientation, const int x, const int y, int* phyX,
                                     int* phyY, const uint16_t panelWidth, const uint16_t panelHeight) {
  switch (orientation) {
    case GfxRenderer::Portrait: {
      // Logical portrait (480x800) → panel (800x480)
      // Rotation: 90 degrees clockwise
      *phyX = y;
      *phyY = panelHeight - 1 - x;
      break;
    }
    case GfxRenderer::LandscapeClockwise: {
      // Logical landscape (800x480) rotated 180 degrees (swap top/bottom and left/right)
      *phyX = panelWidth - 1 - x;
      *phyY = panelHeight - 1 - y;
      break;
    }
    case GfxRenderer::PortraitInverted: {
      // Logical portrait (480x800) → panel (800x480)
      // Rotation: 90 degrees counter-clockwise
      *phyX = panelWidth - 1 - y;
      *phyY = x;
      break;
    }
    case GfxRenderer::LandscapeCounterClockwise: {
      // Logical landscape (800x480) aligned with panel orientation
      *phyX = x;
      *phyY = y;
      break;
    }
  }
}

// Output of screenRectToAlignedMemRect: a rectangle in panel-memory
// coordinates whose x and width are guaranteed to be multiples of 8 (the
// SDK's EInkDisplay::displayWindow alignment requirement). `valid == false`
// means the input was empty or fully outside the panel.
struct AlignedMemRect {
  uint16_t x = 0;
  uint16_t y = 0;
  uint16_t w = 0;
  uint16_t h = 0;
  bool valid = false;
};

// Translate a screen-coordinate rectangle (the coordinate system used by
// fillRect / drawText / the rest of the renderer's public API) into a
// panel-memory rectangle suitable for direct framebuffer indexing. Rotates
// the rectangle's two opposite corners with rotateCoordinates(), takes the
// bounding box (which naturally swaps width/height in Portrait /
// PortraitInverted), then snaps the x extent outward to multiples of 8 and
// clamps to panel bounds. Precondition: panel dims are multiples of 8 (true
// for the 800x480 panel), so clamping cannot re-break alignment.
static AlignedMemRect screenRectToAlignedMemRect(GfxRenderer::Orientation orientation, int sx, int sy, int sw, int sh,
                                                 uint16_t panelWidth, uint16_t panelHeight) {
  AlignedMemRect out;
  if (sw <= 0 || sh <= 0) return out;

  int x0, y0, x1, y1;
  rotateCoordinates(orientation, sx, sy, &x0, &y0, panelWidth, panelHeight);
  rotateCoordinates(orientation, sx + sw - 1, sy + sh - 1, &x1, &y1, panelWidth, panelHeight);

  const int memXLo = std::min(x0, x1);
  const int memYLo = std::min(y0, y1);
  const int memXHi = std::max(x0, x1) + 1;  // exclusive upper bound
  const int memYHi = std::max(y0, y1) + 1;

  // Snap x outward to multiples of 8.
  int alignedXLo = memXLo & ~0x7;        // round down
  int alignedXHi = (memXHi + 7) & ~0x7;  // round up

  if (alignedXLo < 0) alignedXLo = 0;
  if (alignedXHi > panelWidth) alignedXHi = panelWidth;
  int clampedYLo = memYLo;
  int clampedYHi = memYHi;
  if (clampedYLo < 0) clampedYLo = 0;
  if (clampedYHi > panelHeight) clampedYHi = panelHeight;

  if (alignedXHi <= alignedXLo || clampedYHi <= clampedYLo) return out;

  out.x = static_cast<uint16_t>(alignedXLo);
  out.y = static_cast<uint16_t>(clampedYLo);
  out.w = static_cast<uint16_t>(alignedXHi - alignedXLo);
  out.h = static_cast<uint16_t>(clampedYHi - clampedYLo);
  out.valid = true;
  return out;
}

enum class TextRotation { None, Rotated90CW };

// Shared glyph rendering logic for normal and rotated text.
// Coordinate mapping and cursor advance direction are selected at compile time via the template parameter.
// Render a glyph scaled by scaleNum/scaleDen: 1/2 for SUP/SUB, 3/4 for small caps.
//
// Each destination pixel takes the area-weighted mean of the source pixels it
// covers as a 2bpp level, so the gray passes anti-alias scaled glyphs like
// unscaled ones without thickening their strokes.
//
// drawText() scales the advance width by the same factor so layout reserves exactly
// the right horizontal space for the scaled glyph.
static void renderCharScaled(const GfxRenderer& renderer, GfxRenderer::RenderMode renderMode,
                             const EpdFontFamily& fontFamily, const uint32_t cp, int cursorX, int cursorY,
                             const bool pixelState, const EpdFontFamily::Style style, const int scaleNum,
                             const int scaleDen) {
  if (renderer.grayPlanesAreAbsolute()) renderMode = GfxRenderer::BW;
  EpdGlyph scratch;
  GlyphBitmapSource source;
  const EpdGlyph* glyph = fontFamily.getGlyphMetrics(cp, scratch, style, &source);
  const auto* fontData = source.font;
  if (!glyph) return;

  const int srcW = glyph->width;
  const int srcH = glyph->height;
  const int dstW = scaledGlyph::scaledExtent(srcW, scaleNum, scaleDen);
  const int dstH = scaledGlyph::scaledExtent(srcH, scaleNum, scaleDen);
  // Scale the glyph bearing by the same factor so the scaled glyph sits at the correct
  // pixel offset from the (already-shifted) cursor position.
  const int baseX = cursorX + glyph->left * scaleNum / scaleDen;
  const int baseY = cursorY - glyph->top * scaleNum / scaleDen;
  if (!renderer.glyphIntersectsStrip(baseX, baseY, baseX + dstW - 1, baseY + dstH - 1)) return;

  if (source.index == GlyphBitmapSource::SOLID) {
    renderer.fillRect(baseX, baseY, dstW, dstH, pixelState);
    return;
  }
  const uint8_t* bitmap = renderer.getGlyphBitmap(source, glyph);
  if (!bitmap) return;

  const bool is2Bit = fontData->is2Bit;

  // Raw sample value: 1-bit fonts read 0 or 3, 2-bit fonts 0 (white) .. 3 (black).
  const auto sample = [&](const int x, const int y) -> uint8_t {
    const int pos = y * srcW + x;
    if (is2Bit) return (bitmap[pos >> 2] >> ((3 - (pos & 3)) * 2)) & 0x3;
    return ((bitmap[pos >> 3] >> (7 - (pos & 7))) & 1) ? 3 : 0;
  };

  // One destination row at 2bpp. glyph->width is uint8_t and scale <= 1, so dstW <= 255.
  uint8_t row[64];
  for (int dstY = 0; dstY < dstH; dstY++) {
    memset(row, 0, (dstW + 3) / 4);
    const scaledGlyph::SrcSpan srcRows = scaledGlyph::srcSpan(dstY, srcH, scaleNum, scaleDen);
    bool anyInk = false;
    for (int dstX = 0; dstX < dstW; dstX++) {
      const int level = scaledGlyph::downscaledLevel(sample, srcW, srcRows, dstX, dstY, scaleNum, scaleDen);
      if (level == 0) continue;
      row[dstX >> 2] |= static_cast<uint8_t>(level << (6 - (dstX & 3) * 2));
      anyInk = true;
    }
    if (!anyInk) continue;
    const glyphBitmap::Frame frame{baseX, baseY + dstY, 1, 0, 0, 1};
    renderer.drawGlyphBitmap(row, dstW, 1, frame, /*twoBit=*/true, renderMode, pixelState);
  }
}

template <TextRotation rotation = TextRotation::None>
static void renderCharImpl(const GfxRenderer& renderer, GfxRenderer::RenderMode renderMode,
                           const EpdFontFamily& fontFamily, const uint32_t cp, int cursorX, int cursorY,
                           const bool pixelState, const EpdFontFamily::Style style) {
  if (renderer.grayPlanesAreAbsolute()) renderMode = GfxRenderer::BW;
  EpdGlyph scratch;
  GlyphBitmapSource source;
  const EpdGlyph* glyph = fontFamily.getGlyphMetrics(cp, scratch, style, &source);
  const auto* fontData = source.font;
  if (!glyph) {
    if (!fontFamily.hasGlyphFallback()) LOG_ERR("GFX", "No glyph for codepoint %d", cp);
    return;
  }

  const bool is2Bit = fontData->is2Bit;
  const uint8_t width = glyph->width;
  const uint8_t height = glyph->height;
  const int left = glyph->left;
  const int top = glyph->top;

  // Tiled-grayscale band culling: if this glyph's physical y-extent is entirely
  // outside the active strip, skip it before the expensive bitmap decode. This
  // is what makes per-band re-rendering cheap. No-op outside strip mode.
  if constexpr (rotation == TextRotation::Rotated90CW) {
    const int ob = cursorX + fontData->ascender - top;
    const int ib = cursorY - left;
    if (!renderer.glyphIntersectsStrip(ob, ib - (width - 1), ob + height - 1, ib)) {
      return;
    }
  } else {
    const int gx0 = cursorX + left;
    const int gy0 = cursorY - top;
    if (!renderer.glyphIntersectsStrip(gx0, gy0, gx0 + width - 1, gy0 + height - 1)) {
      return;
    }
  }

  if (source.index == GlyphBitmapSource::SOLID) {
    if constexpr (rotation == TextRotation::Rotated90CW) {
      renderer.fillRect(cursorX + fontData->ascender - top, cursorY - left - width + 1, height, width, pixelState);
    } else {
      renderer.fillRect(cursorX + left, cursorY - top, width, height, pixelState);
    }
    return;
  }
  const uint8_t* bitmap = renderer.getGlyphBitmap(source, glyph);
  if (bitmap == nullptr) return;

  // Logical placement of glyph pixel (0, 0) and the logical step for one move
  // along each glyph axis. Rotated text runs glyph x up the screen and glyph
  // y to the right.
  glyphBitmap::Frame frame;
  if constexpr (rotation == TextRotation::Rotated90CW) {
    frame = {cursorX + fontData->ascender - top, cursorY - left, 0, -1, 1, 0};
  } else {
    frame = {cursorX + left, cursorY - top, 1, 0, 0, 1};
  }
  renderer.drawGlyphBitmap(bitmap, width, height, frame, is2Bit, renderMode, pixelState);
}

// Draw an unscaled glyph placed by a logical frame. Equivalent to calling
// drawPixel() for each ink pixel, but the clip test, orientation rotation,
// strip-band check and address math are resolved once per glyph rather than
// once per pixel.
void GfxRenderer::drawGlyphBitmap(const uint8_t* bitmap, const int width, const int height,
                                  const glyphBitmap::Frame& frame, const bool twoBit, const RenderMode mode,
                                  const bool state) const {
  // Apply the logical clip rectangle before rotating, in glyph-local pixels.
  glyphBitmap::Clip clip{0, 0, width, height};
  glyphBitmap::clipToRect(frame, clipLeft_, clipTop_, clipRight_, clipBottom_, clip);

  // Writes go to the framebuffer, or to the strip scratch in tiled grayscale
  // mode; getWriteOriginY()/getWriteRows() bound the rows that exist there.
  glyphBitmap::Target target{getWriteTarget(), panelWidth, panelWidthBytes, getWriteOriginY(), getWriteRows(), {}};
  // Rotate the glyph origin once, then derive the two physical axes by
  // rotating its neighbours along each logical axis. Together these encode
  // the text rotation and the panel orientation as one orthogonal transform.
  glyphBitmap::Frame& physical = target.frame;
  rotateCoordinates(orientation, frame.x, frame.y, &physical.x, &physical.y, panelWidth, panelHeight);
  int nextX, nextY;
  rotateCoordinates(orientation, frame.x + frame.dxX, frame.y + frame.dxY, &nextX, &nextY, panelWidth, panelHeight);
  physical.dxX = nextX - physical.x;
  physical.dxY = nextY - physical.y;
  rotateCoordinates(orientation, frame.x + frame.dyX, frame.y + frame.dyY, &nextX, &nextY, panelWidth, panelHeight);
  physical.dyX = nextX - physical.x;
  physical.dyY = nextY - physical.y;

  const glyphBitmap::Plane plane = mode == BW              ? glyphBitmap::Plane::BW
                                   : mode == GRAYSCALE_MSB ? glyphBitmap::Plane::GrayMSB
                                                           : glyphBitmap::Plane::GrayLSB;
#ifdef BOARD_HAS_PSRAM
  if (_grayPairMsb) {
    glyphBitmap::drawGrayPair(bitmap, width, height, twoBit, absoluteGrayPlanes, state, target, _grayPairMsb, clip);
    return;
  }
#endif
  glyphBitmap::draw(bitmap, width, height, twoBit, plane, state, target, clip);
#if CROSSPOINT_GRAY_UI
  if (grayFrameActive_ && mode == BW && !_stripActive) {
    recordGlyphInk(bitmap, width, height, physical, twoBit, state, clip.left, clip.top, clip.right, clip.bottom);
  }
#endif
}

#if CROSSPOINT_GRAY_UI
uint8_t GfxRenderer::grayUnder(const int px, const int py) const {
  const uint8_t ink = grayInk_[py * panelWidth + px];
  if (ink != GRAY_FOLLOWS_FB) return ink;
  return (frameBuffer[py * panelWidthBytes + (px >> 3)] & (0x80 >> (px & 7))) ? 0 : 15;
}

void GfxRenderer::grayBlend(const int x, const int y, const int target, const int coverage) const {
  if (coverage <= 0 || x < clipLeft_ || y < clipTop_ || x >= clipRight_ || y >= clipBottom_) return;
  int px, py;
  rotateCoordinates(orientation, x, y, &px, &py, panelWidth, panelHeight);
  if (px < 0 || px >= panelWidth || py < 0 || py >= panelHeight) return;
  const int under = grayUnder(px, py);
  grayInk_[py * panelWidth + px] = static_cast<uint8_t>(under + ((target - under) * std::min(coverage, 256)) / 256);
}

// Glyph coverage 1..3 of 3 (a 1-bit glyph is all 3) blended over what is under
// it: black text toward full ink, white text toward paper. The framebuffer
// already holds the glyph as solid, so where nothing recorded a level the page
// under black text is taken as white and under white text as black.
void GfxRenderer::recordGlyphInk(const uint8_t* bitmap, const int width, const int height,
                                 const glyphBitmap::Frame& physical, const bool twoBit, const bool state, int left,
                                 int top, int right, int bottom) const {
  left = std::max(left, 0);
  top = std::max(top, 0);
  right = std::min(right, width);
  bottom = std::min(bottom, height);
  const int target = state ? 15 : 0;
  for (int y = top; y < bottom; ++y) {
    for (int x = left; x < right; ++x) {
      const int source = y * width + x;
      const int coverage = twoBit ? (bitmap[source >> 2] >> (6 - (source & 3) * 2)) & 3
                                  : ((bitmap[source >> 3] >> (7 - (source & 7))) & 1) * 3;
      if (coverage == 0) continue;
      const int px = physical.x + x * physical.dxX + y * physical.dyX;
      const int py = physical.y + x * physical.dxY + y * physical.dyY;
      if (px < 0 || px >= panelWidth || py < 0 || py >= panelHeight) continue;
      uint8_t& ink = grayInk_[py * panelWidth + px];
      const int under = ink != GRAY_FOLLOWS_FB ? ink : 15 - target;
      ink = static_cast<uint8_t>(under + ((target - under) * coverage) / 3);
    }
  }
}

void GfxRenderer::grayFill(const int phyX0, const int phyY0, const int phyX1, const int phyY1, const uint8_t ink,
                           const bool preserve) const {
  for (int py = phyY0; py <= phyY1; ++py) {
    uint8_t* row = grayInk_ + py * panelWidth;
    if (!preserve) {
      memset(row + phyX0, ink, static_cast<size_t>(phyX1 - phyX0 + 1));
      continue;
    }
    for (int px = phyX0; px <= phyX1; ++px) {
      const uint8_t under = grayUnder(px, py);
      if (under < ink) row[px] = ink;
    }
  }
}

// The row spans of an arc cover pixels whose centre is within `radius` of the
// corner centre; the shape's true edge runs half a pixel further out. The
// pixels in that last half-step, which the spans left alone, get part ink.
void GfxRenderer::grayArcEdge(const int radius, const int innerRadius, const int cx, const int cy, const int xDir,
                              const int yDir, const int ink) const {
  // The qualifying pixels sit in thin rings -- (radius, radius+1) and, for
  // strokes, (innerRadius-1, innerRadius) -- so test the squared distance
  // first and sqrtf only the few ring pixels that need a coverage value.
  // The scan still visits every pixel of the corner box, but only ring
  // pixels pay the sqrtf, which is what made gray-frame UI composition
  // slow (~3ms per keypress with every key corner re-rendering).
  const int radiusSq = radius * radius;
  const int outerSq = (radius + 1) * (radius + 1);
  for (int dy = 0; dy <= radius; ++dy) {
    for (int dx = 0; dx <= radius; ++dx) {
      const int distSq = dx * dx + dy * dy;
      int coverage = 0;
      if (distSq > radiusSq) {
        if (distSq >= outerSq) continue;
        coverage = static_cast<int>((radius + 1 - sqrtf(static_cast<float>(distSq))) * 256);
      } else if (innerRadius > 0 && distSq < innerRadius * innerRadius) {
        if (distSq <= (innerRadius - 1) * (innerRadius - 1)) continue;
        coverage = static_cast<int>((sqrtf(static_cast<float>(distSq)) - innerRadius + 1) * 256);
      }
      if (coverage > 0) grayBlend(cx + xDir * dx, cy + yDir * dy, ink, coverage);
    }
  }
}

// How the Metalio E-Ink4-Plus drives each level of a gray UI frame, measured on
// the glass from photographed test ramps (see the SDK's EpdiyDriver for what
// the three numbers mean). The panel's own table pushes a gray toward black
// before clearing it, which showed the screen being left as a black-and-white
// picture of itself; here a level is cleared with white frames alone. Row 0 is
// the top-up for unchanged pixels and the timing (new ink drawn while old ink
// clears).
#if CROSSPOINT_GRAY_UI_FULL_TONE
// All 16 levels. Each gray is a push toward black and a pull back toward
// white, which is smooth; the recipes were picked for an even ramp (measured
// lightness 98, 87, 85, 78, 66, 65, 51, 49, 41, 41, 28, 18, 13, 8 of 100 for
// levels 1..14). Neighbours that share a recipe are the same gray. The ramp
// was measured; the screen changes with it were judged bad on the device,
// since every gray area passes through black on its way in.
static constexpr uint8_t kGrayUiLevels[16][3] = {
    {1, 2, 1},                                          // 0
    {10, 4, 8},  {8, 3, 8},   {4, 2, 8},   {10, 3, 8},  // 1..4
    {6, 2, 9},   {6, 2, 9},   {8, 2, 9},   {8, 2, 9},   // 5..8
    {10, 2, 10}, {10, 2, 10}, {6, 1, 10},  {8, 1, 10},  // 9..12
    {10, 1, 11}, {12, 1, 11}, {10, 0, 11},              // 13..15
};
#else
// Edge levels only: the UI sends GRAY_EDGE_LIGHT_INK (9), GRAY_EDGE_DARK_INK
// (12) and 15. They go straight from white to their level, which is grainy
// over an area and unnoticeable on an edge; the other rows keep the table
// monotonic.
static constexpr uint8_t kGrayUiLevels[16][3] = {
    {1, 2, 1},                                                                                            // 0
    {1, 0, 8},  {1, 0, 8},  {1, 0, 8}, {1, 0, 8}, {1, 0, 8}, {1, 0, 8}, {1, 0, 8}, {1, 0, 8}, {1, 0, 8},  // 1..9
    {2, 0, 9},  {2, 0, 9},                                                                                // 10, 11
    {3, 0, 10}, {3, 0, 10},                                                                               // 12, 13
    {5, 0, 11},                                                                                           // 14
    {8, 0, 11},                                                                                           // 15
};
#endif

bool GfxRenderer::beginGrayFrame() const {
  if (grayFrameActive_ || !frameBuffer || _stripActive || renderMode != BW || !display.supportsGray16Image()) {
    return false;
  }
  const size_t pixels = static_cast<size_t>(panelWidth) * panelHeight;
  if (!grayInk_) grayInk_ = static_cast<uint8_t*>(heap_caps_malloc(pixels, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!grayImage_)
    grayImage_ = static_cast<uint8_t*>(heap_caps_malloc(pixels / 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!grayInk_ || !grayImage_) return false;
  // Once: a panel without level tuning refuses and keeps its own table.
  if (!grayLevelsApplied_) {
    grayLevelsApplied_ = true;
    display.setGray16Levels(kGrayUiLevels);
  }
  memset(grayInk_, GRAY_FOLLOWS_FB, pixels);
  grayFrameActive_ = true;
  return true;
}

// Same placement as the bitmap draw that just ran: display row and column,
// less the crop, scaled, then offset.
void GfxRenderer::recordBitmapGray(const Bitmap& bitmap, const int x, const int y, const float scale,
                                   const bool isScaled, const int cropPixX, const int cropPixY) const {
  Bitmap gray(bitmap.source(), false, false, bitmap.dataEnd());
  if (gray.parseHeaders() != BmpReaderError::Ok || gray.getBpp() != 8 || gray.getWidth() != bitmap.getWidth() ||
      gray.getHeight() != bitmap.getHeight()) {
    return;
  }
  const int width = gray.getWidth();
  // Night mode complements every level on its way to the panel, so an image's
  // levels are stored complemented to come out positive, as its framebuffer
  // bits are (see preserveImagePolarity).
  const bool preInvert = display.isInverted();
  auto scratch = makeUniqueNoThrow<uint8_t[]>(static_cast<size_t>(width) + gray.getRowBytes());
  if (!scratch) return;
  uint8_t* const lum = scratch.get();
  uint8_t* const raw = lum + width;
  for (int row = cropPixY; row < gray.getHeight() - cropPixY; ++row) {
    int screenY = row - cropPixY;
    if (isScaled) screenY = static_cast<int>(std::floor(screenY * scale));
    screenY += y;
    if (screenY < 0) continue;
    if (screenY >= getScreenHeight()) break;
    if (gray.readRowGray(row, lum, raw) != BmpReaderError::Ok) return;
    for (int col = cropPixX; col < width - cropPixX; ++col) {
      int screenX = col - cropPixX;
      if (isScaled) screenX = static_cast<int>(std::floor(screenX * scale));
      screenX += x;
      if (screenX < 0) continue;
      if (screenX >= getScreenWidth()) break;
      grayBlend(screenX, screenY, preInvert ? lum[col] / 17 : 15 - lum[col] / 17, 256);
    }
  }
}

// Compose rows [y0, y1) of grayImage_ across the full line width.
void GfxRenderer::composeGrayImageRows(const int y0, const int y1) const {
#if CROSSPOINT_GRAY_UI_FULL_TONE
  const auto shown = [](const uint8_t ink) { return ink; };
#else
  // Edge pixels are shown at one of the two levels a book page's anti-aliasing
  // uses (GRAY_EDGE_LIGHT_INK, GRAY_EDGE_DARK_INK); anything lighter than the
  // light one is left as paper. Night mode complements the image on its way
  // out, so there the levels are picked on the complemented ink.
  static constexpr uint8_t kEdgeInk[16] = {0,
                                           0,
                                           0,
                                           0,
                                           GRAY_EDGE_LIGHT_INK,
                                           GRAY_EDGE_LIGHT_INK,
                                           GRAY_EDGE_LIGHT_INK,
                                           GRAY_EDGE_LIGHT_INK,
                                           GRAY_EDGE_LIGHT_INK,
                                           GRAY_EDGE_DARK_INK,
                                           GRAY_EDGE_DARK_INK,
                                           GRAY_EDGE_DARK_INK,
                                           GRAY_EDGE_DARK_INK,
                                           GRAY_EDGE_DARK_INK,
                                           15,
                                           15};
  const bool inverted = display.isInverted();
  const auto shown = [inverted](const uint8_t ink) {
    return inverted ? static_cast<uint8_t>(15 - kEdgeInk[15 - ink]) : kEdgeInk[ink];
  };
#endif
  // Two pixels per byte, left one in the high nibble. Most 8-pixel runs carry
  // no recorded gray, and a framebuffer pixel is shown as 0 or 15 in every mode,
  // so those runs are expanded from their framebuffer byte by table.
  static uint32_t expand[256];
  if (expand[0x00] == 0) {
    for (int b = 0; b < 256; ++b) {
      uint8_t bytes[4];
      for (int k = 0; k < 4; ++k) {
        const uint8_t hi = (b & (0x80 >> (2 * k))) ? 0 : 15;
        const uint8_t lo = (b & (0x40 >> (2 * k))) ? 0 : 15;
        bytes[k] = static_cast<uint8_t>((hi << 4) | lo);
      }
      memcpy(&expand[b], bytes, 4);
    }
  }
  static constexpr uint64_t kAllFollow = 0x0101010101010101ULL * GRAY_FOLLOWS_FB;
  uint8_t* out = grayImage_ + static_cast<size_t>(y0) * (panelWidth / 2);
  for (int py = y0; py < y1; ++py) {
    const uint8_t* inkRow = grayInk_ + static_cast<size_t>(py) * panelWidth;
    const uint8_t* fbRow = frameBuffer + static_cast<size_t>(py) * panelWidthBytes;
    for (int px = 0; px < panelWidth; px += 8, out += 4) {
      uint64_t ink;
      memcpy(&ink, inkRow + px, 8);
      if (ink == kAllFollow) {
        memcpy(out, &expand[fbRow[px >> 3]], 4);
        continue;
      }
      for (int k = 0; k < 4; ++k) {
        out[k] = static_cast<uint8_t>((shown(grayUnder(px + 2 * k, py)) << 4) | shown(grayUnder(px + 2 * k + 1, py)));
      }
    }
  }
}

bool GfxRenderer::displayGrayFrame(const HalDisplay::RefreshMode refreshMode, const bool asyncOk) const {
  composeGrayImageRows(0, panelHeight);
  // FAST drives the pixels that changed; the cleanup modes drive every pixel.
  const bool fast = refreshMode == HalDisplay::FAST_REFRESH;
  return asyncOk && display.supportsAsyncRefresh() ? display.displayGray16ImageAsync(grayImage_, fast)
                                                   : display.displayGray16Image(grayImage_, fast);
}

// displayGrayFrame for one panel rect: compose its rows (across the full
// line width — a windowed pass maps whole rows and its diff masks the
// columns) and refresh just the rect. False when the panel cannot window;
// the caller then takes the full-frame path.
bool GfxRenderer::displayGrayFrameRect(const int x, const int y, const int w, const int h) const {
  if (!grayImage_ || !display.supportsGray16ImageWindow()) return false;
  // Both want the full-path mode dispatch instead: fading fix forces
  // blocking refreshes, and a promoted refresh hands a chosen waveform to
  // the next full repaint. Let the caller's displayBufferAsync() run it.
  if (fadingFix || promotedRefreshPending_) return false;
  const int x0 = std::max(0, x);
  const int y0 = std::max(0, y);
  const int x1 = std::min<int>(panelWidth, x + w);
  const int y1 = std::min<int>(panelHeight, y + h);
  if (x0 >= x1 || y0 >= y1) return false;
  composeGrayImageRows(y0, y1);
  const bool ok = display.displayGray16ImageWindow(grayImage_, static_cast<uint16_t>(x0), static_cast<uint16_t>(y0),
                                                   static_cast<uint16_t>(x1 - x0), static_cast<uint16_t>(y1 - y0),
                                                   /*fast=*/true);
  return ok;
}

bool GfxRenderer::displayGrayFrameLogicalRect(int x, int y, int w, int h) const {
  if (uiScaleActive_) spRect(x, y, w, h);
  // Map both axes through the panel orientation: on a portrait UI over a
  // landscape panel, a UI row band lands on panel columns, so only a
  // compact rect stays a compact window.
  int ax, ay, bx, by;
  rotateCoordinates(orientation, x, y, &ax, &ay, panelWidth, panelHeight);
  rotateCoordinates(orientation, x + w - 1, y + h - 1, &bx, &by, panelWidth, panelHeight);
  const int px0 = std::min(ax, bx), py0 = std::min(ay, by);
  return displayGrayFrameRect(px0, py0, std::max(ax, bx) + 1 - px0, std::max(ay, by) + 1 - py0);
}

bool GfxRenderer::displayGray16Bitmap(const Bitmap& bitmap, int x, int y, int maxWidth, int maxHeight,
                                      const float cropX, const float cropY) const {
  if (uiScaleActive_) {
    const PhysicalScope off(*this);
    spRect(x, y, maxWidth, maxHeight);
    if (std::abs(maxWidth - bitmap.getWidth()) <= 1) maxWidth = bitmap.getWidth();
    if (std::abs(maxHeight - bitmap.getHeight()) <= 1) maxHeight = bitmap.getHeight();
    return displayGray16Bitmap(bitmap, x, y, maxWidth, maxHeight, cropX, cropY);
  }
  if (!display.supportsGray16Image() || display.isInverted()) return false;

  // Where the luminance comes from.
  Bitmap copy(bitmap.source(), false, false, bitmap.dataEnd());
  const Bitmap* gray = &bitmap;
  if (bitmap.getBpp() < 8) {
    if (copy.parseHeaders() != BmpReaderError::Ok || copy.getBpp() != 8 || copy.getWidth() != bitmap.getWidth() ||
        copy.getHeight() != bitmap.getHeight()) {
      return false;
    }
    gray = &copy;
  }

  const size_t imageBytes = static_cast<size_t>(panelWidth / 2) * panelHeight;
  if (!grayImage_)
    grayImage_ = static_cast<uint8_t*>(heap_caps_malloc(imageBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!grayImage_) return false;
  memset(grayImage_, 0, imageBytes);  // white

  // The placement drawBitmap() uses: crop, fit by scaling down only, offset.
  const int width = gray->getWidth();
  const int height = gray->getHeight();
  const int cropPixX = static_cast<int>(std::floor(width * cropX / 2.0f));
  const int cropPixY = static_cast<int>(std::floor(height * cropY / 2.0f));
  const float croppedWidth = (1.0f - cropX) * static_cast<float>(width);
  const float croppedHeight = (1.0f - cropY) * static_cast<float>(height);
  float scale = 1.0f;
  bool hasTargetBounds = false;
  if (maxWidth > 0 && croppedWidth > 0.0f) {
    scale = static_cast<float>(maxWidth) / croppedWidth;
    hasTargetBounds = true;
  }
  if (maxHeight > 0 && croppedHeight > 0.0f) {
    const float heightScale = static_cast<float>(maxHeight) / croppedHeight;
    scale = hasTargetBounds ? std::min(scale, heightScale) : heightScale;
    hasTargetBounds = true;
  }
  const bool isScaled = hasTargetBounds && scale < 1.0f;

  auto scratch = makeUniqueNoThrow<uint8_t[]>(static_cast<size_t>(width) + gray->getRowBytes());
  if (!scratch) return false;
  uint8_t* const lum = scratch.get();
  uint8_t* const raw = lum + width;
  // 256 gray values into 16 levels: an ordered dither between neighbouring
  // levels keeps smooth shading from banding.
  static constexpr uint8_t kBayer[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};
  const int screenWidth = getScreenWidth();
  const int screenHeight = getScreenHeight();
  const int stride = panelWidth / 2;
  for (int row = cropPixY; row < height - cropPixY; ++row) {
    int screenY = row - cropPixY;
    if (isScaled) screenY = static_cast<int>(std::floor(screenY * scale));
    screenY += y;
    if (screenY < 0) continue;
    if (screenY >= screenHeight) break;
    if (gray->readRowGray(row, lum, raw) != BmpReaderError::Ok) return false;
    for (int col = cropPixX; col < width - cropPixX; ++col) {
      int screenX = col - cropPixX;
      if (isScaled) screenX = static_cast<int>(std::floor(screenX * scale));
      screenX += x;
      if (screenX < 0) continue;
      if (screenX >= screenWidth) break;
      int px, py;
      rotateCoordinates(orientation, screenX, screenY, &px, &py, panelWidth, panelHeight);
      if (px < 0 || px >= panelWidth || py < 0 || py >= panelHeight) continue;
      const int fine = (255 - lum[col]) * 15;  // ink in 255ths of a level
      int ink = fine / 255;
      if ((fine % 255) * 32 > (kBayer[py & 3][px & 3] * 2 + 1) * 255) ++ink;
      uint8_t& byte = grayImage_[py * stride + (px >> 1)];
      const int shift = (px & 1) ? 0 : 4;
      byte = static_cast<uint8_t>((byte & ~(0x0F << shift)) | (ink << shift));
    }
  }

  // With the panel's own table for this one frame, then back to the UI's.
  if (grayLevelsApplied_) display.setGray16Levels(nullptr);
  const bool shown = display.displayGray16Image(grayImage_, false);
  if (grayLevelsApplied_) display.setGray16Levels(kGrayUiLevels);
  return shown;
}
#endif

// IMPORTANT: This function is in critical rendering path and is called for every pixel. Please keep it as simple and
// efficient as possible.
void GfxRenderer::drawPixel(const int x, const int y, const bool state) const {
  if (uiScaleActive_) {
    const PhysicalScope off(*this);
    fillRect(sp(x), sp(y), sp(x + 1) - sp(x), sp(y + 1) - sp(y), state);
    return;
  }
  if (x < clipLeft_ || y < clipTop_ || x >= clipRight_ || y >= clipBottom_) return;
  int phyX = 0;
  int phyY = 0;

  // Note: this call should be inlined for better performance
  rotateCoordinates(orientation, x, y, &phyX, &phyY, panelWidth, panelHeight);

  // Bounds checking against runtime panel dimensions
  if (phyX < 0 || phyX >= panelWidth || phyY < 0 || phyY >= panelHeight) {
    LOG_ERR("GFX", "!! Outside range (%d, %d) -> (%d, %d)", x, y, phyX, phyY);
    return;
  }

  // Tiled grayscale: redirect writes to the strip scratch and clip to the
  // current band. Single predictable branch on the hot per-pixel path.
  uint8_t* target = frameBuffer;
  uint32_t rowY = static_cast<uint32_t>(phyY);
  if (_stripActive) {
    if (phyY < _stripY0 || phyY >= _stripY0 + _stripRows) {
      return;  // pixel outside the band currently being rendered
    }
    target = _stripBuf;
    rowY = static_cast<uint32_t>(phyY - _stripY0);
  }

#if CROSSPOINT_GRAY_UI
  if (grayFrameActive_ && !_stripActive) grayInk_[phyY * panelWidth + phyX] = GRAY_FOLLOWS_FB;
#endif

#ifdef BOARD_HAS_PSRAM
  if (_grayPairMsb) {
    const uint32_t byteIndex = rowY * panelWidthBytes + phyX / 8;
    const uint8_t mask = 0x80u >> (phyX & 7);
    if (state)
      _grayPairMsb[byteIndex] &= static_cast<uint8_t>(~mask);
    else
      _grayPairMsb[byteIndex] |= mask;
  }
#endif
  // Calculate byte position and bit position
  const uint32_t byteIndex = rowY * panelWidthBytes + (phyX / 8);
  const uint8_t bitPosition = 7 - (phyX % 8);  // MSB first

  if (state) {
    target[byteIndex] &= ~(1 << bitPosition);  // Clear bit
  } else {
    target[byteIndex] |= 1 << bitPosition;  // Set bit
  }
}

int GfxRenderer::getTextWidth(const int fontId, const char* text, const EpdFontFamily::Style style,
                              const BidiUtils::BidiBaseDir baseDir) const {
  if (uiScaleActive_) {
    const PhysicalScope off(*this);
    return lp(getTextWidth(fontId, text, style, baseDir));
  }
  if (text == nullptr || *text == '\0') {
    return 0;
  }

  // Measure with the same font drawText would render with (see resolveTextFontId)
  // so wrapping, truncation and centering of non-Latin strings stay consistent.
  const int resolvedFontId = resolveTextFontId(fontId, text, style);
  const auto fontIt = fontMap.find(resolvedFontId);
  if (fontIt == fontMap.end()) {
    LOG_ERR("GFX", "Font %d not found", resolvedFontId);
    return 0;
  }

  std::string visual;
  const char* renderedText = resolveVisualText(text, visual, baseDir, fontMap, resolvedFontId, style).text;

  // Redirected to the SD fallback: batch-load the string's glyphs so the
  // per-codepoint measurement loop below doesn't fault them in one SD read
  // at a time (#2725).
  if (resolvedFontId != fontId || fontIt->second.hasGlyphFallback()) {
    ensureSdGlyphsResident(resolvedFontId, renderedText, style, true);
  }

  int w = 0, h = 0;
  fontIt->second.getTextDimensions(renderedText, &w, &h, style);
  return w;
}

void GfxRenderer::drawCenteredText(const int fontId, const int y, const char* text, const bool black,
                                   const EpdFontFamily::Style style, const BidiUtils::BidiBaseDir baseDir) const {
  const int x = (getScreenWidth() - getTextWidth(fontId, text, style, baseDir)) / 2;
  drawText(fontId, x, y, text, black, style, baseDir);
}

void GfxRenderer::drawText(const int fontId, const int x, const int y, const char* text, const bool black,
                           const EpdFontFamily::Style style, const BidiUtils::BidiBaseDir baseDir,
                           const int8_t tracking) const {
  if (uiScaleActive_) {
    const PhysicalScope off(*this);
    drawText(fontId, sp(x), sp(y), text, black, style, baseDir, tracking);
    return;
  }
  // cannot draw a NULL / empty string
  if (text == nullptr || *text == '\0') {
    return;
  }

  // Route non-Latin strings to the fallback font when the requested font
  // lacks the glyphs (e.g. Chinese book titles drawn with a Latin UI font).
  const int resolvedFontId = resolveTextFontId(fontId, text, style);

  std::string visual;
  const VisualText visualText = resolveVisualText(text, visual, baseDir, fontMap, resolvedFontId, style);
  drawVisualText(fontId, resolvedFontId, x, y, visualText.text, visualText.shaped, black, style, tracking);
}

void GfxRenderer::drawText(const int fontId, const int x, const int y, const LaidOutText& text, const bool black,
                           const EpdFontFamily::Style style, const BidiUtils::BidiBaseDir baseDir,
                           const int8_t tracking) const {
  if (uiScaleActive_) {
    const PhysicalScope off(*this);
    drawText(fontId, sp(x), sp(y), text, black, style, baseDir, tracking);
    return;
  }
  if (text.text == nullptr || *text.text == '\0') {
    return;
  }
  const int resolvedFontId = resolveTextFontId(fontId, text.text, style);
  std::string visual;
  const VisualText visualText = resolveLaidOutText(text, visual, baseDir, fontMap, resolvedFontId, style);
  drawVisualText(fontId, resolvedFontId, x, y, visualText.text, visualText.shaped, black, style, tracking);
}

void GfxRenderer::drawVisualText(const int fontId, const int resolvedFontId, const int x, const int y,
                                 const char* renderedText, const bool shapedText, const bool black,
                                 const EpdFontFamily::Style style, const int8_t tracking) const {
  // Baseline from the resolved font; when the string was redirected to the
  // fallback, the caller positioned this line with the REQUESTED font's
  // metrics (row bands, icon centering), so center the fallback's line box
  // inside the requested font's line box instead of letting a taller/shorter
  // fallback hang below or float above the row's visual center.
  int yPos = y + getFontAscenderSize(resolvedFontId);
  if (resolvedFontId != fontId) {
    yPos += (getLineHeight(fontId) - getLineHeight(resolvedFontId)) / 2;
  }
  int lastBaseX = x;
  int lastBaseLeft = 0;
  int lastBaseWidth = 0;
  int lastBaseTop = 0;
  int32_t prevAdvanceFP = 0;  // 12.4 fixed-point: prev glyph's advance + next kern for snap

  const int smallFontId = (style & EpdFontFamily::SMALL_CAPS) ? smallCapsFontId(resolvedFontId) : 0;
  if (fontCacheManager_ && fontCacheManager_->isScanning()) {
    fontCacheManager_->recordText(renderedText, resolvedFontId, style);
    if (smallFontId != 0) fontCacheManager_->recordText(renderedText, smallFontId, style);
    return;
  }
  const EpdFontFamily* smallFont = smallFontId != 0 ? &fontMap.find(smallFontId)->second : nullptr;
  bool prevFromSmallFont = false;

  const auto fontIt = fontMap.find(resolvedFontId);
  if (fontIt == fontMap.end()) {
    LOG_ERR("GFX", "Font %d not found", resolvedFontId);
    return;
  }
  const auto& font = fontIt->second;
  // Batch-load SD UI glyphs before the loop so a label uses one prewarm pass.
  if (resolvedFontId != fontId || font.hasGlyphFallback()) {
    ensureSdGlyphsResident(resolvedFontId, renderedText, style, false);
  }

  const char* textCursor = renderedText;
  uint32_t cp;
  uint32_t prevCp = 0;
  shaping::PendingGlyph shaped;
  while ((cp = utf8NextCodepoint(reinterpret_cast<const uint8_t**>(&textCursor)))) {
    if (shapedText && shaped.consume(cp)) continue;
    const bool isShapedGlyph = shapedText && shaping::isGlyphToken(cp);
    // RTL vowel marks (Hebrew niqqud, Arabic harakat) ride the combining-mark
    // path: zero-advance overlays on the preceding base glyph (applyBidiVisual
    // emits base-then-marks per UAX#9 L3). anchorFor pins position-sensitive
    // niqqud (dagesh, shin/sin dots, holam) to their spot on the base; other
    // marks stay centered, raised above the base or (kasra) at their
    // font-native position. Fonts without their glyphs — the built-ins — miss
    // the getGlyph lookup and skip them, as before.
    if (!isShapedGlyph && (utf8IsCombiningMark(cp) || BidiUtils::isTransparentMark(cp))) {
      // getGlyph falls back to U+FFFD, which would be stamped over the base.
      if (!font.hasCodepoint(cp, style)) continue;
      const auto combiningGlyph = font.getGlyph(cp, style);
      if (!combiningGlyph) continue;
      const auto anchor = combiningMark::anchorFor(cp);
      const int raiseBy =
          combiningMark::raiseAboveBase(anchor, combiningGlyph->top, combiningGlyph->height, lastBaseTop);
      const int combiningX = combiningMark::anchorOver(anchor, lastBaseX, lastBaseLeft, lastBaseWidth,
                                                       combiningGlyph->left, combiningGlyph->width);
      renderCharImpl<TextRotation::None>(*this, renderMode, font, cp, combiningX, yPos - raiseBy, black, style);
      continue;
    }

    const uint32_t smallCapCp = (style & EpdFontFamily::SMALL_CAPS) ? utf8SmallCapsUpper(cp) : cp;
    const bool isSmallCap = smallCapCp != cp;
    if (style & EpdFontFamily::SMALL_CAPS) {
      cp = smallCapCp;  // no ligatures: small caps set each letter separately
    } else if (!isShapedGlyph) {
      cp = font.applyLigatures(cp, textCursor, style);
    }

    const bool isSupSub = (style & (EpdFontFamily::SUP | EpdFontFamily::SUB)) != 0;
    const bool fromSmallFont = isSmallCap && smallFont != nullptr && !isSupSub;
    const EpdFontFamily& glyphFont = fromSmallFont ? *smallFont : font;
    EpdGlyph scratch;
    const EpdGlyph* glyph = glyphFont.getGlyphMetrics(cp, scratch, style);
    // Neither the UI font nor its built-in fallback covers cp.
    if (!glyph && !isShapedGlyph && glyphFont.hasGlyphFallback()) continue;

    // Differential rounding: snap (previous advance + current kern) as one unit so
    // identical character pairs always produce the same pixel step regardless of
    // where they fall on the line. No kern across a small caps font switch.
    if (prevCp != 0) {
      const auto kernFP = prevFromSmallFont == fromSmallFont
                              ? kernUnlessShaped(glyphFont, prevCp, cp, style, shapedText)
                              : 0;  // 4.4 fixed-point kern
      lastBaseX += fp4::toPixel(prevAdvanceFP + kernFP) + trackingUnlessShaped(prevCp, cp, tracking, shapedText);
    }

    lastBaseLeft = glyph ? glyph->left : 0;
    lastBaseWidth = glyph ? glyph->width : 0;
    lastBaseTop = glyph ? glyph->top : 0;
    // 12.4 fixed-point, scaled with a scaled glyph so the cursor moves by the space it occupies.
    prevAdvanceFP =
        scaledGlyph::advanceFP(shaped.advanceOr(glyph ? glyph->advanceX : 0), isSupSub, isSmallCap, fromSmallFont);
    int dx = shaped.dx;
    int dy = shaped.dy;
    shaped.reset();

    if (isSupSub) {
      dx /= 2;
      dy /= 2;
      // yPos already carries the vertical offset applied by TextBlock::render().
      renderCharScaled(*this, renderMode, font, cp, lastBaseX + dx, yPos + dy, black, style,
                       scaledGlyph::SUP_SUB_SCALE_NUM, scaledGlyph::SUP_SUB_SCALE_DEN);
    } else if (isSmallCap && !fromSmallFont) {
      renderCharScaled(*this, renderMode, font, cp, lastBaseX, yPos, black, style, scaledGlyph::SMALL_CAPS_SCALE_NUM,
                       scaledGlyph::SMALL_CAPS_SCALE_DEN);
    } else {
      renderCharImpl<TextRotation::None>(*this, renderMode, glyphFont, cp, lastBaseX + dx, yPos + dy, black, style);
    }
    prevCp = cp;
    prevFromSmallFont = fromSmallFont;
  }
}

int GfxRenderer::smallCapsFontId(const int fontId) const {
  const int id = resolveFontVariant(fontId, SMALL_CAPS_FONT_SCALE);
  return id != 0 && id != fontId && ensureFontLoaded(id) ? id : 0;
}

namespace {
const char* resolveBidiText(const char* text, std::string& visualBuffer, const BidiUtils::BidiBaseDir baseDir) {
  if (BidiUtils::applyBidiVisual(text, visualBuffer, static_cast<int>(baseDir)) && !visualBuffer.empty()) {
    return visualBuffer.c_str();
  }
  return text;
}

// Replaces codepoints in the shaping-token planes (ShapingTokens.h) with
// U+FFFD, the glyph fonts draw for a codepoint they lack, so the draw loops
// never read text as tokens. Only called for text utf8ScanText() found them in.
const char* replaceTokenPlanes(const char* text, std::string& visualBuffer) {
  std::string replaced;
  replaced.reserve(strlen(text));
  const auto* p = reinterpret_cast<const unsigned char*>(text);
  while (*p) {
    const unsigned char* start = p;
    if (shaping::inTokenPlanes(utf8NextCodepoint(&p))) {
      utf8AppendCodepoint(REPLACEMENT_GLYPH, replaced);
    } else {
      replaced.append(reinterpret_cast<const char*>(start), p - start);
    }
  }
  visualBuffer.swap(replaced);
  return visualBuffer.c_str();
}

// Draw, measure and prewarm all consume this stream, so every path sees the
// same bidi-reordered, Arabic-shaped codepoints and, for complex scripts, the
// same shaped glyph tokens. `shapingFont` is the resolved font the stream will
// be drawn with: glyph tokens are only meaningful to the font that made them.
// Fonts that cannot shape fall back to reordering Indic vowel signs. `text`
// contains a complex script (utf8ScanText).
VisualText resolveComplexText(const char* text, std::string& visualBuffer, const EpdFontFamily* font,
                              const EpdFontFamily::Style style) {
  const auto* shapingFont = font ? font->getData(style) : nullptr;
  bool canShape = shapingFont && shapingFont->shapeHandler;
  if (canShape && font->hasGlyphFallback()) {
    // A missing input character would become a glyph ID of zero, losing the
    // original codepoint before the per-glyph fallback can see it.
    const EpdFont face(shapingFont);
    auto* cursor = reinterpret_cast<const uint8_t*>(text);
    while (const uint32_t cp = utf8NextCodepoint(&cursor)) {
      const bool visibleIndic = indic::scriptOf(cp) || (indic::isShared(cp) && cp != indic::ZWJ && cp != indic::ZWNJ);
      if (visibleIndic && !face.hasCodepoint(cp)) {
        canShape = false;
        break;
      }
    }
  }
  std::string rewritten;
  const bool shaped = canShape && shapingFont->shapeHandler(shapingFont->glyphMissCtx, text, &rewritten);
  if (!shaped && !indicReorderForDisplay(text, rewritten)) return {text, false};
  visualBuffer.swap(rewritten);
  return {visualBuffer.c_str(), shaped};
}

VisualText resolveVisualText(const char* text, std::string& visualBuffer, const BidiUtils::BidiBaseDir baseDir,
                             const std::map<int, EpdFontFamily>& fonts, const int fontId,
                             const EpdFontFamily::Style style) {
  if (!text || *text == '\0') return {text, false};
  // Bidi reorders and mirrors codepoints but adds none from these ranges.
  const Utf8TextScan scan = utf8ScanText(text);
  const char* plain =
      scan.rtl || baseDir == BidiUtils::BidiBaseDir::RTL ? resolveBidiText(text, visualBuffer, baseDir) : text;
  if (scan.tokenPlanes) plain = replaceTokenPlanes(plain, visualBuffer);
  if (!scan.complexScript) return {plain, false};
  const auto it = fonts.find(fontId);
  return resolveComplexText(plain, visualBuffer, it == fonts.end() ? nullptr : &it->second, style);
}

// A laid-out word draws its stored display form as is. Without one it was
// measured as it is, or layout dropped a form that measured differently
// (ParsedText::extractLine); either way it is resolved like any string.
VisualText resolveLaidOutText(const GfxRenderer::LaidOutText& text, std::string& visualBuffer,
                              const BidiUtils::BidiBaseDir baseDir, const std::map<int, EpdFontFamily>& fonts,
                              const int fontId, const EpdFontFamily::Style style) {
  if (text.display != nullptr) return {text.display, true};
  return resolveVisualText(text.text, visualBuffer, baseDir, fonts, fontId, style);
}
}  // namespace

void GfxRenderer::drawLine(int x1, int y1, int x2, int y2, const bool state) const {
  if (uiScaleActive_) {
    const PhysicalScope off(*this);
    drawLine(sp(x1), sp(y1), sp(x2), sp(y2), spw(1), state);
    return;
  }
  if (fontCacheManager_ && fontCacheManager_->isScanning()) return;
  if (x1 == x2) {
    if (y2 < y1) {
      std::swap(y1, y2);
    }
    for (int y = y1; y <= y2; y++) {
      drawPixel(x1, y, state);
    }
  } else if (y1 == y2) {
    if (x2 < x1) {
      std::swap(x1, x2);
    }
    for (int x = x1; x <= x2; x++) {
      drawPixel(x, y1, state);
    }
  } else {
    // Bresenham's line algorithm — integer arithmetic only
    int dx = x2 - x1;
    int dy = y2 - y1;
    int sx = (dx > 0) ? 1 : -1;
    int sy = (dy > 0) ? 1 : -1;
    dx = sx * dx;  // abs
    dy = sy * dy;  // abs

    int err = dx - dy;
    while (true) {
      drawPixel(x1, y1, state);
      if (x1 == x2 && y1 == y2) break;
      int e2 = 2 * err;
      if (e2 > -dy) {
        err -= dy;
        x1 += sx;
      }
      if (e2 < dx) {
        err += dx;
        y1 += sy;
      }
    }
  }
}

void GfxRenderer::drawLine(int x1, int y1, int x2, int y2, const int lineWidth, const bool state) const {
  if (uiScaleActive_) {
    const PhysicalScope off(*this);
    drawLine(sp(x1), sp(y1), sp(x2), sp(y2), spw(lineWidth), state);
    return;
  }
  for (int i = 0; i < lineWidth; i++) {
    drawLine(x1, y1 + i, x2, y2 + i, state);
  }
}

void GfxRenderer::drawRect(int x, int y, int width, int height, const bool state) const {
  if (uiScaleActive_) {
    const PhysicalScope off(*this);
    spRect(x, y, width, height);
    drawRect(x, y, width, height, spw(1), state);
    return;
  }
  drawLine(x, y, x + width - 1, y, state);
  drawLine(x + width - 1, y, x + width - 1, y + height - 1, state);
  drawLine(x + width - 1, y + height - 1, x, y + height - 1, state);
  drawLine(x, y, x, y + height - 1, state);
}

// Border is inside the rectangle
void GfxRenderer::drawRect(int x, int y, int width, int height, const int lineWidth, const bool state) const {
  if (uiScaleActive_) {
    const PhysicalScope off(*this);
    spRect(x, y, width, height);
    drawRect(x, y, width, height, spw(lineWidth), state);
    return;
  }
  // Keep the border inside [x, x+width) like the thin overload: the previous
  // right/bottom edges at x+width / y+height sat one pixel outside the rect,
  // so stroked boxes looked shifted against fills computed from the rect.
  for (int i = 0; i < lineWidth; i++) {
    drawLine(x + i, y + i, x + width - 1 - i, y + i, state);
    drawLine(x + width - 1 - i, y + i, x + width - 1 - i, y + height - 1 - i, state);
    drawLine(x + width - 1 - i, y + height - 1 - i, x + i, y + height - 1 - i, state);
    drawLine(x + i, y + height - 1 - i, x + i, y + i, state);
  }
}

void GfxRenderer::drawArc(const int maxRadius, const int cx, const int cy, const int xDir, const int yDir,
                          const int lineWidth, const bool state) const {
  if (uiScaleActive_) {
    const PhysicalScope off(*this);
    drawArc(sp(maxRadius), sp(cx), sp(cy), xDir, yDir, spw(lineWidth), state);
    return;
  }
  const int stroke = std::min(lineWidth, maxRadius);
  const int innerRadius = std::max(maxRadius - stroke, 0);
  const int outerRadius = maxRadius;

  if (outerRadius <= 0) {
    return;
  }

  const int outerRadiusSq = outerRadius * outerRadius;
  const int innerRadiusSq = innerRadius * innerRadius;

  int xOuter = outerRadius;
  int xInner = innerRadius;

  for (int dy = 0; dy <= outerRadius; ++dy) {
    while (xOuter > 0 && (xOuter * xOuter + dy * dy) > outerRadiusSq) {
      --xOuter;
    }
    // Keep the smallest x that still lies outside/at the inner radius,
    // i.e. (x^2 + y^2) >= innerRadiusSq.
    while (xInner > 0 && ((xInner - 1) * (xInner - 1) + dy * dy) >= innerRadiusSq) {
      --xInner;
    }

    if (xOuter < xInner) {
      continue;
    }

    const int x0 = cx + xDir * xInner;
    const int x1 = cx + xDir * xOuter;
    const int left = std::min(x0, x1);
    const int width = std::abs(x1 - x0) + 1;
    const int py = cy + yDir * dy;

    fillRect(left, py, width, 1, state);
  }
#if CROSSPOINT_GRAY_UI
  if (grayFrameActive_) grayArcEdge(outerRadius, innerRadius, cx, cy, xDir, yDir, state ? 15 : 0);
#endif
};

// Border is inside the rectangle, rounded corners
void GfxRenderer::drawRoundedRect(const int x, const int y, const int width, const int height, const int lineWidth,
                                  const int cornerRadius, bool state) const {
  drawRoundedRect(x, y, width, height, lineWidth, cornerRadius, true, true, true, true, state);
}

// Border is inside the rectangle, rounded corners
void GfxRenderer::drawRoundedRect(int x, int y, int width, int height, const int lineWidth, const int cornerRadius,
                                  bool roundTopLeft, bool roundTopRight, bool roundBottomLeft, bool roundBottomRight,
                                  bool state) const {
  if (uiScaleActive_) {
    const PhysicalScope off(*this);
    spRect(x, y, width, height);
    drawRoundedRect(x, y, width, height, spw(lineWidth), sp(cornerRadius), roundTopLeft, roundTopRight, roundBottomLeft,
                    roundBottomRight, state);
    return;
  }
  if (lineWidth <= 0 || width <= 0 || height <= 0) {
    return;
  }

  const int maxRadius = std::min({cornerRadius, width / 2, height / 2});
  if (maxRadius <= 0) {
    drawRect(x, y, width, height, lineWidth, state);
    return;
  }

  const int stroke = std::min(lineWidth, maxRadius);
  const int right = x + width - 1;
  const int bottom = y + height - 1;

  const int horizontalWidth = width - 2 * maxRadius;
  if (horizontalWidth > 0) {
    if (roundTopLeft || roundTopRight) {
      fillRect(x + maxRadius, y, horizontalWidth, stroke, state);
    }
    if (roundBottomLeft || roundBottomRight) {
      fillRect(x + maxRadius, bottom - stroke + 1, horizontalWidth, stroke, state);
    }
  }

  const int verticalHeight = height - 2 * maxRadius;
  if (verticalHeight > 0) {
    if (roundTopLeft || roundBottomLeft) {
      fillRect(x, y + maxRadius, stroke, verticalHeight, state);
    }
    if (roundTopRight || roundBottomRight) {
      fillRect(right - stroke + 1, y + maxRadius, stroke, verticalHeight, state);
    }
  }

  if (roundTopLeft) {
    drawArc(maxRadius, x + maxRadius, y + maxRadius, -1, -1, lineWidth, state);
  }
  if (roundTopRight) {
    drawArc(maxRadius, right - maxRadius, y + maxRadius, 1, -1, lineWidth, state);
  }
  if (roundBottomRight) {
    drawArc(maxRadius, right - maxRadius, bottom - maxRadius, 1, 1, lineWidth, state);
  }
  if (roundBottomLeft) {
    drawArc(maxRadius, x + maxRadius, bottom - maxRadius, -1, 1, lineWidth, state);
  }
}

void GfxRenderer::fillRect(int x, int y, int width, int height, const bool state) const {
  if (uiScaleActive_) {
    const PhysicalScope off(*this);
    spRect(x, y, width, height);
    fillRect(x, y, width, height, state);
    return;
  }
  if (state) {
    fillRectImpl<Color::Black>(x, y, width, height);
  } else {
    fillRectImpl<Color::White>(x, y, width, height);
  }
}

// NOTE: Those are in critical path, and need to be templated to avoid runtime checks for every pixel.
// Any branching must be done outside the loops to avoid performance degradation.
template <>
void GfxRenderer::drawPixelDither<Color::LightGray>(const int x, const int y) const {
  drawPixel(x, y, x % 2 == 0 && y % 2 == 0);
#if CROSSPOINT_GRAY_UI_FULL_TONE
  if (grayFrameActive_ && !uiScaleActive_) grayBlend(x, y, GRAY_LIGHT_INK, 256);
#endif
}

template <>
void GfxRenderer::drawPixelDither<Color::DarkGray>(const int x, const int y) const {
  drawPixel(x, y, (x + y) % 2 == 0);  // TODO: maybe find a better pattern?
#if CROSSPOINT_GRAY_UI_FULL_TONE
  if (grayFrameActive_ && !uiScaleActive_) grayBlend(x, y, GRAY_DARK_INK, 256);
#endif
}

void GfxRenderer::fillRectDither(int x, int y, int width, int height, Color color, const DitherMode mode) const {
  if (uiScaleActive_) {
    const PhysicalScope off(*this);
    spRect(x, y, width, height);
    fillRectDither(x, y, width, height, color, mode);
    return;
  }
  if (mode == DitherMode::PreserveInk && color == Color::White) return;
  switch (color) {
    case Color::Clear:
      break;
    case Color::Black:
      fillRectImpl<Color::Black>(x, y, width, height);
      break;
    case Color::White:
      fillRectImpl<Color::White>(x, y, width, height);
      break;
    case Color::LightGray:
      fillRectImpl<Color::LightGray>(x, y, width, height, mode);
      break;
    case Color::DarkGray:
      fillRectImpl<Color::DarkGray>(x, y, width, height, mode);
      break;
  }
}

template <Color C>
void GfxRenderer::fillRectImpl(const int x, const int y, const int width, const int height,
                               const DitherMode mode) const {
#ifdef BOARD_HAS_PSRAM
  if (_grayPairMsb) {
    uint8_t* lsb = _stripBuf;
    uint8_t* msb = _grayPairMsb;
    _grayPairMsb = nullptr;
    fillRectImpl<C>(x, y, width, height, mode);
    _stripBuf = msb;
    fillRectImpl<C>(x, y, width, height, mode);
    _stripBuf = lsb;
    _grayPairMsb = msb;
    return;
  }
#endif
  if constexpr (C == Color::Clear) return;
  if (width <= 0 || height <= 0) return;
  if (fontCacheManager_ && fontCacheManager_->isScanning()) return;

  // Clip in logical space.
  const int screenW = getScreenWidth();
  const int screenH = getScreenHeight();
  const int lx0 = std::max({0, x, clipLeft_});
  const int ly0 = std::max({0, y, clipTop_});
  const int lx1 = std::min({screenW, x + width, clipRight_});
  const int ly1 = std::min({screenH, y + height, clipBottom_});
  if (lx0 >= lx1 || ly0 >= ly1) return;

  // Rotate the two opposing logical corners into physical-framebuffer space.
  // The bounding rect in physical space is the rect we need to fill — rotation
  // is rigid (no shear/stretch) so the bbox of the two corners IS the rect.
  int paX, paY, pbX, pbY;
  rotateCoordinates(orientation, lx0, ly0, &paX, &paY, panelWidth, panelHeight);
  rotateCoordinates(orientation, lx1 - 1, ly1 - 1, &pbX, &pbY, panelWidth, panelHeight);

  const int phyX0 = std::min(paX, pbX);
  const int phyX1 = std::max(paX, pbX);  // inclusive
  int phyY0 = std::min(paY, pbY);
  int phyY1 = std::max(paY, pbY);

  // Strip mode: clip Y range to the active band and redirect writes.
  uint8_t* target = getWriteTarget();
  const int originY = getWriteOriginY();
  const int writeRows = getWriteRows();
  phyY0 = std::max(phyY0, originY);
  phyY1 = std::min(phyY1, originY + writeRows - 1);
  if (phyY0 > phyY1) return;

  // Bit/byte layout: MSB-first within a byte, so phyX → bit (7 - (phyX & 7)).
  // Head and tail masks cover only the in-rect bits of the first/last byte.
#if CROSSPOINT_GRAY_UI
  if (grayFrameActive_ && !_stripActive) {
#if CROSSPOINT_GRAY_UI_FULL_TONE
    // Solid fills follow the framebuffer; the dither colors become a flat level.
    const uint8_t ink = C == Color::LightGray ? GRAY_LIGHT_INK : C == Color::DarkGray ? GRAY_DARK_INK : GRAY_FOLLOWS_FB;
    grayFill(phyX0, phyY0, phyX1, phyY1, ink, ink != GRAY_FOLLOWS_FB && mode == DitherMode::PreserveInk);
#else
    // Every fill, dithered ones included, follows the framebuffer. A dither
    // added over existing ink leaves that ink's levels alone.
    if (mode != DitherMode::PreserveInk) grayFill(phyX0, phyY0, phyX1, phyY1, GRAY_FOLLOWS_FB, false);
#endif
  }
#endif

  const int byteStart = phyX0 >> 3;
  const int byteEnd = phyX1 >> 3;  // inclusive
  const uint8_t headMask = static_cast<uint8_t>(0xFFu >> (phyX0 & 7));
  const uint8_t tailMask = static_cast<uint8_t>(0xFFu << (7 - (phyX1 & 7)));
  const int32_t panelStride = static_cast<int32_t>(panelWidthBytes);

  if constexpr (C == Color::Black || C == Color::White) {
    // Solid fill. Framebuffer: 0 = black, 1 = white.
    const uint8_t fillByte = (C == Color::Black) ? 0x00u : 0xFFu;
    for (int py = phyY0; py <= phyY1; ++py) {
      uint8_t* row = target + static_cast<int32_t>(py - originY) * panelStride;
      if (byteStart == byteEnd) {
        const uint8_t mask = headMask & tailMask;
        if constexpr (C == Color::Black) {
          row[byteStart] &= static_cast<uint8_t>(~mask);
        } else {
          row[byteStart] |= mask;
        }
      } else {
        if constexpr (C == Color::Black) {
          row[byteStart] &= static_cast<uint8_t>(~headMask);
          if (byteEnd > byteStart + 1) {
            memset(row + byteStart + 1, fillByte, byteEnd - byteStart - 1);
          }
          row[byteEnd] &= static_cast<uint8_t>(~tailMask);
        } else {
          row[byteStart] |= headMask;
          if (byteEnd > byteStart + 1) {
            memset(row + byteStart + 1, fillByte, byteEnd - byteStart - 1);
          }
          row[byteEnd] |= tailMask;
        }
      }
    }
  } else {
    // Dither (LightGray / DarkGray). Both patterns have period 2 in logical
    // (x, y), so per physical row we precompute one byte that represents the
    // pattern across an 8-pixel stretch — every full byte in the row uses
    // that same value.
    //
    // dlxPerPhyX / dlyPerPhyX: how logical (x, y) change as phyX increments
    // along a physical row. Derived from inverting rotateCoordinates.
    int dlxPerPhyX = 0, dlyPerPhyX = 0;
    switch (orientation) {
      case Portrait:
        dlxPerPhyX = 0;
        dlyPerPhyX = 1;
        break;
      case PortraitInverted:
        dlxPerPhyX = 0;
        dlyPerPhyX = -1;
        break;
      case LandscapeClockwise:
        dlxPerPhyX = -1;
        dlyPerPhyX = 0;
        break;
      case LandscapeCounterClockwise:
        dlxPerPhyX = 1;
        dlyPerPhyX = 0;
        break;
    }

    // The dither pattern has period 2 in logical space, and each orientation
    // maps py to logical coords with a fixed parity relationship. The
    // blackMask byte therefore repeats with period 2 in py. Precompute both
    // variants outside the row loop to eliminate the per-row switch + 8-bit
    // construction loop.
    uint8_t blackMasks[2];
    for (int parityIdx = 0; parityIdx < 2; ++parityIdx) {
      const int samplePy = phyY0 + parityIdx;
      int lxBase = 0, lyBase = 0;
      switch (orientation) {
        case Portrait:
          lxBase = panelHeight - 1 - samplePy;
          lyBase = byteStart * 8;
          break;
        case PortraitInverted:
          lxBase = samplePy;
          lyBase = panelWidth - 1 - byteStart * 8;
          break;
        case LandscapeClockwise:
          lxBase = panelWidth - 1 - byteStart * 8;
          lyBase = panelHeight - 1 - samplePy;
          break;
        case LandscapeCounterClockwise:
          lxBase = byteStart * 8;
          lyBase = samplePy;
          break;
      }
      uint8_t mask = 0;
      for (int b = 0; b < 8; ++b) {
        const int lx = lxBase + b * dlxPerPhyX;
        const int ly = lyBase + b * dlyPerPhyX;
        bool isBlack;
        if constexpr (C == Color::LightGray) {
          isBlack = ((lx & 1) == 0) && ((ly & 1) == 0);
        } else {  // DarkGray
          isBlack = (((lx + ly) & 1) == 0);
        }
        if (isBlack) mask |= static_cast<uint8_t>(1u << (7 - b));
      }
      blackMasks[samplePy & 1] = mask;
    }

    for (int py = phyY0; py <= phyY1; ++py) {
      const uint8_t blackMask = blackMasks[py & 1];
      const uint8_t whiteMask = static_cast<uint8_t>(~blackMask);

      uint8_t* row = target + static_cast<int32_t>(py - originY) * panelStride;
      switch (mode) {
        case DitherMode::PreserveInk:
          for (int byte = byteStart; byte <= byteEnd; ++byte) {
            uint8_t mask = blackMask;
            if (byte == byteStart) mask &= headMask;
            if (byte == byteEnd) mask &= tailMask;
            row[byte] &= static_cast<uint8_t>(~mask);
          }
          continue;
        case DitherMode::Replace:
          break;
      }

      // Replace writes both inks inside the rectangle and leaves other pixels untouched.
      if (byteStart == byteEnd) {
        const uint8_t rectMask = headMask & tailMask;
        row[byteStart] = static_cast<uint8_t>((row[byteStart] & ~rectMask) | (rectMask & whiteMask));
      } else {
        row[byteStart] = static_cast<uint8_t>((row[byteStart] & ~headMask) | (headMask & whiteMask));
        if (byteEnd > byteStart + 1) {
          // Period 2, so every full byte in this row is exactly whiteMask.
          memset(row + byteStart + 1, whiteMask, byteEnd - byteStart - 1);
        }
        row[byteEnd] = static_cast<uint8_t>((row[byteEnd] & ~tailMask) | (tailMask & whiteMask));
      }
    }
  }
}

template void GfxRenderer::fillRectImpl<Color::Black>(int, int, int, int, DitherMode) const;
template void GfxRenderer::fillRectImpl<Color::White>(int, int, int, int, DitherMode) const;
template void GfxRenderer::fillRectImpl<Color::LightGray>(int, int, int, int, DitherMode) const;
template void GfxRenderer::fillRectImpl<Color::DarkGray>(int, int, int, int, DitherMode) const;

void GfxRenderer::maskRoundedRectOutsideCorners(int x, int y, int width, int height, const int radius,
                                                const Color color) const {
  if (uiScaleActive_) {
    const PhysicalScope off(*this);
    spRect(x, y, width, height);
    maskRoundedRectOutsideCorners(x, y, width, height, sp(radius), color);
    return;
  }
  if (radius <= 0 || color == Color::Clear) {
    return;
  }

  const int rr = radius - 1;
  const int rr2 = rr * rr;
  for (int dy = 0; dy < radius; dy++) {
    for (int dx = 0; dx < radius; dx++) {
      const int tx = rr - dx;
      const int ty = rr - dy;
      if (tx * tx + ty * ty > rr2) {
        if (color == Color::White || color == Color::Black) {
          bool state = color == Color::Black;
          drawPixel(x + dx, y + dy, state);                           // top-left
          drawPixel(x + width - 1 - dx, y + dy, state);               // top-right
          drawPixel(x + dx, y + height - 1 - dy, state);              // bottom-left
          drawPixel(x + width - 1 - dx, y + height - 1 - dy, state);  // bottom-right
        } else if (color == Color::LightGray) {
          drawPixelDither<Color::LightGray>(x + dx, y + dy);                           // top-left
          drawPixelDither<Color::LightGray>(x + width - 1 - dx, y + dy);               // top-right
          drawPixelDither<Color::LightGray>(x + dx, y + height - 1 - dy);              // bottom-left
          drawPixelDither<Color::LightGray>(x + width - 1 - dx, y + height - 1 - dy);  // bottom-right
        } else if (color == Color::DarkGray) {
          drawPixelDither<Color::DarkGray>(x + dx, y + dy);                           // top-left
          drawPixelDither<Color::DarkGray>(x + width - 1 - dx, y + dy);               // top-right
          drawPixelDither<Color::DarkGray>(x + dx, y + height - 1 - dy);              // bottom-left
          drawPixelDither<Color::DarkGray>(x + width - 1 - dx, y + height - 1 - dy);  // bottom-right
        }
      }
#if CROSSPOINT_GRAY_UI
      else if (grayFrameActive_ && (CROSSPOINT_GRAY_UI_FULL_TONE || color == Color::Black || color == Color::White)) {
        // Kept pixels within half a pixel of the cut take part of the mask color.
        const int coverage = static_cast<int>((sqrtf(static_cast<float>(tx * tx + ty * ty)) - rr + 0.5f) * 256);
        if (coverage > 0) {
          const int ink = color == Color::Black       ? 15
                          : color == Color::DarkGray  ? GRAY_DARK_INK
                          : color == Color::LightGray ? GRAY_LIGHT_INK
                                                      : 0;
          grayBlend(x + dx, y + dy, ink, coverage);
          grayBlend(x + width - 1 - dx, y + dy, ink, coverage);
          grayBlend(x + dx, y + height - 1 - dy, ink, coverage);
          grayBlend(x + width - 1 - dx, y + height - 1 - dy, ink, coverage);
        }
      }
#endif
    }
  }
}

template <Color color>
void GfxRenderer::fillArc(const int maxRadius, const int cx, const int cy, const int xDir, const int yDir) const {
  if (maxRadius <= 0) return;

  if constexpr (color == Color::Clear) {
    return;
  }

  const int radiusSq = maxRadius * maxRadius;

  // Avoid sqrt by scanning from outer radius inward while y grows.
  int x = maxRadius;
  for (int dy = 0; dy <= maxRadius; ++dy) {
    while (x > 0 && (x * x + dy * dy) > radiusSq) {
      --x;
    }
    if (x < 0) break;

    const int py = cy + yDir * dy;
    if (py < 0 || py >= getScreenHeight()) continue;

    int x0 = cx;
    int x1 = cx + xDir * x;
    if (x0 > x1) std::swap(x0, x1);
    const int width = x1 - x0 + 1;

    if (width <= 0) continue;

    if constexpr (color == Color::Black) {
      fillRect(x0, py, width, 1, true);
    } else if constexpr (color == Color::White) {
      fillRect(x0, py, width, 1, false);
    } else {
      // LightGray / DarkGray: use existing dithered fill path.
      fillRectDither(x0, py, width, 1, color);
    }
  }
#if CROSSPOINT_GRAY_UI
  // Without full tone the dither colors stay a dither, edge included.
  if (grayFrameActive_ && (CROSSPOINT_GRAY_UI_FULL_TONE || color == Color::Black || color == Color::White)) {
    const int ink = color == Color::Black       ? 15
                    : color == Color::DarkGray  ? GRAY_DARK_INK
                    : color == Color::LightGray ? GRAY_LIGHT_INK
                                                : 0;
    grayArcEdge(maxRadius, 0, cx, cy, xDir, yDir, ink);
  }
#endif
}

void GfxRenderer::fillRoundedRect(const int x, const int y, const int width, const int height, const int cornerRadius,
                                  const Color color) const {
  fillRoundedRect(x, y, width, height, cornerRadius, true, true, true, true, color);
}

void GfxRenderer::fillRoundedRect(int x, int y, int width, int height, const int cornerRadius, bool roundTopLeft,
                                  bool roundTopRight, bool roundBottomLeft, bool roundBottomRight,
                                  const Color color) const {
  if (uiScaleActive_) {
    const PhysicalScope off(*this);
    spRect(x, y, width, height);
    fillRoundedRect(x, y, width, height, sp(cornerRadius), roundTopLeft, roundTopRight, roundBottomLeft,
                    roundBottomRight, color);
    return;
  }
  if (width <= 0 || height <= 0) {
    return;
  }

  // Assume if we're not rounding all corners then we are only rounding one side
  const int roundedSides = (!roundTopLeft || !roundTopRight || !roundBottomLeft || !roundBottomRight) ? 1 : 2;
  const int maxRadius = std::min({cornerRadius, width / roundedSides, height / roundedSides});
  if (maxRadius <= 0) {
    fillRectDither(x, y, width, height, color);
    return;
  }

  const int horizontalWidth = width - 2 * maxRadius;
  if (horizontalWidth > 0) {
    fillRectDither(x + maxRadius + 1, y, horizontalWidth - 2, height, color);
  }

  const int leftFillTop = y + (roundTopLeft ? (maxRadius + 1) : 0);
  const int leftFillBottom = y + height - 1 - (roundBottomLeft ? (maxRadius + 1) : 0);
  if (leftFillBottom >= leftFillTop) {
    fillRectDither(x, leftFillTop, maxRadius + 1, leftFillBottom - leftFillTop + 1, color);
  }

  const int rightFillTop = y + (roundTopRight ? (maxRadius + 1) : 0);
  const int rightFillBottom = y + height - 1 - (roundBottomRight ? (maxRadius + 1) : 0);
  if (rightFillBottom >= rightFillTop) {
    fillRectDither(x + width - maxRadius - 1, rightFillTop, maxRadius + 1, rightFillBottom - rightFillTop + 1, color);
  }

  auto fillArcTemplated = [this](int maxRadius, int cx, int cy, int xDir, int yDir, Color color) {
    switch (color) {
      case Color::Clear:
        break;
      case Color::Black:
        fillArc<Color::Black>(maxRadius, cx, cy, xDir, yDir);
        break;
      case Color::White:
        fillArc<Color::White>(maxRadius, cx, cy, xDir, yDir);
        break;
      case Color::LightGray:
        fillArc<Color::LightGray>(maxRadius, cx, cy, xDir, yDir);
        break;
      case Color::DarkGray:
        fillArc<Color::DarkGray>(maxRadius, cx, cy, xDir, yDir);
        break;
    }
  };

  if (roundTopLeft) {
    fillArcTemplated(maxRadius, x + maxRadius, y + maxRadius, -1, -1, color);
  }

  if (roundTopRight) {
    fillArcTemplated(maxRadius, x + width - maxRadius - 1, y + maxRadius, 1, -1, color);
  }

  if (roundBottomRight) {
    fillArcTemplated(maxRadius, x + width - maxRadius - 1, y + height - maxRadius - 1, 1, 1, color);
  }

  if (roundBottomLeft) {
    fillArcTemplated(maxRadius, x + maxRadius, y + height - maxRadius - 1, -1, 1, color);
  }
}

void GfxRenderer::drawImage(const uint8_t bitmap[], const int x, const int y, const int width, const int height) const {
  if (uiScaleActive_) {
    const PhysicalScope off(*this);
    drawImageScaled(bitmap, sp(x), sp(y), width, height, sp(x + width) - sp(x), sp(y + height) - sp(y));
    return;
  }
  int rotatedX = 0;
  int rotatedY = 0;
  rotateCoordinates(orientation, x, y, &rotatedX, &rotatedY, panelWidth, panelHeight);
  // Rotate origin corner
  // The bitmap is unrotated, so use its physical blit dimensions.
  switch (orientation) {
    case Portrait:
      rotatedY -= height - 1;
      break;
    case PortraitInverted:
      rotatedX -= width - 1;
      break;
    case LandscapeClockwise:
      rotatedY -= height - 1;
      rotatedX -= width - 1;
      break;
    case LandscapeCounterClockwise:
      break;
  }
  // TODO: Rotate bits
  display.drawImage(bitmap, rotatedX, rotatedY, width, height);
}

#if CROSSPOINT_HIRES_UI_ICONS
const GfxRenderer::HiResIcon* GfxRenderer::hiResIcon(const uint8_t* bits, const int size) const {
  // Icon arrays are static in their headers, so each caller has its own copy:
  // match by content, not by address.
  const size_t bytes = static_cast<size_t>((size + 7) / 8) * size;
  for (size_t i = 0; i < hiResIconCount_; ++i) {
    const HiResIcon& icon = hiResIcons_[i];
    if (icon.sourceSize == size && (icon.source == bits || memcmp(icon.source, bits, bytes) == 0)) return &icon;
  }
  return nullptr;
}
#endif

void GfxRenderer::drawIcon(const uint8_t bitmap[], const int x, const int y, const int size) const {
  if (uiScaleActive_) {
    const PhysicalScope off(*this);
#if CROSSPOINT_HIRES_UI_ICONS
    if (const HiResIcon* icon = hiResIcon(bitmap, size)) {
      drawIconScaled(icon->hiRes, sp(x), sp(y), icon->hiResSize, sp(x + size) - sp(x));
      return;
    }
#endif
    drawIconScaled(bitmap, sp(x), sp(y), size, sp(x + size) - sp(x));
    return;
  }
  // Plot the icon pixel-by-pixel through drawPixel (which applies the orientation
  // transform) instead of the byte-aligned framebuffer blit. The blit snaps the
  // icon's position to 8px (one byte) along the rotated axis, which prevents it
  // from aligning with adjacent text; per-pixel plotting is pixel-precise.
  // Icons are square and 1bpp (MSB-first, bit==0 = ink). The (size-1-row, col)
  // mapping reproduces the Portrait orientation the blit produced; drawIcon is
  // only called by the UI themes, which all render in forced Portrait.
  drawIconScaled(bitmap, x, y, size, size);
}

// Ink of output pixel (dstX, dstY) when a srcW x srcH 1-bit mask is scaled to
// dstW x dstH: bilinear coverage of the four nearest source pixels, inked from
// half coverage, so curves and diagonals step evenly instead of in blocks.
template <typename InkAt>
static bool smoothInk(const InkAt& inkAt, const int srcW, const int srcH, const int dstX, const int dstY,
                      const int dstW, const int dstH) {
  // Source position of the output pixel centre, 8.8 fixed point.
  const int sx = ((2 * dstX + 1) * srcW * 128) / dstW - 128;
  const int sy = ((2 * dstY + 1) * srcH * 128) / dstH - 128;
  const int x0 = sx >> 8, y0 = sy >> 8, fx = sx & 0xFF, fy = sy & 0xFF;
  const auto at = [&](const int x, const int y) {
    return x >= 0 && y >= 0 && x < srcW && y < srcH && inkAt(x, y) ? 1 : 0;
  };
  const int upper = at(x0, y0) * (256 - fx) + at(x0 + 1, y0) * fx;
  const int lower = at(x0, y0 + 1) * (256 - fx) + at(x0 + 1, y0 + 1) * fx;
  return (upper * (256 - fy) + lower * fy) * 2 >= 256 * 256;
}

#if CROSSPOINT_GRAY_UI
// The same bilinear coverage as smoothInk, 0..256 instead of thresholded.
template <typename InkAt>
static int smoothCoverage(const InkAt& inkAt, const int srcW, const int srcH, const int dstX, const int dstY,
                          const int dstW, const int dstH) {
  const int sx = ((2 * dstX + 1) * srcW * 128) / dstW - 128;
  const int sy = ((2 * dstY + 1) * srcH * 128) / dstH - 128;
  const int x0 = sx >> 8, y0 = sy >> 8, fx = sx & 0xFF, fy = sy & 0xFF;
  const auto at = [&](const int x, const int y) {
    return x >= 0 && y >= 0 && x < srcW && y < srcH && inkAt(x, y) ? 1 : 0;
  };
  const int upper = at(x0, y0) * (256 - fx) + at(x0 + 1, y0) * fx;
  const int lower = at(x0, y0 + 1) * (256 - fx) + at(x0 + 1, y0 + 1) * fx;
  return (upper * (256 - fy) + lower * fy) >> 8;
}

void GfxRenderer::plotCoverage(const int x, const int y, const bool black, const int coverage) const {
  if (grayFrameActive_ && !_stripActive && coverage > 0 && coverage < 256) {
    const int target = black ? 15 : 0;
    if (coverage * 2 < 256) {
      grayBlend(x, y, target, coverage);  // too light for the framebuffer: gray only
      return;
    }
    // drawPixel() makes the pixel follow the framebuffer, so take what is
    // under it first and record the blend afterwards.
    int phyX, phyY;
    rotateCoordinates(orientation, x, y, &phyX, &phyY, panelWidth, panelHeight);
    const bool visible = phyX >= 0 && phyX < panelWidth && phyY >= 0 && phyY < panelHeight && x >= clipLeft_ &&
                         y >= clipTop_ && x < clipRight_ && y < clipBottom_;
    if (!visible) return;
    const int under = grayUnder(phyX, phyY);
    drawPixel(x, y, black);
    grayInk_[phyY * panelWidth + phyX] = static_cast<uint8_t>(under + ((target - under) * coverage) / 256);
    return;
  }
  if (coverage * 2 >= 256) drawPixel(x, y, black);
}

void GfxRenderer::drawMask(const uint8_t* bits, const int srcWidth, const int srcHeight, const bool inkIsZero, int x,
                           int y, int width, int height, const bool black) const {
  if (uiScaleActive_) {
    const PhysicalScope off(*this);
    spRect(x, y, width, height);
#if CROSSPOINT_HIRES_UI_ICONS
    if (const HiResIcon* icon = srcWidth == srcHeight && inkIsZero ? hiResIcon(bits, srcWidth) : nullptr) {
      drawMask(icon->hiRes, icon->hiResSize, icon->hiResSize, inkIsZero, x, y, width, height, black);
      return;
    }
#endif
    drawMask(bits, srcWidth, srcHeight, inkIsZero, x, y, width, height, black);
    return;
  }
  if (!bits || srcWidth <= 0 || srcHeight <= 0 || width <= 0 || height <= 0) return;
  const int rowBytes = (srcWidth + 7) / 8;
  const auto inkAt = [&](const int col, const int row) {
    return (((bits[row * rowBytes + (col >> 3)] >> (7 - (col & 7))) & 1) == 0) == inkIsZero;
  };
  const bool exact = width == srcWidth && height == srcHeight;
  if (exact) {
    // At native size every ink pixel is full coverage, which draws as solid —
    // exactly what fillRect writes. One fillRect per ink run keeps identical
    // pixels (same framebuffer bits, same GRAY_FOLLOWS_FB level records) with
    // far fewer calls.
    for (int row = 0; row < height; ++row) {
      int col = 0;
      while (col < width) {
        if (!inkAt(col, row)) {
          ++col;
          continue;
        }
        int runEnd = col;
        while (runEnd + 1 < width && inkAt(runEnd + 1, row)) ++runEnd;
        fillRect(x + col, y + row, runEnd - col + 1, 1, black);
        col = runEnd + 1;
      }
    }
    return;
  }
  for (int row = 0; row < height; ++row) {
    for (int col = 0; col < width; ++col) {
      const int coverage = smoothCoverage(inkAt, srcWidth, srcHeight, col, row, width, height);
      if (coverage > 0) plotCoverage(x + col, y + row, black, coverage);
    }
  }
}
#endif  // CROSSPOINT_GRAY_UI

// drawIcon at outSize x outSize physical pixels, smoothly scaled from the
// size x size source.
void GfxRenderer::drawIconScaled(const uint8_t bitmap[], const int x, const int y, const int size,
                                 const int outSize) const {
  const int rowBytes = (size + 7) / 8;
  const auto inkAt = [&](const int col, const int row) {
    return ((bitmap[row * rowBytes + (col >> 3)] >> (7 - (col & 7))) & 1) == 0;
  };
  for (int row = 0; row < outSize; row++) {
    for (int col = 0; col < outSize; col++) {
#if CROSSPOINT_GRAY_UI
      const int coverage =
          size == outSize ? (inkAt(col, row) ? 256 : 0) : smoothCoverage(inkAt, size, size, col, row, outSize, outSize);
      if (coverage > 0) plotCoverage(x + (outSize - 1 - row), y + col, true, coverage);
#else
      const bool ink = size == outSize ? inkAt(col, row) : smoothInk(inkAt, size, size, col, row, outSize, outSize);
      if (ink) {
        drawPixel(x + (outSize - 1 - row), y + col, true);
      }
#endif
    }
  }
}

// drawImage of a width x height panel-native bitmap at outWidth x outHeight,
// smoothly scaled through a temporary enlarged copy.
void GfxRenderer::drawImageScaled(const uint8_t bitmap[], const int x, const int y, const int width, const int height,
                                  const int outWidth, const int outHeight) const {
  if (outWidth == width && outHeight == height) {
    drawImage(bitmap, x, y, width, height);
    return;
  }
  const int srcRowBytes = (width + 7) / 8;
  const int outW = (outWidth + 7) & ~7;
  const int outRowBytes = outW / 8;
  std::vector<uint8_t> scaled(static_cast<size_t>(outRowBytes) * outHeight, 0xFF);
  const auto inkAt = [&](const int col, const int row) {
    return !(bitmap[row * srcRowBytes + (col >> 3)] & (0x80 >> (col & 7)));
  };
  for (int row = 0; row < outHeight; ++row) {
    for (int col = 0; col < outWidth; ++col) {
      if (smoothInk(inkAt, width, height, col, row, outWidth, outHeight)) {
        scaled[row * outRowBytes + (col >> 3)] &= static_cast<uint8_t>(~(0x80 >> (col & 7)));
      }
    }
  }
  drawImage(scaled.data(), x, y, outW, outHeight);
}

bool GfxRenderer::drawBitmap(const Bitmap& bitmap, int x, int y, int maxWidth, int maxHeight, const float cropX,
                             const float cropY, const bool whiteAsTransparent) const {
  if (uiScaleActive_) {
    const PhysicalScope off(*this);
    spRect(x, y, maxWidth, maxHeight);
    // A box sized from bitmapWidth()/bitmapHeight() rounds back to within a
    // pixel of the bitmap; draw that 1:1 instead of resampling it.
    if (std::abs(maxWidth - bitmap.getWidth()) <= 1) maxWidth = bitmap.getWidth();
    if (std::abs(maxHeight - bitmap.getHeight()) <= 1) maxHeight = bitmap.getHeight();
    return drawBitmap(bitmap, x, y, maxWidth, maxHeight, cropX, cropY, whiteAsTransparent);
  }
  if (fontCacheManager_ && fontCacheManager_->isScanning()) return false;
  // For 1-bit bitmaps, use optimized 1-bit rendering path (no crop support for 1-bit)
  if (bitmap.is1Bit() && cropX == 0.0f && cropY == 0.0f) {
    return drawBitmap1Bit(bitmap, x, y, maxWidth, maxHeight);
  }

  float scale = 1.0f;
  bool isScaled = false;
  int cropPixX = std::floor(bitmap.getWidth() * cropX / 2.0f);
  int cropPixY = std::floor(bitmap.getHeight() * cropY / 2.0f);
  LOG_DBG("GFX", "Cropping %dx%d by %dx%d pix, is %s", bitmap.getWidth(), bitmap.getHeight(), cropPixX, cropPixY,
          bitmap.isTopDown() ? "top-down" : "bottom-up");

  const float croppedWidth = (1.0f - cropX) * static_cast<float>(bitmap.getWidth());
  const float croppedHeight = (1.0f - cropY) * static_cast<float>(bitmap.getHeight());
  bool hasTargetBounds = false;
  float fitScale = 1.0f;

  if (maxWidth > 0 && croppedWidth > 0.0f) {
    fitScale = static_cast<float>(maxWidth) / croppedWidth;
    hasTargetBounds = true;
  }

  if (maxHeight > 0 && croppedHeight > 0.0f) {
    const float heightScale = static_cast<float>(maxHeight) / croppedHeight;
    fitScale = hasTargetBounds ? std::min(fitScale, heightScale) : heightScale;
    hasTargetBounds = true;
  }

  if (hasTargetBounds && fitScale < 1.0f) {
    scale = fitScale;
    isScaled = true;
  }
  LOG_DBG("GFX", "Scaling by %f - %s", scale, isScaled ? "scaled" : "not scaled");

  // Calculate output row size (2 bits per pixel, packed into bytes)
  // IMPORTANT: Use int, not uint8_t, to avoid overflow for images > 1020 pixels wide
  const int outputRowSize = (bitmap.getWidth() + 3) / 4;
  const auto rowBytesSize = static_cast<size_t>(bitmap.getRowBytes());
  auto rowScratch = makeUniqueNoThrow<uint8_t[]>(static_cast<size_t>(outputRowSize) + rowBytesSize);
  if (!rowScratch) {
    LOG_ERR("GFX", "!! Failed to allocate BMP row buffers");

    return false;
  }

  auto* outputRow = rowScratch.get();
  auto* rowBytes = rowScratch.get() + outputRowSize;

  for (int bmpY = 0; bmpY < (bitmap.getHeight() - cropPixY); bmpY++) {
    // The BMP's (0, 0) is the bottom-left corner (if the height is positive, top-left if negative).
    // Screen's (0, 0) is the top-left corner.
    int screenY = -cropPixY + (bitmap.isTopDown() ? bmpY : bitmap.getHeight() - 1 - bmpY);
    if (isScaled) {
      screenY = std::floor(screenY * scale);
    }
    screenY += y;  // the offset should not be scaled
    if (screenY >= getScreenHeight()) {
      // Top-down: every later row is lower still. Bottom-up: later rows move up
      // onto the screen, so consume this one and keep going.
      if (bitmap.isTopDown()) break;
      if (bitmap.readNextRow(outputRow, rowBytes) != BmpReaderError::Ok) return false;
      continue;
    }

    if (bitmap.readNextRow(outputRow, rowBytes) != BmpReaderError::Ok) {
      LOG_ERR("GFX", "Failed to read row %d from bitmap", bmpY);

      return false;
    }

    if (screenY < 0) {
      continue;
    }

    if (bmpY < cropPixY) {
      // Skip the row if it's outside the crop area
      continue;
    }

    for (int bmpX = cropPixX; bmpX < bitmap.getWidth() - cropPixX; bmpX++) {
      int screenX = bmpX - cropPixX;
      if (isScaled) {
        screenX = std::floor(screenX * scale);
      }
      screenX += x;  // the offset should not be scaled
      if (screenX >= getScreenWidth()) {
        break;
      }
      if (screenX < 0) {
        continue;
      }

      const uint8_t val = outputRow[bmpX / 4] >> (6 - ((bmpX * 2) % 8)) & 0x3;
      if (whiteAsTransparent && val == 3) continue;

      if (renderMode == BW && val < 3) {
        drawPixel(screenX, screenY);
      } else if (renderMode == GRAYSCALE_LSB || renderMode == GRAYSCALE_MSB) {
        const auto pixel = grayPlanePixel(val, renderMode == GRAYSCALE_MSB, absoluteGrayPlanes);
        if (pixel.write) drawPixel(screenX, screenY, pixel.black);
      }
    }
  }

#if CROSSPOINT_GRAY_UI_FULL_TONE
  if (grayFrameActive_ && renderMode == BW && bitmap.is1Bit() && !whiteAsTransparent) {
    recordBitmapGray(bitmap, x, y, scale, isScaled, cropPixX, cropPixY);
  }
#endif
  const int sourceWidth = bitmap.getWidth() - cropPixX * 2;
  const int sourceHeight = bitmap.getHeight() - cropPixY * 2;
  const int renderedWidth = isScaled ? static_cast<int>(std::floor((sourceWidth - 1) * scale)) + 1 : sourceWidth;
  const int renderedHeight = isScaled ? static_cast<int>(std::floor((sourceHeight - 1) * scale)) + 1 : sourceHeight;
  preserveImagePolarity(x, y, renderedWidth, renderedHeight);
  return true;
}

bool GfxRenderer::drawBitmap1Bit(const Bitmap& bitmap, int x, int y, int maxWidth, int maxHeight) const {
  if (uiScaleActive_) {
    const PhysicalScope off(*this);
    spRect(x, y, maxWidth, maxHeight);
    return drawBitmap1Bit(bitmap, x, y, maxWidth, maxHeight);
  }
  float scale = 1.0f;
  bool isScaled = false;
  if (maxWidth > 0 && bitmap.getWidth() > maxWidth) {
    scale = static_cast<float>(maxWidth) / static_cast<float>(bitmap.getWidth());
    isScaled = true;
  }
  if (maxHeight > 0 && bitmap.getHeight() > maxHeight) {
    scale = std::min(scale, static_cast<float>(maxHeight) / static_cast<float>(bitmap.getHeight()));
    isScaled = true;
  }

  // For 1-bit BMP, output is still 2-bit packed (for consistency with readNextRow)
  const int outputRowSize = (bitmap.getWidth() + 3) / 4;
  const auto rowBytesSize = static_cast<size_t>(bitmap.getRowBytes());
  auto rowScratch = makeUniqueNoThrow<uint8_t[]>(static_cast<size_t>(outputRowSize) + rowBytesSize);
  if (!rowScratch) {
    LOG_ERR("GFX", "!! Failed to allocate 1-bit BMP row buffers");

    return false;
  }

  auto* outputRow = rowScratch.get();
  auto* rowBytes = rowScratch.get() + outputRowSize;

  for (int bmpY = 0; bmpY < bitmap.getHeight(); bmpY++) {
    // Read rows sequentially using readNextRow
    if (bitmap.readNextRow(outputRow, rowBytes) != BmpReaderError::Ok) {
      LOG_ERR("GFX", "Failed to read row %d from 1-bit bitmap", bmpY);

      return false;
    }

    // Calculate screen Y based on whether BMP is top-down or bottom-up
    const int bmpYOffset = bitmap.isTopDown() ? bmpY : bitmap.getHeight() - 1 - bmpY;
    int screenY = y + (isScaled ? static_cast<int>(std::floor(bmpYOffset * scale)) : bmpYOffset);
    if (screenY >= getScreenHeight()) {
      continue;  // Continue reading to keep row counter in sync
    }
    if (screenY < 0) {
      continue;
    }

    for (int bmpX = 0; bmpX < bitmap.getWidth(); bmpX++) {
      int screenX = x + (isScaled ? static_cast<int>(std::floor(bmpX * scale)) : bmpX);
      if (screenX >= getScreenWidth()) {
        break;
      }
      if (screenX < 0) {
        continue;
      }

      // Get 2-bit value (result of readNextRow quantization)
      const uint8_t val = outputRow[bmpX / 4] >> (6 - ((bmpX * 2) % 8)) & 0x3;

      // For 1-bit source: 0 or 1 -> map to black (0,1,2) or white (3)
      // val < 3 means black pixel (draw it)
      if (val < 3) {
        drawPixel(screenX, screenY, true);
      }
      // White pixels (val == 3) are not drawn (leave background)
    }
  }

#if CROSSPOINT_GRAY_UI_FULL_TONE
  if (grayFrameActive_ && renderMode == BW) recordBitmapGray(bitmap, x, y, scale, isScaled, 0, 0);
#endif
  const int renderedWidth =
      isScaled ? static_cast<int>(std::floor((bitmap.getWidth() - 1) * scale)) + 1 : bitmap.getWidth();
  const int renderedHeight =
      isScaled ? static_cast<int>(std::floor((bitmap.getHeight() - 1) * scale)) + 1 : bitmap.getHeight();
  preserveImagePolarity(x, y, renderedWidth, renderedHeight);
  return true;
}

void GfxRenderer::preserveImagePolarity(const int x, const int y, const int width, const int height) const {
  if (renderMode != BW || !display.isInverted() || _stripActive || !frameBuffer || width <= 0 || height <= 0) {
    return;
  }

  const int lx0 = std::max(x, clipLeft_);
  const int ly0 = std::max(y, clipTop_);
  const int lx1 = std::min(x + width, clipRight_);
  const int ly1 = std::min(y + height, clipBottom_);
  if (lx0 >= lx1 || ly0 >= ly1) return;

  int ax, ay, bx, by;
  rotateCoordinates(orientation, lx0, ly0, &ax, &ay, panelWidth, panelHeight);
  rotateCoordinates(orientation, lx1 - 1, ly1 - 1, &bx, &by, panelWidth, panelHeight);

  int left = std::max(0, std::min(ax, bx));
  int right = std::min(static_cast<int>(panelWidth) - 1, std::max(ax, bx));
  int top = std::max(0, std::min(ay, by));
  int bottom = std::min(static_cast<int>(panelHeight) - 1, std::max(ay, by));
  if (left > right || top > bottom) return;

  for (int row = top; row <= bottom; row++) {
    uint8_t* rowData = frameBuffer + static_cast<uint32_t>(row) * panelWidthBytes;
    int col = left;
    while (col <= right && (col & 7) != 0) {
      rowData[col >> 3] ^= static_cast<uint8_t>(0x80U >> (col & 7));
      col++;
    }
    while (col + 7 <= right) {
      rowData[col >> 3] ^= 0xFF;
      col += 8;
    }
    while (col <= right) {
      rowData[col >> 3] ^= static_cast<uint8_t>(0x80U >> (col & 7));
      col++;
    }
  }
}

void GfxRenderer::fillPolygon(const int* xPoints, const int* yPoints, int numPoints, bool state) const {
  if (uiScaleActive_) {
    const PhysicalScope off(*this);
    std::vector<int> px(xPoints, xPoints + numPoints), py(yPoints, yPoints + numPoints);
    for (int i = 0; i < numPoints; ++i) {
      px[i] = sp(px[i]);
      py[i] = sp(py[i]);
    }
    fillPolygon(px.data(), py.data(), numPoints, state);
    return;
  }
  if (numPoints < 3) return;

  // Find bounding box
  int minY = yPoints[0], maxY = yPoints[0];
  for (int i = 1; i < numPoints; i++) {
    if (yPoints[i] < minY) minY = yPoints[i];
    if (yPoints[i] > maxY) maxY = yPoints[i];
  }

  // Clip to screen
  if (minY < 0) minY = 0;
  if (maxY >= getScreenHeight()) maxY = getScreenHeight() - 1;

  // Allocate node buffer for scanline algorithm
  auto nodeX = makeUniqueNoThrow<int[]>(numPoints);
  if (!nodeX) {
    LOG_ERR("GFX", "!! Failed to allocate polygon node buffer");
    return;
  }

  // Scanline fill algorithm
  for (int scanY = minY; scanY <= maxY; scanY++) {
    int nodes = 0;

    // Find all intersection points with edges
    int j = numPoints - 1;
    for (int i = 0; i < numPoints; i++) {
      if ((yPoints[i] < scanY && yPoints[j] >= scanY) || (yPoints[j] < scanY && yPoints[i] >= scanY)) {
        // Calculate X intersection using fixed-point to avoid float
        int dy = yPoints[j] - yPoints[i];
        if (dy != 0) {
          nodeX[nodes++] = xPoints[i] + (scanY - yPoints[i]) * (xPoints[j] - xPoints[i]) / dy;
        }
      }
      j = i;
    }

    // Sort nodes by X
    std::sort(nodeX.get(), nodeX.get() + nodes);

    // Fill between pairs of nodes
    for (int i = 0; i < nodes - 1; i += 2) {
      int startX = nodeX[i];
      int endX = nodeX[i + 1];

      // Clip to screen
      if (startX < 0) startX = 0;
      if (endX >= getScreenWidth()) endX = getScreenWidth() - 1;

      // Draw horizontal line
      for (int x = startX; x <= endX; x++) {
        drawPixel(x, scanY, state);
      }
    }
  }
}

// For performance measurement (using static to allow "const" methods)
static unsigned long start_ms = 0;

void GfxRenderer::clearScreen(const uint8_t color) const {
  start_ms = millis();
  if (_stripActive) {
    // Clear only the active band's scratch, not the shared framebuffer.
    memset(_stripBuf, color, static_cast<size_t>(panelWidthBytes) * _stripRows);
#ifdef BOARD_HAS_PSRAM
    if (_grayPairMsb) memset(_grayPairMsb, color, static_cast<size_t>(panelWidthBytes) * _stripRows);
#endif
    return;
  }
#if CROSSPOINT_GRAY_UI
  if (grayFrameActive_) memset(grayInk_, GRAY_FOLLOWS_FB, static_cast<size_t>(panelWidth) * panelHeight);
#endif
  display.clearScreen(color);
}

void GfxRenderer::beginStripTarget(uint8_t* scratch, int stripY0, int stripRows) const {
  // Band is caller-guaranteed in-bounds (the reader's grayscale loop computes
  // it); assert catches future misuse in debug before it mis-renders or wraps
  // the downstream uint16_t cast in writeGrayscalePlaneStrip.
  assert(scratch != nullptr && stripRows > 0 && stripY0 >= 0 && stripY0 <= static_cast<int>(panelHeight) - stripRows);
  _stripBuf = scratch;
  _stripY0 = stripY0;
  _stripRows = stripRows;
  _stripActive = true;
}

#ifdef BOARD_HAS_PSRAM
void GfxRenderer::beginGrayPairTarget(uint8_t* lsb, uint8_t* msb, int rows) const {
  assert(msb != nullptr && msb != lsb && renderMode == GRAYSCALE_LSB);
  beginStripTarget(lsb, 0, rows);
  _grayPairMsb = msb;
}
#endif

void GfxRenderer::endStripTarget() const {
#ifdef BOARD_HAS_PSRAM
  _grayPairMsb = nullptr;
#endif
  _stripActive = false;
  _stripBuf = nullptr;
  _stripY0 = 0;
  _stripRows = 0;
}

bool GfxRenderer::glyphIntersectsStrip(int x0, int y0, int x1, int y1) const {
  if (!_stripActive) {
    return true;
  }
  // Rotate the two opposite bbox corners to physical coords. For 90-degree
  // orientations the physical bbox stays axis-aligned, so min/max of the two
  // rotated corners' Y bounds the glyph's physical y-extent.
  int ax, ay, bx, by;
  rotateCoordinates(orientation, x0, y0, &ax, &ay, panelWidth, panelHeight);
  rotateCoordinates(orientation, x1, y1, &bx, &by, panelWidth, panelHeight);
  const int minY = ay < by ? ay : by;
  const int maxY = ay > by ? ay : by;
  return !(maxY < _stripY0 || minY >= _stripY0 + _stripRows);
}

void GfxRenderer::invertScreen() const {
  for (uint32_t i = 0; i < frameBufferSize; i++) {
    frameBuffer[i] = ~frameBuffer[i];
  }
}

HalDisplay::RefreshMode GfxRenderer::applyPromotedRefresh(const HalDisplay::RefreshMode refreshMode) const {
  if (!promotedRefreshPending_) return refreshMode;
  promotedRefreshPending_ = false;
  return promotedRefresh_;
}

void GfxRenderer::displayBuffer(HalDisplay::RefreshMode refreshMode) const {
  auto elapsed = millis() - start_ms;
  LOG_DBG("GFX", "Time = %lu ms from clearScreen to displayBuffer", elapsed);
  refreshMode = applyPromotedRefresh(refreshMode);
#if CROSSPOINT_GRAY_UI
  if (grayFrameActive_ && displayGrayFrame(refreshMode)) return;
#endif
  display.displayBuffer(refreshMode, fadingFix);
}

void GfxRenderer::displayBufferAsync(HalDisplay::RefreshMode refreshMode) const {
  refreshMode = applyPromotedRefresh(refreshMode);
#if CROSSPOINT_GRAY_UI
  if (grayFrameActive_ && displayGrayFrame(refreshMode, /*asyncOk=*/true)) return;
#endif
  // The async path has no turn-off-screen hook, which the sunlight fading fix
  // relies on; keep those users on the blocking path.
  if (fadingFix) {
    display.displayBuffer(refreshMode, fadingFix);
    return;
  }
  display.displayBufferAsync(refreshMode);
}

void GfxRenderer::waitRefreshComplete() const { display.waitRefreshComplete(); }

bool GfxRenderer::supportsAsyncRefresh() const { return !fadingFix && display.supportsAsyncRefresh(); }

HalDisplay::GrayscaleCapabilities GfxRenderer::grayscaleCapabilities(HalDisplay::GrayscaleMode mode) const {
  auto caps = display.grayscaleCapabilities(mode);
  if (fadingFix) caps.asyncBase = false;
  return caps;
}

size_t GfxRenderer::readFramebufferRegion(int x, int y, int w, int h, uint8_t* dst, size_t dstCapacity) const {
  if (uiScaleActive_) {
    const PhysicalScope off(*this);
    spRect(x, y, w, h);
    return readFramebufferRegion(x, y, w, h, dst, dstCapacity);
  }
  if (dst == nullptr || w <= 0 || h <= 0) return 0;

  const AlignedMemRect mem = screenRectToAlignedMemRect(orientation, x, y, w, h, panelWidth, panelHeight);
  if (!mem.valid) return 0;

  const size_t rowBytes = mem.w / 8;  // exact: mem.w is a multiple of 8
  const size_t needed = rowBytes * mem.h;
  if (needed > dstCapacity) return 0;

  for (uint16_t row = 0; row < mem.h; ++row) {
    const uint8_t* srcRow = frameBuffer + (static_cast<uint32_t>(mem.y + row) * panelWidthBytes) + (mem.x / 8);
    uint8_t* dstRow = dst + (static_cast<size_t>(row) * rowBytes);
    memcpy(dstRow, srcRow, rowBytes);
  }
  return needed;
}

void GfxRenderer::writeFramebufferRegion(int x, int y, int w, int h, const uint8_t* src) {
  if (uiScaleActive_) {
    const PhysicalScope off(*this);
    spRect(x, y, w, h);
    writeFramebufferRegion(x, y, w, h, src);
    return;
  }
  if (src == nullptr || w <= 0 || h <= 0) return;

  const AlignedMemRect mem = screenRectToAlignedMemRect(orientation, x, y, w, h, panelWidth, panelHeight);
  if (!mem.valid) return;

  const size_t rowBytes = mem.w / 8;  // exact: mem.w is a multiple of 8
#if CROSSPOINT_GRAY_UI
  if (grayFrameActive_) grayFill(mem.x, mem.y, mem.x + mem.w - 1, mem.y + mem.h - 1, GRAY_FOLLOWS_FB, false);
#endif

  for (uint16_t row = 0; row < mem.h; ++row) {
    const uint8_t* srcRow = src + (static_cast<size_t>(row) * rowBytes);
    uint8_t* dstRow = frameBuffer + (static_cast<uint32_t>(mem.y + row) * panelWidthBytes) + (mem.x / 8);
    memcpy(dstRow, srcRow, rowBytes);
  }
}

std::string GfxRenderer::truncatedText(const int fontId, const char* text, const int maxWidth,
                                       const EpdFontFamily::Style style) const {
  if (!text || maxWidth <= 0) return "";

  std::string item = text;
  // U+2026 HORIZONTAL ELLIPSIS (UTF-8: 0xE2 0x80 0xA6)
  const char* ellipsis = "\xe2\x80\xa6";
  int textWidth = getTextWidth(fontId, item.c_str(), style);
  if (textWidth <= maxWidth) {
    // Text fits, return as is
    return item;
  }

  size_t charCount = 0;
  for (const unsigned char c : item) {
    if ((c & 0xC0) != 0x80) ++charCount;
  }

  std::string candidate;
  candidate.reserve(item.size() + 3);
  const auto setCandidate = [&](const size_t characterCount) {
    size_t end = 0;
    for (size_t count = 0; end < item.size() && count < characterCount; ++count) {
      ++end;
      while (end < item.size() && (static_cast<unsigned char>(item[end]) & 0xC0) == 0x80) ++end;
    }
    candidate.assign(item.data(), end);
    candidate += ellipsis;
  };

  // Binary search avoids repeatedly measuring nearly the entire long title.
  size_t low = 0;
  size_t high = charCount;
  while (low < high) {
    const size_t mid = low + (high - low + 1) / 2;
    setCandidate(mid);
    if (getTextWidth(fontId, candidate.c_str(), style) < maxWidth) {
      low = mid;
    } else {
      high = mid - 1;
    }
  }

  setCandidate(low);
  return candidate;
}

std::vector<std::string> GfxRenderer::wrappedText(const int fontId, const char* text, const int maxWidth,
                                                  const int maxLines, const EpdFontFamily::Style style) const {
  std::vector<std::string> lines;

  if (!text || maxWidth <= 0 || maxLines <= 0) return lines;

  std::string remaining = text;
  std::string currentLine;

  while (!remaining.empty()) {
    if (static_cast<int>(lines.size()) == maxLines - 1) {
      // Last available line: combine any word already started on this line with
      // the rest of the text, then let truncatedText fit it with an ellipsis.
      std::string lastContent = currentLine.empty() ? remaining : currentLine + " " + remaining;
      lines.push_back(truncatedText(fontId, lastContent.c_str(), maxWidth, style));
      return lines;
    }

    // Find next word
    size_t spacePos = remaining.find(' ');
    std::string word;

    if (spacePos == std::string::npos) {
      word = remaining;
      remaining.clear();
    } else {
      word = remaining.substr(0, spacePos);
      remaining.erase(0, spacePos + 1);
    }

    std::string testLine = currentLine.empty() ? word : currentLine + " " + word;

    if (getTextWidth(fontId, testLine.c_str(), style) <= maxWidth) {
      currentLine = testLine;
    } else if (!currentLine.empty()) {
      lines.push_back(currentLine);
      currentLine.clear();
      // Requeue the word instead of deciding its fate here: the loop top then
      // applies the last-line ellipsis or the overlong split with the correct
      // remaining line budget.
      remaining = remaining.empty() ? word : word + " " + remaining;
    } else {
      // Single word wider than the line — a no-space filename or a CJK run,
      // which has no space boundaries at all. Hard-split at the widest UTF-8
      // prefix that fits (never below one codepoint, so the loop advances) and
      // requeue the rest to keep wrapping.
      size_t fit = 0;
      while (fit < word.size()) {
        size_t next = fit + 1;
        while (next < word.size() && (static_cast<unsigned char>(word[next]) & 0xC0) == 0x80) next++;
        if (fit > 0 && getTextWidth(fontId, word.substr(0, next).c_str(), style) > maxWidth) break;
        fit = next;
      }
      lines.push_back(word.substr(0, fit));
      const std::string rest = word.substr(fit);
      if (!rest.empty()) remaining = remaining.empty() ? rest : rest + " " + remaining;
    }
  }

  if (!currentLine.empty() && static_cast<int>(lines.size()) < maxLines) {
    lines.push_back(currentLine);
  }

  return lines;
}

// Note: Internal driver treats screen in command orientation; this library exposes a logical orientation
int GfxRenderer::getScreenWidth() const {
  if (uiScaleActive_) {
    const PhysicalScope off(*this);
    return lp(getScreenWidth());
  }
  switch (orientation) {
    case Portrait:
    case PortraitInverted:
      // 480px wide in portrait logical coordinates
      return panelHeight;
    case LandscapeClockwise:
    case LandscapeCounterClockwise:
      // 800px wide in landscape logical coordinates
      return panelWidth;
  }
  return panelHeight;
}

int GfxRenderer::getScreenHeight() const {
  if (uiScaleActive_) {
    const PhysicalScope off(*this);
    return lp(getScreenHeight());
  }
  switch (orientation) {
    case Portrait:
    case PortraitInverted:
      // 800px tall in portrait logical coordinates
      return panelWidth;
    case LandscapeClockwise:
    case LandscapeCounterClockwise:
      // 480px tall in landscape logical coordinates
      return panelHeight;
  }
  return panelWidth;
}

void GfxRenderer::tapToLogical(float nx, float ny, int& outX, int& outY) const {
  int phyX = static_cast<int>(nx * panelWidth);
  int phyY = static_cast<int>(ny * panelHeight);
  if (phyX < 0) phyX = 0;
  if (phyX > panelWidth - 1) phyX = panelWidth - 1;
  if (phyY < 0) phyY = 0;
  if (phyY > panelHeight - 1) phyY = panelHeight - 1;

  switch (orientation) {
    case Portrait:
      outX = panelHeight - 1 - phyY;
      outY = phyX;
      break;
    case PortraitInverted:
      outX = phyY;
      outY = panelWidth - 1 - phyX;
      break;
    case LandscapeClockwise:
      outX = panelWidth - 1 - phyX;
      outY = panelHeight - 1 - phyY;
      break;
    case LandscapeCounterClockwise:
    default:
      outX = phyX;
      outY = phyY;
      break;
  }
  // Input runs beside rendering; PhysicalScope must not change its logical coordinate space.
  outX = lp(outX);
  outY = lp(outY);
}

// Translate a logical rect through rotateCoordinates and take the bounding
// box of its four corners on the physical panel. Output coords are inclusive
// and clamped. Returns false if the rect ends up fully off-panel.
static bool logicalRectToPhysicalBounds(GfxRenderer::Orientation orientation, int lx, int ly, int lw, int lh,
                                        uint16_t panelWidth, uint16_t panelHeight, int* outX0, int* outY0, int* outX1,
                                        int* outY1) {
  if (lw <= 0 || lh <= 0) return false;
  int minX = INT32_MAX;
  int minY = INT32_MAX;
  int maxX = INT32_MIN;
  int maxY = INT32_MIN;
  const int corners[4][2] = {{lx, ly}, {lx + lw - 1, ly}, {lx, ly + lh - 1}, {lx + lw - 1, ly + lh - 1}};
  for (auto& c : corners) {
    int phyX;
    int phyY;
    rotateCoordinates(orientation, c[0], c[1], &phyX, &phyY, panelWidth, panelHeight);
    if (phyX < minX) minX = phyX;
    if (phyY < minY) minY = phyY;
    if (phyX > maxX) maxX = phyX;
    if (phyY > maxY) maxY = phyY;
  }
  if (minX < 0) minX = 0;
  if (minY < 0) minY = 0;
  if (maxX >= panelWidth) maxX = panelWidth - 1;
  if (maxY >= panelHeight) maxY = panelHeight - 1;
  if (minX > maxX || minY > maxY) return false;
  *outX0 = minX;
  *outY0 = minY;
  *outX1 = maxX;
  *outY1 = maxY;
  return true;
}

size_t GfxRenderer::getRegionByteSize(int lx, int ly, int lw, int lh) const {
  if (uiScaleActive_) {
    const PhysicalScope off(*this);
    spRect(lx, ly, lw, lh);
    return getRegionByteSize(lx, ly, lw, lh);
  }
  int x0, y0, x1, y1;
  if (!logicalRectToPhysicalBounds(orientation, lx, ly, lw, lh, panelWidth, panelHeight, &x0, &y0, &x1, &y1)) {
    return 0;
  }
  // x bounds are in pixels; widen to byte boundaries on either side so per-row
  // memcpy stays byte-aligned even when the logical rect doesn't.
  const int byteX0 = x0 / 8;
  const int byteX1 = x1 / 8;
  const int bytesPerRow = byteX1 - byteX0 + 1;
  const int rowCount = y1 - y0 + 1;
  const size_t fbBytes = static_cast<size_t>(bytesPerRow) * static_cast<size_t>(rowCount);
#if CROSSPOINT_GRAY_UI
  // A snapshot taken during a gray frame also keeps each pixel's level: a
  // flag byte, then one byte per pixel of the same byte-aligned rectangle.
  if (display.supportsGray16Image()) return fbBytes + 1 + fbBytes * 8;
#endif
  return fbBytes;
}

bool GfxRenderer::copyRegionToBuffer(int lx, int ly, int lw, int lh, uint8_t* buf, size_t bufSize) const {
  if (uiScaleActive_) {
    const PhysicalScope off(*this);
    spRect(lx, ly, lw, lh);
    return copyRegionToBuffer(lx, ly, lw, lh, buf, bufSize);
  }
  int x0, y0, x1, y1;
  if (!logicalRectToPhysicalBounds(orientation, lx, ly, lw, lh, panelWidth, panelHeight, &x0, &y0, &x1, &y1)) {
    return false;
  }
  const int byteX0 = x0 / 8;
  const int byteX1 = x1 / 8;
  const int bytesPerRow = byteX1 - byteX0 + 1;
  const int rowCount = y1 - y0 + 1;
  const size_t needed = static_cast<size_t>(bytesPerRow) * static_cast<size_t>(rowCount);
  if (bufSize < needed || !frameBuffer || !buf) return false;
  for (int row = 0; row < rowCount; row++) {
    const uint8_t* src = frameBuffer + (y0 + row) * panelWidthBytes + byteX0;
    memcpy(buf + row * bytesPerRow, src, bytesPerRow);
  }
#if CROSSPOINT_GRAY_UI
  if (bufSize >= needed + 1 + needed * 8) {
    uint8_t* levels = buf + needed;
    *levels++ = grayFrameActive_ ? 1 : 0;
    if (grayFrameActive_) {
      for (int row = 0; row < rowCount; row++) {
        memcpy(levels + static_cast<size_t>(row) * bytesPerRow * 8, grayInk_ + (y0 + row) * panelWidth + byteX0 * 8,
               static_cast<size_t>(bytesPerRow) * 8);
      }
    }
  }
#endif
  return true;
}

bool GfxRenderer::copyBufferToRegion(int lx, int ly, int lw, int lh, const uint8_t* buf, size_t bufSize) const {
  if (uiScaleActive_) {
    const PhysicalScope off(*this);
    spRect(lx, ly, lw, lh);
    return copyBufferToRegion(lx, ly, lw, lh, buf, bufSize);
  }
  int x0, y0, x1, y1;
  if (!logicalRectToPhysicalBounds(orientation, lx, ly, lw, lh, panelWidth, panelHeight, &x0, &y0, &x1, &y1)) {
    return false;
  }
  const int byteX0 = x0 / 8;
  const int byteX1 = x1 / 8;
  const int bytesPerRow = byteX1 - byteX0 + 1;
  const int rowCount = y1 - y0 + 1;
  const size_t needed = static_cast<size_t>(bytesPerRow) * static_cast<size_t>(rowCount);
  if (bufSize < needed || !frameBuffer || !buf) return false;
#if CROSSPOINT_GRAY_UI
  if (grayFrameActive_) {
    // A snapshot without levels cannot serve a gray frame: the caller redraws.
    if (bufSize < needed + 1 + needed * 8 || buf[needed] != 1) return false;
    const uint8_t* levels = buf + needed + 1;
    for (int row = 0; row < rowCount; row++) {
      memcpy(grayInk_ + (y0 + row) * panelWidth + byteX0 * 8, levels + static_cast<size_t>(row) * bytesPerRow * 8,
             static_cast<size_t>(bytesPerRow) * 8);
    }
  }
#endif
  for (int row = 0; row < rowCount; row++) {
    uint8_t* dst = frameBuffer + (y0 + row) * panelWidthBytes + byteX0;
    memcpy(dst, buf + row * bytesPerRow, bytesPerRow);
  }
  return true;
}

int GfxRenderer::getSpaceWidth(const int fontId, const EpdFontFamily::Style style) const {
  if (uiScaleActive_) {
    const PhysicalScope off(*this);
    return lp(getSpaceWidth(fontId, style));
  }
  // Advance table fast-path for SD card fonts during layout
  auto sdIt = sdCardFonts_.find(fontId);
  if (sdIt != sdCardFonts_.end() && sdIt->second->hasAdvanceTable()) {
    return fp4::toPixel(getSdCardSpaceAdvance(*sdIt->second, style));
  }

  const auto fontIt = fontMap.find(fontId);
  if (fontIt == fontMap.end()) {
    LOG_ERR("GFX", "Font %d not found", fontId);
    return 0;
  }

  const auto spaceGlyph = fontIt->second.getGlyph(' ', style);
  return spaceGlyph ? fp4::toPixel(spaceGlyph->advanceX) : 0;  // snap 12.4 fixed-point to nearest pixel
}

int GfxRenderer::getSpaceAdvance(const int fontId, const uint32_t leftCp, const uint32_t rightCp,
                                 const EpdFontFamily::Style style) const {
  if (uiScaleActive_) {
    const PhysicalScope off(*this);
    return lp(getSpaceAdvance(fontId, leftCp, rightCp, style));
  }
  // Advance table fast-path for SD card fonts during layout.
  // Kern data is not loaded during layout (consistent with previous metadataOnly behavior),
  // so we return just the space advance without kerning.
  auto sdIt = sdCardFonts_.find(fontId);
  if (sdIt != sdCardFonts_.end() && sdIt->second->hasAdvanceTable()) {
    return fp4::toPixel(getSdCardSpaceAdvance(*sdIt->second, style));
  }

  const auto fontIt = fontMap.find(fontId);
  if (fontIt == fontMap.end()) return 0;
  const auto& font = fontIt->second;
  const auto spaceGlyph = font.getGlyph(' ', style);
  const int32_t spaceAdvanceFP = spaceGlyph ? static_cast<int32_t>(spaceGlyph->advanceX) : 0;
  // Combine space advance + flanking kern into one fixed-point sum before snapping.
  // Snapping the combined value avoids the +/-1 px error from snapping each component separately.
  const int32_t kernFP = static_cast<int32_t>(font.getKerning(leftCp, ' ', style)) +
                         static_cast<int32_t>(font.getKerning(' ', rightCp, style));
  return fp4::toPixel(spaceAdvanceFP + kernFP);
}

int GfxRenderer::getKerning(const int fontId, const uint32_t leftCp, const uint32_t rightCp,
                            const EpdFontFamily::Style style, const int8_t tracking) const {
  if (uiScaleActive_) {
    const PhysicalScope off(*this);
    return lp(getKerning(fontId, leftCp, rightCp, style, tracking));
  }
  const auto fontIt = fontMap.find(fontId);
  if (fontIt == fontMap.end()) return 0;
  const int kernFP = fontIt->second.getKerning(leftCp, rightCp, style);      // 4.4 fixed-point
  return fp4::toPixel(kernFP) + trackingBetween(leftCp, rightCp, tracking);  // snap 4.4 fixed-point to nearest pixel
}

int GfxRenderer::getTextAdvanceX(const int fontId, const char* text, EpdFontFamily::Style style, const int8_t tracking,
                                 const BidiUtils::BidiBaseDir baseDir, const TextMeasureMode mode) const {
  if (uiScaleActive_) {
    const PhysicalScope off(*this);
    return lp(getTextAdvanceX(fontId, text, style, tracking, baseDir, mode));
  }
  // Match the font drawText would use for non-Latin strings (see resolveTextFontId).
  const int resolvedFontId = resolveTextFontId(fontId, text, style);
  // Measure the exact codepoint stream drawText renders: bidi-reordered and
  // Arabic-shaped (contextual presentation forms, Lam-Alef collapse).
  // Measuring the raw logical text counts the Alef a ligature absorbs and
  // uses base-letter advances instead of presentation-form advances, so RTL
  // lines come out wider than they draw — uneven word gaps and a ragged
  // right margin.
  std::string visual;
  const VisualText visualText = resolveVisualText(text, visual, baseDir, fontMap, resolvedFontId, style);
  return measureVisualText(resolvedFontId, visualText.text, visualText.shaped, style, tracking, mode);
}

int GfxRenderer::getTextAdvanceX(const int fontId, const LaidOutText& text, const EpdFontFamily::Style style,
                                 const int8_t tracking, const BidiUtils::BidiBaseDir baseDir,
                                 const TextMeasureMode mode) const {
  if (uiScaleActive_) {
    const PhysicalScope off(*this);
    return lp(getTextAdvanceX(fontId, text, style, tracking, baseDir, mode));
  }
  const int resolvedFontId = resolveTextFontId(fontId, text.text, style);
  std::string visual;
  const VisualText visualText = resolveLaidOutText(text, visual, baseDir, fontMap, resolvedFontId, style);
  return measureVisualText(resolvedFontId, visualText.text, visualText.shaped, style, tracking, mode);
}

int GfxRenderer::measureVisualText(const int resolvedFontId, const char* text, const bool shapedText,
                                   const EpdFontFamily::Style style, const int8_t tracking,
                                   const TextMeasureMode mode) const {
  // Advance table fast-path for SD card fonts during layout.
  // Snap each advance like drawText. Kerning/ligature data is not resident
  // during layout, so kerned-pair steps can still differ.
  auto sdIt = sdCardFonts_.find(resolvedFontId);
  if (mode == TextMeasureMode::Layout && sdIt != sdCardFonts_.end() && sdIt->second->hasAdvanceTable()) {
    int widthPx = 0;
    int32_t prevAdvanceFP = 0;
    uint32_t prevCp = 0;
    const bool isSupSub = (style & (EpdFontFamily::SUP | EpdFontFamily::SUB)) != 0;
    const uint8_t styleIdx = resolveSdCardStyle(*sdIt->second, style);
    const auto fontIt = fontMap.find(resolvedFontId);
    if (fontIt == fontMap.end()) {
      LOG_ERR("GFX", "Font %d not found", resolvedFontId);
      return 0;
    }
    const auto& font = fontIt->second;
    const int smallFontId = (style & EpdFontFamily::SMALL_CAPS) ? smallCapsFontId(resolvedFontId) : 0;
    const auto smallSdIt = sdCardFonts_.find(smallFontId);
    const bool smallHasTable = smallSdIt != sdCardFonts_.end() && smallSdIt->second->hasAdvanceTable();
    const uint8_t smallStyleIdx = smallHasTable ? resolveSdCardStyle(*smallSdIt->second, style) : 0;
    shaping::PendingGlyph shaped;
    while (uint32_t cp = utf8NextCodepoint(reinterpret_cast<const uint8_t**>(&text))) {
      if (shapedText && shaped.consume(cp)) continue;
      if (shapedText && shaping::isGlyphToken(cp)) {
        const int32_t advFP = shaped.advanceOr(0);
        shaped.reset();
        if (prevCp != 0) {
          widthPx += fp4::toPixel(prevAdvanceFP) + trackingUnlessShaped(prevCp, cp, tracking, true);
        }
        prevAdvanceFP = scaledGlyph::advanceFP(advFP, isSupSub, false, false);
        prevCp = cp;
        continue;
      }
      // RTL vowel marks (niqqud/harakat) and combining marks are zero-advance overlays in drawText.
      if (BidiUtils::isTransparentMark(cp) || utf8IsCombiningMark(cp) ||
          (font.hasGlyphFallback() && !font.hasCodepoint(cp, style))) {
        continue;
      }
      const uint32_t smallCapCp = (style & EpdFontFamily::SMALL_CAPS) ? utf8SmallCapsUpper(cp) : cp;
      const bool isSmallCap = smallCapCp != cp;
      cp = smallCapCp;
      const bool fromSmallFont = isSmallCap && smallFontId != 0 && !isSupSub;
      int32_t advFP = 0;
      if (fromSmallFont) {
        advFP = smallHasTable ? smallSdIt->second->getAdvance(cp, smallStyleIdx) : 0;
        if (advFP == 0) {
          EpdGlyph scratch;
          const EpdGlyph* glyph = fontMap.find(smallFontId)->second.getGlyphMetrics(cp, scratch, style);
          advFP = glyph ? glyph->advanceX : 0;
        }
      } else {
        advFP = sdIt->second->getAdvance(cp, styleIdx);
        if (advFP == 0 || (syntheticGlyph::isSolid(cp) && !font.hasCodepoint(cp, style))) {
          EpdGlyph scratch;
          const EpdGlyph* glyph = font.getGlyphMetrics(cp, scratch, style);
          advFP = glyph ? glyph->advanceX : 0;
        }
      }
      if (prevCp != 0) {
        widthPx += fp4::toPixel(prevAdvanceFP) + trackingBetween(prevCp, cp, tracking);
      }
      prevAdvanceFP = scaledGlyph::advanceFP(advFP, isSupSub, isSmallCap, fromSmallFont);
      prevCp = cp;
    }
    widthPx += fp4::toPixel(prevAdvanceFP);  // final glyph's advance
    return widthPx;
  }

  const auto fontIt = fontMap.find(resolvedFontId);
  if (fontIt == fontMap.end()) {
    LOG_ERR("GFX", "Font %d not found", resolvedFontId);
    return 0;
  }

  uint32_t cp;
  uint32_t prevCp = 0;
  int widthPx = 0;
  int32_t prevAdvanceFP = 0;  // 12.4 fixed-point: prev glyph's advance + next kern for snap
  const auto& font = fontIt->second;
  if (font.hasGlyphFallback()) ensureSdGlyphsResident(resolvedFontId, text, style, true);
  const int smallFontId = (style & EpdFontFamily::SMALL_CAPS) ? smallCapsFontId(resolvedFontId) : 0;
  const EpdFontFamily* smallFont = smallFontId != 0 ? &fontMap.find(smallFontId)->second : nullptr;
  bool prevFromSmallFont = false;
  shaping::PendingGlyph shaped;
  while ((cp = utf8NextCodepoint(reinterpret_cast<const uint8_t**>(&text)))) {
    if (shapedText && shaped.consume(cp)) continue;
    const bool isShapedGlyph = shapedText && shaping::isGlyphToken(cp);
    // RTL vowel marks (niqqud/harakat) are zero-advance overlays in drawText — no width.
    if (!isShapedGlyph && (BidiUtils::isTransparentMark(cp) || utf8IsCombiningMark(cp))) {
      continue;
    }
    const uint32_t smallCapCp = (style & EpdFontFamily::SMALL_CAPS) ? utf8SmallCapsUpper(cp) : cp;
    const bool isSmallCap = smallCapCp != cp;
    if (style & EpdFontFamily::SMALL_CAPS) {
      cp = smallCapCp;
    } else if (!isShapedGlyph) {
      cp = font.applyLigatures(cp, text, style);
    }

    const bool isSupSub = (style & (EpdFontFamily::SUP | EpdFontFamily::SUB)) != 0;
    const bool fromSmallFont = isSmallCap && smallFont != nullptr && !isSupSub;
    const EpdFontFamily& glyphFont = fromSmallFont ? *smallFont : font;
    // Shaped glyphs carry their advance; only fetch the glyph when they don't.
    EpdGlyph scratch;
    const EpdGlyph* glyph =
        isShapedGlyph && shaped.advanceFP >= 0 ? nullptr : glyphFont.getGlyphMetrics(cp, scratch, style);
    // Neither the UI font nor its built-in fallback covers cp.
    if (!glyph && !isShapedGlyph && glyphFont.hasGlyphFallback()) continue;

    // Differential rounding: snap (previous advance + current kern) together,
    // matching drawText so measurement and rendering agree exactly.
    if (prevCp != 0) {
      const auto kernFP = prevFromSmallFont == fromSmallFont
                              ? kernUnlessShaped(glyphFont, prevCp, cp, style, shapedText)
                              : 0;  // 4.4 fixed-point kern
      widthPx += fp4::toPixel(prevAdvanceFP + kernFP) + trackingUnlessShaped(prevCp, cp, tracking, shapedText);
    }
    prevAdvanceFP =
        scaledGlyph::advanceFP(shaped.advanceOr(glyph ? glyph->advanceX : 0), isSupSub, isSmallCap, fromSmallFont);
    shaped.reset();
    prevCp = cp;
    prevFromSmallFont = fromSmallFont;
  }
  widthPx += fp4::toPixel(prevAdvanceFP);  // final glyph's advance
  return widthPx;
}

bool GfxRenderer::resolveForDisplay(const int fontId, const char* text, const EpdFontFamily::Style style,
                                    std::string& out) const {
  if (!ComplexShaper::containsComplexScript(text)) return false;
  // What getTextAdvanceX measures with its default base direction.
  std::string visual;
  const int resolvedFontId = resolveTextFontId(fontId, text, style);
  if (resolveVisualText(text, visual, BidiUtils::BidiBaseDir::AUTO, fontMap, resolvedFontId, style).text == text) {
    const auto fontIt = fontMap.find(resolvedFontId);
    const EpdFontData* font = fontIt == fontMap.end() ? nullptr : fontIt->second.getData(style);
    // A font that shapes keeps `text` as the form when it could not shape it
    // just now (e.g. memory ran short): drawn without a form, the word could shape
    // at another width than the one layout measured. A script the font does
    // not draw never shapes, so it needs no form.
    if (font == nullptr || font->shapeHandler == nullptr) return false;
    const auto* p = reinterpret_cast<const unsigned char*>(text);
    const indic::ScriptInfo* script = nullptr;
    while (script == nullptr && *p) script = indic::scriptOf(utf8NextCodepoint(&p));
    if (script == nullptr || !fontIt->second.hasCodepoint(script->probe, style)) return false;
    visual = text;
  }
  out.swap(visual);
  return true;
}

GfxRenderer::ShapingMemoScope::ShapingMemoScope(const bool enabled) : enabled(enabled) {
  if (enabled) ComplexShaper::beginMemo();
}
GfxRenderer::ShapingMemoScope::~ShapingMemoScope() {
  if (enabled) ComplexShaper::endMemo();
}

bool GfxRenderer::getCodepointMetrics(const int fontId, const uint32_t cp, const EpdFontFamily::Style style,
                                      int32_t& advanceFP, int& top) const {
  if (uiScaleActive_) {
    const PhysicalScope off(*this);
    const bool ok = getCodepointMetrics(fontId, cp, style, advanceFP, top);
    advanceFP = static_cast<int32_t>(lroundf(advanceFP / uiScale_));
    top = lp(top);
    return ok;
  }
  const auto fontIt = fontMap.find(fontId);
  if (fontIt == fontMap.end()) return false;
  const auto glyph = fontIt->second.getGlyph(cp, style);
  if (!glyph) return false;
  advanceFP = glyph->advanceX;
  top = glyph->top;
  return true;
}

int GfxRenderer::drawScaledCodepoint(const int fontId, const uint32_t cp, const EpdFontFamily::Style style, const int x,
                                     const int baselineY, const int scale256) const {
  if (uiScaleActive_) {
    const PhysicalScope off(*this);
    return lp(drawScaledCodepoint(fontId, cp, style, sp(x), sp(baselineY), scale256));
  }
  if (scale256 <= 0) return 0;
  if (fontCacheManager_ && fontCacheManager_->isScanning()) {
    char utf8[5] = {};
    utf8AppendCodepoint(utf8, cp);
    fontCacheManager_->recordText(utf8, fontId, style);
    return 0;
  }
  const auto fontIt = fontMap.find(fontId);
  if (fontIt == fontMap.end()) return 0;
  const EpdFontFamily& font = fontIt->second;
  EpdGlyph scratch;
  GlyphBitmapSource source;
  const EpdGlyph* glyph = font.getGlyph(cp, scratch, style, &source);
  if (!glyph) return 0;
  const int advance = fp4::toPixel(static_cast<int32_t>(glyph->advanceX) * scale256 / 256);
  const EpdFontData* fontData = source.font;
  const uint8_t* bitmap = getGlyphBitmap(source, glyph);
  if (!bitmap) return advance;

  const int srcW = glyph->width;
  const int srcH = glyph->height;
  const bool is2Bit = fontData->is2Bit;
  // Raw coverage: 1-bit fonts read 0 or 3, 2-bit fonts 0 (white) .. 3 (black); 0 outside the bitmap.
  const auto sample = [&](const int sx, const int sy) -> int {
    if (sx < 0 || sy < 0 || sx >= srcW || sy >= srcH) return 0;
    const int pos = sy * srcW + sx;
    if (is2Bit) return (bitmap[pos >> 2] >> ((3 - (pos & 3)) * 2)) & 0x3;
    return ((bitmap[pos >> 3] >> (7 - (pos & 7))) & 1) ? 3 : 0;
  };

  const int dstW = (srcW * scale256 + 255) / 256;
  const int dstH = (srcH * scale256 + 255) / 256;
  const int left = x + glyph->left * scale256 / 256;
  const int top = baselineY - glyph->top * scale256 / 256;
  // Source position of each destination pixel centre, 16.16 fixed point.
  if (!glyphIntersectsStrip(left, top, left + dstW - 1, top + dstH - 1)) return advance;
  const RenderMode mode = absoluteGrayPlanes ? BW : renderMode;
  const int32_t step = (256 << 16) / scale256;
  const int32_t origin = step / 2 - (1 << 15);
  // Rows are drawn as 2bpp runs of up to 256 pixels (drop caps can scale up).
  constexpr int RUN = 256;
  uint8_t run[RUN / 4];
  for (int dy = 0; dy < dstH; ++dy) {
    const int32_t sy = origin + dy * step;
    const int y0 = sy >> 16;
    const int fy = (sy >> 8) & 0xFF;
    for (int runX = 0; runX < dstW; runX += RUN) {
      const int runW = std::min(RUN, dstW - runX);
      memset(run, 0, (runW + 3) / 4);
      bool anyInk = false;
      for (int i = 0; i < runW; ++i) {
        const int32_t sx = origin + (runX + i) * step;
        const int x0 = sx >> 16;
        const int fx = (sx >> 8) & 0xFF;
        const int upper = sample(x0, y0) * (256 - fx) + sample(x0 + 1, y0) * fx;
        const int lower = sample(x0, y0 + 1) * (256 - fx) + sample(x0 + 1, y0 + 1) * fx;
        // Interpolated coverage 0..3 in 16.16, rounded to a 2bpp level.
        const int level = ((upper * (256 - fy) + lower * fy) + (1 << 15)) >> 16;
        if (level == 0) continue;
        run[i >> 2] |= static_cast<uint8_t>(level << (6 - (i & 3) * 2));
        anyInk = true;
      }
      if (!anyInk) continue;
      const glyphBitmap::Frame frame{left + runX, top + dy, 1, 0, 0, 1};
      drawGlyphBitmap(run, runW, 1, frame, /*twoBit=*/true, mode, true);
    }
  }
  return advance;
}

int GfxRenderer::getFontAscenderSize(const int fontId) const {
  if (uiScaleActive_) {
    const PhysicalScope off(*this);
    return lp(getFontAscenderSize(fontId));
  }
  const auto fontIt = fontMap.find(fontId);
  if (fontIt == fontMap.end()) {
    LOG_ERR("GFX", "Font %d not found", fontId);
    return 0;
  }

  return fontIt->second.getData(EpdFontFamily::REGULAR)->ascender;
}

int GfxRenderer::getLineHeight(const int fontId) const {
  if (uiScaleActive_) {
    const PhysicalScope off(*this);
    return lp(getLineHeight(fontId));
  }
  const auto fontIt = fontMap.find(fontId);
  if (fontIt == fontMap.end()) {
    LOG_ERR("GFX", "Font %d not found", fontId);
    return 0;
  }

  return fontIt->second.getData(EpdFontFamily::REGULAR)->advanceY;
}

int GfxRenderer::getLineHeight(const int fontId, const float compression) const {
  if (uiScaleActive_) {
    const PhysicalScope off(*this);
    return lp(getLineHeight(fontId, compression));
  }
  const auto fontIt = fontMap.find(fontId);
  if (fontIt == fontMap.end()) {
    LOG_ERR("GFX", "Font %d not found", fontId);
    return 0;
  }
  return static_cast<int>(fontIt->second.getSizeInPixels() * compression + 0.5f);
}

int GfxRenderer::getTextHeight(const int fontId) const {
  if (uiScaleActive_) {
    const PhysicalScope off(*this);
    return lp(getTextHeight(fontId));
  }
  const auto fontIt = fontMap.find(fontId);
  if (fontIt == fontMap.end()) {
    LOG_ERR("GFX", "Font %d not found", fontId);
    return 0;
  }
  return fontIt->second.getData(EpdFontFamily::REGULAR)->ascender;
}

void GfxRenderer::drawTextRotated90CW(const int fontId, const int x, const int y, const char* text, const bool black,
                                      const EpdFontFamily::Style style) const {
  if (uiScaleActive_) {
    const PhysicalScope off(*this);
    drawTextRotated90CW(fontId, sp(x), sp(y), text, black, style);
    return;
  }
  // Cannot draw a NULL / empty string
  if (text == nullptr || *text == '\0') {
    return;
  }

  // Route non-Latin strings to the fallback font (see resolveTextFontId).
  const int resolvedFontId = resolveTextFontId(fontId, text, style);
  const auto fontIt = fontMap.find(resolvedFontId);
  if (fontIt == fontMap.end()) {
    LOG_ERR("GFX", "Font %d not found", resolvedFontId);
    return;
  }
  const auto& font = fontIt->second;
  std::string visual;
  const Utf8TextScan scan = utf8ScanText(text);
  if (scan.tokenPlanes) text = replaceTokenPlanes(text, visual);
  const VisualText visualText =
      scan.complexScript ? resolveComplexText(text, visual, &font, style) : VisualText{text, false};
  text = visualText.text;
  // Redirected to the SD fallback: batch-load the string's glyphs so the draw
  // loop below doesn't fault them in one SD read at a time (#2725).
  if (resolvedFontId != fontId || font.hasGlyphFallback()) {
    ensureSdGlyphsResident(resolvedFontId, text, style, false);
  }

  int lastBaseY = y;
  int lastBaseLeft = 0;
  int lastBaseWidth = 0;
  int lastBaseTop = 0;
  int32_t prevAdvanceFP = 0;  // 12.4 fixed-point: prev glyph's advance + next kern for snap

  uint32_t cp;
  uint32_t prevCp = 0;
  shaping::PendingGlyph shaped;
  while ((cp = utf8NextCodepoint(reinterpret_cast<const uint8_t**>(&text)))) {
    if (visualText.shaped && shaped.consume(cp)) continue;
    const bool isShapedGlyph = visualText.shaped && shaping::isGlyphToken(cp);
    // RTL vowel marks (Hebrew niqqud, Arabic harakat) ride the combining-mark
    // path: zero-advance overlays on the preceding base glyph (applyBidiVisual
    // emits base-then-marks per UAX#9 L3). anchorFor pins position-sensitive
    // niqqud (dagesh, shin/sin dots, holam) to their spot on the base; other
    // marks stay centered, raised above the base or (kasra) at their
    // font-native position. Fonts without their glyphs — the built-ins — miss
    // the getGlyph lookup and skip them, as before.
    if (!isShapedGlyph && (utf8IsCombiningMark(cp) || BidiUtils::isTransparentMark(cp))) {
      // getGlyph falls back to U+FFFD, which would be stamped over the base.
      if (!font.hasCodepoint(cp, style)) continue;
      const auto combiningGlyph = font.getGlyph(cp, style);
      if (!combiningGlyph) continue;
      const auto anchor = combiningMark::anchorFor(cp);
      const int raiseBy =
          combiningMark::raiseAboveBase(anchor, combiningGlyph->top, combiningGlyph->height, lastBaseTop);
      const int combiningX = x - raiseBy;
      const int combiningY = combiningMark::anchorOverRotated90CW(anchor, lastBaseY, lastBaseLeft, lastBaseWidth,
                                                                  combiningGlyph->left, combiningGlyph->width);
      renderCharImpl<TextRotation::Rotated90CW>(*this, renderMode, font, cp, combiningX, combiningY, black, style);
      continue;
    }

    if (!isShapedGlyph) cp = font.applyLigatures(cp, text, style);

    EpdGlyph scratch;
    const EpdGlyph* glyph = font.getGlyphMetrics(cp, scratch, style);
    // Neither the UI font nor its built-in fallback covers cp.
    if (!glyph && !isShapedGlyph && font.hasGlyphFallback()) continue;

    // Differential rounding: snap (previous advance + current kern) as one unit,
    // subtracting for the rotated coordinate direction.
    if (prevCp != 0) {
      const auto kernFP = kernUnlessShaped(font, prevCp, cp, style, visualText.shaped);  // 4.4 fixed-point kern
      lastBaseY -= fp4::toPixel(prevAdvanceFP + kernFP);  // snap 12.4 fixed-point to nearest pixel
    }

    lastBaseLeft = glyph ? glyph->left : 0;
    lastBaseWidth = glyph ? glyph->width : 0;
    lastBaseTop = glyph ? glyph->top : 0;
    prevAdvanceFP = shaped.advanceOr(glyph ? glyph->advanceX : 0);  // 12.4 fixed-point

    // Text x runs along screen -y and text y along screen +x.
    renderCharImpl<TextRotation::Rotated90CW>(*this, renderMode, font, cp, x + shaped.dy, lastBaseY - shaped.dx, black,
                                              style);
    shaped.reset();
    prevCp = cp;
  }
}

uint8_t* GfxRenderer::getFrameBuffer() const { return frameBuffer; }

size_t GfxRenderer::getBufferSize() const { return frameBufferSize; }

// unused
// void GfxRenderer::grayscaleRevert() const { display.grayscaleRevert(); }

void GfxRenderer::displayGrayscaleBase(HalDisplay::RefreshMode fallback) const {
  absoluteGrayPlanes = false;
  display.displayGrayscaleBase(applyPromotedRefresh(fallback), fadingFix);
}

bool GfxRenderer::displayGrayscaleBase(HalDisplay::GrayscaleMode mode, HalDisplay::RefreshMode fallback) const {
  absoluteGrayPlanes = false;
  if (!display.displayGrayscaleBase(mode, promotedRefreshPending_ ? promotedRefresh_ : fallback, fadingFix))
    return false;
  promotedRefreshPending_ = false;
  absoluteGrayPlanes = mode != HalDisplay::GrayscaleMode::Overlay;
  return true;
}

bool GfxRenderer::displayRetainedGrayscaleOverlay(int x, int y, int width, int height, bool restore) const {
  if (x < 0 || y < 0 || width <= 0 || height <= 0 || x >= getScreenWidth() || y >= getScreenHeight() ||
      width > getScreenWidth() - x || height > getScreenHeight() - y)
    return false;
  int ax, ay, bx, by;
  rotateCoordinates(orientation, x, y, &ax, &ay, panelWidth, panelHeight);
  rotateCoordinates(orientation, x + width - 1, y + height - 1, &bx, &by, panelWidth, panelHeight);
  const int x0 = std::min(ax, bx), y0 = std::min(ay, by);
  return display.displayRetainedGrayscaleOverlay(x0, y0, std::abs(ax - bx) + 1, std::abs(ay - by) + 1, restore);
}

void GfxRenderer::preconditionGrayscale() const { display.preconditionGrayscale(); }

void GfxRenderer::copyGrayscaleLsbBuffers() const { display.copyGrayscaleLsbBuffers(frameBuffer); }

void GfxRenderer::copyGrayscaleMsbBuffers() const { display.copyGrayscaleMsbBuffers(frameBuffer); }

void GfxRenderer::displayGrayBuffer() const {
  display.displayGrayBuffer(fadingFix);
  absoluteGrayPlanes = false;
}

void GfxRenderer::setRenderMode(RenderMode mode) {
  if (mode == BW && absoluteGrayPlanes) {
    display.cleanupGrayscaleBuffers(nullptr);  // cancel an unfinished absolute pass
    absoluteGrayPlanes = false;
  }
  renderMode = mode;
}

void GfxRenderer::writeGrayscalePlaneStrip(bool lsbPlane, const uint8_t* scratch, int yStart, int numRows) const {
  // Guard the uint16_t casts below: a negative would wrap to a huge length.
  assert(yStart >= 0 && numRows > 0 && yStart <= static_cast<int>(panelHeight) - numRows);
  display.writeGrayscalePlaneStrip(lsbPlane, scratch, static_cast<uint16_t>(yStart), static_cast<uint16_t>(numRows));
}

void GfxRenderer::freeBwBufferChunks() {
  for (auto& bwBufferChunk : bwBufferChunks) {
    if (bwBufferChunk) {
      free(bwBufferChunk);
      bwBufferChunk = nullptr;
    }
  }
}

/**
 * This should be called before grayscale buffers are populated.
 * A `restoreBwBuffer` call should always follow the grayscale render if this method was called.
 * Uses chunked allocation to avoid needing 48KB of contiguous memory.
 * Returns true if buffer was stored successfully, false if allocation failed.
 */
bool GfxRenderer::storeBwBuffer() {
  // Allocate and copy each chunk
  for (size_t i = 0; i < bwBufferChunks.size(); i++) {
    // Check if any chunks are already allocated
    if (bwBufferChunks[i]) {
      LOG_ERR("GFX", "!! BW buffer chunk %zu already stored - this is likely a bug, freeing chunk", i);
      free(bwBufferChunks[i]);
      bwBufferChunks[i] = nullptr;
    }

    const size_t offset = i * BW_BUFFER_CHUNK_SIZE;
    const size_t chunkSize = std::min(BW_BUFFER_CHUNK_SIZE, static_cast<size_t>(frameBufferSize - offset));
    bwBufferChunks[i] = static_cast<uint8_t*>(malloc(chunkSize));

    if (!bwBufferChunks[i]) {
      LOG_ERR("GFX", "!! Failed to allocate BW buffer chunk %zu (%zu bytes)", i, chunkSize);
      // Free previously allocated chunks
      freeBwBufferChunks();
      return false;
    }

    memcpy(bwBufferChunks[i], frameBuffer + offset, chunkSize);
  }

  LOG_DBG("GFX", "Stored BW buffer in %zu chunks (%zu bytes each)", bwBufferChunks.size(), BW_BUFFER_CHUNK_SIZE);
  return true;
}

/**
 * This can only be called if `storeBwBuffer` was called prior to the grayscale render.
 * It should be called to restore the BW buffer state after grayscale rendering is complete.
 * Uses chunked restoration to match chunked storage.
 */
void GfxRenderer::restoreBwBuffer(const bool resyncPanelBaseline) {
  // Check if all chunks are allocated
  bool missingChunks = false;
  for (const auto& bwBufferChunk : bwBufferChunks) {
    if (!bwBufferChunk) {
      missingChunks = true;
      break;
    }
  }

  if (missingChunks) {
    freeBwBufferChunks();
    return;
  }

  for (size_t i = 0; i < bwBufferChunks.size(); i++) {
    const size_t offset = i * BW_BUFFER_CHUNK_SIZE;
    const size_t chunkSize = std::min(BW_BUFFER_CHUNK_SIZE, static_cast<size_t>(frameBufferSize - offset));
    memcpy(frameBuffer + offset, bwBufferChunks[i], chunkSize);
  }

  if (resyncPanelBaseline) {
    display.cleanupGrayscaleBuffers(frameBuffer);
  }

  freeBwBufferChunks();
  LOG_DBG("GFX", "Restored and freed BW buffer chunks");
}

/**
 * Cleanup grayscale buffers using the current frame buffer.
 * Use this when BW buffer was re-rendered instead of stored/restored.
 */
void GfxRenderer::cleanupGrayscaleWithFrameBuffer() const {
  if (frameBuffer) {
    display.cleanupGrayscaleBuffers(frameBuffer);
  }
}

void GfxRenderer::getOrientedViewableTRBL(int* outTop, int* outRight, int* outBottom, int* outLeft) const {
  if (uiScaleActive_) {
    const PhysicalScope off(*this);
    getOrientedViewableTRBL(outTop, outRight, outBottom, outLeft);
    for (int* v : {outTop, outRight, outBottom, outLeft}) {
      if (v) *v = lp(*v);
    }
    return;
  }
  // Board truth: the bezel insets live in the active profile (panel-native
  // portrait frame); this only rotates them into the current orientation.
  const BoardConfig::ViewableInsets& vi = BoardConfig::ACTIVE.viewableInsets;
  switch (orientation) {
    case Portrait:
      *outTop = vi.top;
      *outRight = vi.right;
      *outBottom = vi.bottom;
      *outLeft = vi.left;
      break;
    case LandscapeClockwise:
      *outTop = vi.left;
      *outRight = vi.top;
      *outBottom = vi.right;
      *outLeft = vi.bottom;
      break;
    case PortraitInverted:
      *outTop = vi.bottom;
      *outRight = vi.left;
      *outBottom = vi.top;
      *outLeft = vi.right;
      break;
    case LandscapeCounterClockwise:
      *outTop = vi.right;
      *outRight = vi.bottom;
      *outBottom = vi.left;
      *outLeft = vi.top;
      break;
  }
}
