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
#include <new>

#include "../Memory/Memory.h"
#include "FontCacheManager.h"
#include "GlyphBitmap.h"
#include "TextAdvance.h"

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

// True when the advance table has every character of `text`, so it can be measured without
// loading glyphs.
bool sdAdvancesCover(const SdCardFont& font, const char* text, const uint8_t styleIdx) {
  while (const uint32_t cp = utf8NextCodepoint(reinterpret_cast<const uint8_t**>(&text))) {
    if (utf8IsCombiningMark(cp) || BidiUtils::isTransparentMark(cp)) continue;
    if (font.getAdvance(cp, styleIdx) == 0) return false;
  }
  return true;
}

uint16_t getSdCardSpaceAdvance(SdCardFont& font, const EpdFontFamily::Style style) {
  const uint8_t resolvedStyle = resolveSdCardStyle(font, style);
  const uint16_t advance = font.getAdvance(' ', resolvedStyle);
  if (advance != 0) return advance;

  // Zero means uncached (full table, style not prewarmed, or failed
  // preparation): read the glyph, as the per-codepoint slow path does.
  const EpdFont* epdFont = font.getEpdFont(resolvedStyle);
  const EpdGlyph* glyph = epdFont ? epdFont->getGlyph(' ') : nullptr;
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

const uint8_t* GfxRenderer::getGlyphBitmap(const EpdFontData* fontData, const EpdGlyph* glyph) const {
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
    const uint32_t glyphIndex = static_cast<uint32_t>(glyph - fontData->glyph);
    // Belt and braces after the getGlyph/getDataForGlyph pairing fix: a glyph pointer that
    // does not belong to fontData's array makes this difference meaningless, and every
    // consumer downstream (group lookup, slab key, scratch sizing) trusts it. The glyph count
    // isn't stored, but the interval table is sorted with contiguous offsets, so the last
    // interval gives it in O(1). Only reached for built-in compressed fonts, whose interval
    // table is always complete (SD fonts have groups == nullptr and never get here).
    uint32_t glyphCount = 0;
    if (fontData->codepoints) {
      glyphCount = fontData->codepointCount;
    } else if (fontData->intervals && fontData->intervalCount > 0) {
      const EpdUnicodeInterval& lastIv = fontData->intervals[fontData->intervalCount - 1];
      glyphCount = lastIv.offset + (lastIv.last - lastIv.first + 1);
    }
    if (glyphCount > 0) {
      if (glyph < fontData->glyph || glyphIndex >= glyphCount) {
        LOG_ERR("GFX", "Glyph/fontData mismatch (index %u, count %u); dropping glyph", glyphIndex, glyphCount);
        return nullptr;
      }
    }
    // For page-buffer hits the pointer is stable for the page lifetime.
    // For hot-group hits it is valid only until the next getBitmap() call — callers
    // must consume it (draw the glyph) before requesting another bitmap.
    return fd->getBitmap(fontData, glyph, glyphIndex);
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
  // An SD font whose page bitmaps could not be allocated (heap) has none: drop the glyph rather
  // than index from a null base (device: load fault at 0x57b2c mid-chapter-build).
  if (fontData->bitmap == nullptr) return nullptr;
  return &fontData->bitmap[glyph->dataOffset];
}

// The SD font whose advance table a string will actually be measured against: the font itself
// when it is an SD font, otherwise the SD fallback registered for a built-in primary. A string
// containing glyphs the primary lacks is redirected wholesale by resolveTextFontId, and it is
// then the FALLBACK's table that must be warm -- left cold, those glyphs measure zero and draw
// on top of one another.
SdCardFont* GfxRenderer::sdFontForWarmup(const int fontId) const {
  auto it = sdCardFonts_.find(fontId);
  if (it != sdCardFonts_.end()) return it->second;
  const auto fb = fallbackFontMap_.find(fontId);
  if (fb == fallbackFontMap_.end()) return nullptr;
  it = sdCardFonts_.find(fb->second);
  return it == sdCardFonts_.end() ? nullptr : it->second;
}

bool GfxRenderer::sdAdvancesReady(const int fontId) const {
  const auto font = sdFontForWarmup(fontId);
  return !font || font->hasAdvanceTable();
}

void GfxRenderer::ensureSdCardFontReady(int fontId, const char* utf8Text, uint8_t styleMask) const {
  if (const auto font = sdFontForWarmup(fontId)) {
    std::string shaped;
    appendShapedRtlTokens(utf8Text, shaped);
    int missed = font->buildAdvanceTable(utf8Text, styleMask, shaped.empty() ? nullptr : shaped.c_str());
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
                                        const uint8_t styleMask) const {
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
    int missed = it->second->buildAdvanceTablePacked(segments, segmentLens, segmentCount, includeSpace, includeHyphen,
                                                     styleMask, shaped.empty() ? nullptr : shaped.c_str());
    if (missed > 0) {
      LOG_DBG("GFX", "ensureSdCardFontReady: %d glyph(s) not found", missed);
    }
    return;
  }
  // TTF (vector) fonts: nothing to do — glyphs fault in on demand at getGlyph
  // and the page is batch-warmed by the render scan (see the other overload).
}

void GfxRenderer::begin() {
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
                                // Shed, never delete: the sink can run from inside a sized face's
                                // own glyph fault, which releaseResidentCaches() already skips.
                                for (auto& slot : sizedVectorFaces_) {
                                  if (slot.font) slot.font->releaseResidentCaches();
                                }
                                const size_t after = freeink::MemoryManager::instance().freeBytes();
                                return after > before ? after - before : 0;
                              }});
#endif
}

void GfxRenderer::unregisterTtfFont(const int fontId) {
  const auto it = ttfFonts_.find(fontId);
  if (it == ttfFonts_.end()) return;
#if CROSSPOINT_VECTOR_FONTS
  // Only a root owns FreeType faces; a registered variant (a UI or lookup size) borrows them.
  if (it->second && it->second->root() == it->second) releaseSizedVectorFaces(it->second);
#endif
  ttfFonts_.erase(it);
}

void GfxRenderer::releaseSizedVectorFaces(const TtfEpdFont* root) const {
#if CROSSPOINT_VECTOR_FONTS
  for (auto& slot : sizedVectorFaces_) {
    if (slot.root == nullptr || (root != nullptr && slot.root != root)) continue;
    delete slot.font;
    slot = {};
  }
#else
  (void)root;
#endif
}

TtfEpdFont* GfxRenderer::sizedVectorFace(const int fontId, const uint16_t scale) const {
#if CROSSPOINT_VECTOR_FONTS
  // Below this, a few percent of size is less than a pixel of stretch and not worth a face.
  static constexpr uint16_t MIN_POINT_SIZE = 6;
  static constexpr uint16_t MAX_POINT_SIZE = 96;
  // A cap, not a reservation: the arena (PSRAM, FontPsram) grows to what the page draws. A
  // paragraph of large kanji is a few hundred glyphs of ~1 KB each.
  static constexpr size_t GLYPH_CACHE_BYTES = 256 * 1024;
  static constexpr uint16_t MAX_GLYPHS = 1024;

  if (scale == 256) return nullptr;
  const auto it = ttfFonts_.find(fontId);
  if (it == ttfFonts_.end() || it->second == nullptr) return nullptr;
  TtfEpdFont* base = it->second;
  const uint32_t target = (static_cast<uint32_t>(base->pointSize()) * scale + 128) / 256;
  if (target == base->pointSize() || target < MIN_POINT_SIZE || target > MAX_POINT_SIZE) return nullptr;

  const TtfEpdFont* root = base->root();
  SizedVectorFace* victim = &sizedVectorFaces_[0];
  for (auto& slot : sizedVectorFaces_) {
    if (slot.root == root && slot.pointSize == target) {
      slot.lastUse = ++sizedVectorClock_;
      return slot.font;  // nullptr when creating it failed: stay on the scaled bitmap
    }
    if (slot.root == nullptr) {
      victim = &slot;
    } else if (victim->root != nullptr && slot.lastUse < victim->lastUse) {
      victim = &slot;
    }
  }

  delete victim->font;
  *victim = {};
  // The slot is filled only once the face works; a failure is remembered so it is not retried
  // per glyph, until the root is released or the slot is reused.
  auto* face = new (std::nothrow) TtfEpdFont();
  if (face == nullptr) {
    LOG_ERR("GFX", "OOM: sized vector face %upt", static_cast<unsigned>(target));
  } else if (!face->loadVariantOf(*base, static_cast<uint16_t>(target), /*twoBit=*/true, GLYPH_CACHE_BYTES,
                                  MAX_GLYPHS)) {
    LOG_ERR("GFX", "Sized vector face %upt failed", static_cast<unsigned>(target));
    delete face;
    face = nullptr;
  }
  *victim = {root, static_cast<uint16_t>(target), face, ++sizedVectorClock_};
  return face;
#else
  (void)fontId;
  (void)scale;
  return nullptr;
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
  frameBufferContentsStale_ = true;  // the borrower writes over these bytes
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
}

void GfxRenderer::prewarmText(const int fontId, const char* text, const uint8_t styleMask) const {
  if (!fontCacheManager_ || text == nullptr || *text == '\0') return;
  // styleMask is 1 << Style; resolution needs the Style itself. Lowest set bit wins when a
  // caller asks for several at once -- they share a font family, so any of them resolves alike.
  auto style = EpdFontFamily::REGULAR;
  for (uint8_t bit = 0; bit < 4; bit++) {
    if (styleMask & (1u << bit)) {
      style = static_cast<EpdFontFamily::Style>(bit);
      break;
    }
  }
  fontCacheManager_->prewarmCache(resolveTextFontId(fontId, text, style), text, styleMask);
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
  const EpdFontFamily& fallback = fallbackIt->second;
  // Redirecting is all-or-nothing: every glyph is then looked up in the fallback family. What
  // that family lacks (a CJK-only SD font has no Latin) must land on a SIZE-MATCHED next stop,
  // which SdCardFontSystem::registerUiFallbacks wires up -- without it the miss falls through
  // to the global fallback, the companion loaded at the reader's point size, and a 12pt string
  // draws part of itself at 14pt.
  // A non-CJK gap is worth redirecting too -- the IPA in a dictionary pronunciation is the case
  // this exists for -- but only to a fallback that also carries Latin. The redirect is
  // all-or-nothing, so sending a Latin string to a CJK-only companion because of one stray
  // character would blank everything around it.
  const bool fallbackHasLatin = fallback.hasCodepoint('a', style);
  const char* cursor = text;
  uint32_t cp;
  while ((cp = utf8NextCodepoint(reinterpret_cast<const uint8_t**>(&cursor)))) {
    if (primary.hasCodepoint(cp, style) || !fallback.hasCodepoint(cp, style)) continue;
    if (utf8IsCjkCodepoint(cp) || fallbackHasLatin) return fallbackFontId;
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
  // A string can redirect whole to a size-matched SD fallback. Without a redirect only a custom UI
  // font (an SD font in the UI slot) has glyphs to load.
  for (uint32_t i = 0; i < textCount && fallbackFontId == fontId; i++) {
    const char* text = getter(ctx, i);
    if (!text || !*text) continue;
    fallbackFontId = resolveTextFontId(fontId, text, style);
  }
  if (fallbackFontId == fontId && !primary->second.hasGlyphFallback()) return;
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

enum class TextRotation { None, Rotated90CW, Rotated90CCW };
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

// Shared glyph rendering logic for normal and rotated text.
// Coordinate mapping and cursor advance direction are selected at compile time via the template parameter.
// Render a glyph at 50% scale. Used for SUP/SUB style bits.
//
// Each destination pixel represents a 2x2 source block. Drawing when that block
// contains ink preserves thin strokes that nearest-neighbor sampling can skip.
//
// The advance width is also halved in drawText() so layout reserves exactly the right
// horizontal space for the scaled glyph.
// Rotation mirrors renderCharImpl's Rotated90CCW mapping applied to the SCALED destination grid.
// Without it a rotated SUP/SUB glyph has no renderer at all: drawCharVerticalRotatedInCell blits
// through the UNSCALED path, so a half-size annotation glyph (vertical-text ruby containing a
// chounpu or a bracket) came out at full size.
template <TextRotation Rotation = TextRotation::None>
static void renderCharScaled(const GfxRenderer& renderer, GfxRenderer::RenderMode renderMode,
                             const EpdFontFamily& fontFamily, const uint32_t cp, int cursorX, int cursorY,
                             const bool pixelState, const EpdFontFamily::Style style) {
  if (renderer.grayPlanesAreAbsolute()) renderMode = GfxRenderer::BW;
  const EpdGlyph* glyph = fontFamily.getGlyph(cp, style);
  if (!glyph) return;

  const EpdFontData* fontData = fontFamily.getDataForGlyph(cp, style);
  const uint8_t* bitmap = renderer.getGlyphBitmap(fontData, glyph);
  if (!bitmap) return;

  const int srcW = glyph->width;
  const int srcH = glyph->height;
  const int dstW = (srcW + 1) / 2;  // ceil so odd-width glyphs aren't clipped
  const int dstH = (srcH + 1) / 2;
  // Scale the glyph bearing by the same factor so the scaled glyph sits at the correct
  // pixel offset from the (already-shifted) cursor position.
  const int baseX = cursorX + glyph->left / 2;
  const int baseY = cursorY - glyph->top / 2;

  // dstX/dstY index the scaled glyph grid; map them to the screen for the requested rotation.
  // The bearings are halved for the same reason baseX/baseY halve them: the grid is half-size.
  const int outerBase = cursorX + glyph->top / 2;
  const int innerBase = cursorY + glyph->left / 2;
  const auto plot = [&](const int dstX, const int dstY) {
    if constexpr (Rotation == TextRotation::Rotated90CCW) {
      renderer.drawPixel(outerBase - dstY, innerBase + dstX, pixelState);
    } else {
      renderer.drawPixel(baseX + dstX, baseY + dstY, pixelState);
    }
  };

  if (fontData->is2Bit) {
    // 2-bit packed format: 4 pixels per byte, MSB first, 2 bits per pixel.
    // raw value: 0=white, 1=light-gray, 2=dark-gray, 3=black.
    for (int dstY = 0; dstY < dstH; dstY++) {
      const int srcY = dstY * 2;
      for (int dstX = 0; dstX < dstW; dstX++) {
        const int srcX = dstX * 2;
        uint8_t coverage = 0;
        uint8_t maxRaw = 0;
        for (int sampleY = 0; sampleY < 2 && srcY + sampleY < srcH; sampleY++) {
          for (int sampleX = 0; sampleX < 2 && srcX + sampleX < srcW; sampleX++) {
            const int pos = (srcY + sampleY) * srcW + srcX + sampleX;
            const uint8_t byte = bitmap[pos >> 2];
            const uint8_t raw = (byte >> ((3 - (pos & 3)) * 2)) & 0x3;
            coverage += raw;
            if (raw > maxRaw) maxRaw = raw;
          }
        }
        if (maxRaw >= 2 || coverage >= 2) {
          plot(dstX, dstY);
        }
      }
    }
  } else {
    // 1-bit packed format: 8 pixels per byte, MSB first.
    for (int dstY = 0; dstY < dstH; dstY++) {
      const int srcY = dstY * 2;
      for (int dstX = 0; dstX < dstW; dstX++) {
        const int srcX = dstX * 2;
        bool hasInk = false;
        for (int sampleY = 0; sampleY < 2 && srcY + sampleY < srcH; sampleY++) {
          for (int sampleX = 0; sampleX < 2 && srcX + sampleX < srcW; sampleX++) {
            const int pos = (srcY + sampleY) * srcW + srcX + sampleX;
            const uint8_t byte = bitmap[pos >> 3];
            const uint8_t bit = 7 - (pos & 7);
            if ((byte >> bit) & 1) {
              hasInk = true;
            }
          }
        }
        if (hasInk) {
          plot(dstX, dstY);
        }
      }
    }
  }
}

template <TextRotation rotation = TextRotation::None>
static void renderCharImpl(const GfxRenderer& renderer, GfxRenderer::RenderMode renderMode,
                           const EpdFontFamily& fontFamily, const uint32_t cp, int cursorX, int cursorY,
                           const bool pixelState, const EpdFontFamily::Style style) {
  if (renderer.grayPlanesAreAbsolute()) renderMode = GfxRenderer::BW;
  EpdGlyph solidFallback;
  const EpdGlyph* glyph = fontFamily.getGlyphMetrics(cp, solidFallback, style);
  if (!glyph) {
    // Deduplicated per codepoint: the same undrawable character is reached once per occurrence on
    // the page, and 26 identical lines say no more than one does. Render-task only, so the static
    // needs no synchronisation.
    static uint32_t lastReported = 0;
    if (cp != lastReported && !fontFamily.hasGlyphFallback()) {
      lastReported = cp;
      LOG_ERR("GFX", "No glyph for codepoint %d (U+%04X)", cp, cp);
    }
    return;
  }

  const EpdFontData* fontData = fontFamily.getDataForGlyph(cp, style);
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
  } else if constexpr (rotation == TextRotation::Rotated90CCW) {
    // Baseline lands at screenX == cursorX (height-independent). Ascent extends
    // toward larger screenX, descent toward smaller.
    const int ob = cursorX + top;
    const int ib = cursorY + left;
    if (!renderer.glyphIntersectsStrip(ob - (height - 1), ib, ob, ib + (width - 1))) {
      return;
    }
  } else {
    const int gx0 = cursorX + left;
    const int gy0 = cursorY - top;
    if (!renderer.glyphIntersectsStrip(gx0, gy0, gx0 + width - 1, gy0 + height - 1)) {
      return;
    }
  }

  if (glyph == &solidFallback) {
    if constexpr (rotation == TextRotation::Rotated90CW) {
      renderer.fillRect(cursorX + fontData->ascender - top, cursorY - left - width + 1, height, width, pixelState);
    } else if constexpr (rotation == TextRotation::Rotated90CCW) {
      renderer.fillRect(cursorX + top - (height - 1), cursorY + left, height, width, pixelState);
    } else {
      renderer.fillRect(cursorX + left, cursorY - top, width, height, pixelState);
    }
    return;
  }
  const uint8_t* bitmap = renderer.getGlyphBitmap(fontData, glyph);
  if (bitmap == nullptr) return;

  if (bitmap != nullptr) {
    // For Normal:  outer loop advances screenY, inner loop advances screenX
    // For Rotated: outer loop advances screenX, inner loop advances screenY (in reverse)
    int outerBase, innerBase;
    if constexpr (rotation == TextRotation::Rotated90CW) {
      outerBase = cursorX + fontData->ascender - top;  // screenX = outerBase + glyphY
      innerBase = cursorY - left;                      // screenY = innerBase - glyphX
    } else if constexpr (rotation == TextRotation::Rotated90CCW) {
      outerBase = cursorX + top;   // screenX = outerBase - glyphY; baseline at cursorX
      innerBase = cursorY + left;  // screenY = innerBase + glyphX
    } else {
      outerBase = cursorY - top;   // screenY = outerBase + glyphY
      innerBase = cursorX + left;  // screenX = innerBase + glyphX
    }

    if (is2Bit) {
      int pixelPosition = 0;
      for (int glyphY = 0; glyphY < height; glyphY++) {
        const int outerCoord = outerBase + glyphY;
        for (int glyphX = 0; glyphX < width; glyphX++, pixelPosition++) {
          int screenX, screenY;
          if constexpr (rotation == TextRotation::Rotated90CW) {
            screenX = outerCoord;
            screenY = innerBase - glyphX;
          } else if constexpr (rotation == TextRotation::Rotated90CCW) {
            screenX = outerBase - glyphY;
            screenY = innerBase + glyphX;
          } else {
            screenX = innerBase + glyphX;
            screenY = outerCoord;
          }

          const uint8_t byte = bitmap[pixelPosition >> 2];
          const uint8_t bit_index = (3 - (pixelPosition & 3)) * 2;
          // the direct bit from the font is 0 -> white, 1 -> light gray, 2 -> dark gray, 3 -> black
          // we swap this to better match the way images and screen think about colors:
          // 0 -> black, 1 -> dark grey, 2 -> light grey, 3 -> white
          const uint8_t bmpVal = 3 - ((byte >> bit_index) & 0x3);

          if (renderMode == GfxRenderer::BW && bmpVal < 3) {
            // Black (also paints over the grays in BW mode)
            renderer.drawPixel(screenX, screenY, pixelState);
          } else if (renderMode == GfxRenderer::GRAYSCALE_MSB && (bmpVal == 1 || bmpVal == 2)) {
            // Light gray (also mark the MSB if it's going to be a dark gray too)
            // Dedicated X3 gray LUTs now provide proper 4-level gray on both devices
            // We have to flag pixels in reverse for the gray buffers, as 0 leave alone, 1 update
            renderer.drawPixel(screenX, screenY, false);
          } else if (renderMode == GfxRenderer::GRAYSCALE_LSB && bmpVal == 1) {
            // Dark gray
            renderer.drawPixel(screenX, screenY, false);
          }
        }
      }
    } else {
      int pixelPosition = 0;
      for (int glyphY = 0; glyphY < height; glyphY++) {
        const int outerCoord = outerBase + glyphY;
        for (int glyphX = 0; glyphX < width; glyphX++, pixelPosition++) {
          int screenX, screenY;
          if constexpr (rotation == TextRotation::Rotated90CW) {
            screenX = outerCoord;
            screenY = innerBase - glyphX;
          } else if constexpr (rotation == TextRotation::Rotated90CCW) {
            screenX = outerBase - glyphY;
            screenY = innerBase + glyphX;
          } else {
            screenX = innerBase + glyphX;
            screenY = outerCoord;
          }

          const uint8_t byte = bitmap[pixelPosition >> 3];
          const uint8_t bit_index = 7 - (pixelPosition & 7);

          if ((byte >> bit_index) & 1) {
            renderer.drawPixel(screenX, screenY, pixelState);
          }
        }
      }
    }
  }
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
}

static int scaleSigned(const int value, const uint16_t scale) {
  const int64_t scaled = static_cast<int64_t>(value) * scale;
  return static_cast<int>(scaled >= 0 ? (scaled + 128) / 256 : (scaled - 128) / 256);
}

static int scalePositive(const int value, const uint16_t scale) {
  return std::max(0, static_cast<int>((static_cast<int64_t>(value) * scale + 128) / 256));
}

// Ink in one source texel, 0 (none) .. 255 (full). Both glyph formats reduce to the same scale so
// the sampler below does not have to care which one it is reading.
// binarize collapses the 2-bit tones to "any ink at all". The BW pass needs it: the panel has one
// bit per pixel and the old renderer drew every non-white texel solid, so the font's light level is
// a shape the glyph HAS, not a third of a pixel's worth of coverage. Interpolating it as coverage
// instead would thin every enlarged 2-bit glyph and erase a stroke drawn entirely at that level.
static inline uint8_t glyphTexelInk(const uint8_t* bitmap, const bool is2Bit, const bool binarize, const int pos) {
  if (is2Bit) {
    const uint8_t byte = bitmap[pos >> 2];
    const uint8_t raw = (byte >> ((3 - (pos & 3)) * 2)) & 0x3;  // 0 = no ink, 3 = darkest
    if (binarize) return raw ? 255 : 0;
    return static_cast<uint8_t>(raw * 85);
  }
  return ((bitmap[pos >> 3] >> (7 - (pos & 7))) & 1) ? 255 : 0;
}

// Ink at a fractional position in the glyph, bilinear over the four texels around it. 16.16 fixed
// point throughout: the C3 has no FPU, and the intermediates stay under 2^25 for any glyph the
// fonts carry.
//
// This is what makes an upscaled edge follow the glyph's shape. Point-sampling copies whichever
// texel the destination pixel happens to land on, so a magnified edge is the source staircase
// magnified with it; reading the coverage between texels instead lets the threshold below put the
// edge where the outline actually is.
static inline uint8_t sampleGlyphInk(const uint8_t* bitmap, const bool is2Bit, const bool binarize, const int gw,
                                     const int gh, int32_t sxFP, int32_t syFP) {
  if (sxFP < 0) sxFP = 0;  // clamp to the edge texel: there is nothing to interpolate with outside
  if (syFP < 0) syFP = 0;
  int x0 = sxFP >> 16;
  int y0 = syFP >> 16;
  const uint32_t fx = static_cast<uint32_t>(sxFP) & 0xFFFF;
  const uint32_t fy = static_cast<uint32_t>(syFP) & 0xFFFF;
  if (x0 > gw - 1) x0 = gw - 1;
  if (y0 > gh - 1) y0 = gh - 1;
  const int x1 = x0 + 1 < gw ? x0 + 1 : gw - 1;
  const int y1 = y0 + 1 < gh ? y0 + 1 : gh - 1;

  const uint32_t c00 = glyphTexelInk(bitmap, is2Bit, binarize, y0 * gw + x0);
  const uint32_t c10 = glyphTexelInk(bitmap, is2Bit, binarize, y0 * gw + x1);
  const uint32_t c01 = glyphTexelInk(bitmap, is2Bit, binarize, y1 * gw + x0);
  const uint32_t c11 = glyphTexelInk(bitmap, is2Bit, binarize, y1 * gw + x1);
  // +32768 rounds each lerp instead of truncating: without it an exact 50/50 mix of 0 and 255 comes
  // out 127 and falls just under the half-coverage threshold the caller applies.
  const uint32_t top = (c00 * (65536 - fx) + c10 * fx + 32768) >> 16;
  const uint32_t bottom = (c01 * (65536 - fx) + c11 * fx + 32768) >> 16;
  return static_cast<uint8_t>((top * (65536 - fy) + bottom * fy + 32768) >> 16);
}

// Mean ink over the block of source texels [x0, x1) x [y0, y1) that one destination pixel covers
// when a glyph is drawn smaller. A point sample takes one texel of that block and drops the rest,
// so a one-texel stroke of a hanzi falls between samples and the character loses a line.
static inline uint8_t averageGlyphInk(const uint8_t* bitmap, const bool is2Bit, const bool binarize, const int gw,
                                      const int x0, const int y0, const int x1, const int y1) {
  uint32_t sum = 0;
  for (int y = y0; y < y1; ++y) {
    for (int x = x0; x < x1; ++x) sum += glyphTexelInk(bitmap, is2Bit, binarize, y * gw + x);
  }
  const int count = (x1 - x0) * (y1 - y0);
  return count > 0 ? static_cast<uint8_t>(sum / static_cast<uint32_t>(count)) : 0;
}

// Word Lookup needs a few larger sizes, but the built-in small font is the only one that has
// the desired CJK fallback. Scale its bitmap directly instead of adding another font family.
// Rotation turns the scaled grid the way renderCharImpl turns the unscaled one.
template <TextRotation Rotation = TextRotation::None>
static void renderCharAtScale(const GfxRenderer& renderer, const GfxRenderer::RenderMode requestedMode,
                              const EpdFontFamily& fontFamily, const uint32_t cp, const int cursorX, const int cursorY,
                              const bool pixelState, const EpdFontFamily::Style style, const uint16_t scale) {
  // Absolute gray planes replace the whole frame, so text draws solid in both, as in renderCharImpl.
  const auto renderMode = renderer.grayPlanesAreAbsolute() ? GfxRenderer::BW : requestedMode;
  const EpdGlyph* glyph = fontFamily.getGlyph(cp, style);
  if (!glyph) return;
  const EpdFontData* fontData = fontFamily.getDataForGlyph(cp, style);
  const uint8_t* bitmap = renderer.getGlyphBitmap(fontData, glyph);
  if (!bitmap || glyph->width == 0 || glyph->height == 0) return;

  const int width = scalePositive(glyph->width, scale);
  const int height = scalePositive(glyph->height, scale);
  const int left = scaleSigned(glyph->left, scale);
  const int top = scaleSigned(glyph->top, scale);
  // dstX/dstY index the scaled glyph grid; plot() maps them to the screen for the rotation.
  int outerBase;
  int innerBase;
  if constexpr (Rotation == TextRotation::Rotated90CW) {
    // cursorX is the line's top: the glyph's own font places it, as in renderCharImpl.
    outerBase = cursorX + scaleSigned(fontData->ascender, scale) - top;  // screenX = outerBase + dstY
    innerBase = cursorY - left;                                          // screenY = innerBase - dstX
    if (!renderer.glyphIntersectsStrip(outerBase, innerBase - (width - 1), outerBase + height - 1, innerBase)) return;
  } else if constexpr (Rotation == TextRotation::Rotated90CCW) {
    outerBase = cursorX + top;   // screenX = outerBase - dstY
    innerBase = cursorY + left;  // screenY = innerBase + dstX
    if (!renderer.glyphIntersectsStrip(outerBase - (height - 1), innerBase, outerBase, innerBase + width - 1)) return;
  } else {
    outerBase = cursorY - top;   // screenY = outerBase + dstY
    innerBase = cursorX + left;  // screenX = innerBase + dstX
    if (!renderer.glyphIntersectsStrip(innerBase, outerBase, innerBase + width - 1, outerBase + height - 1)) return;
  }
  const auto plot = [&](const int dstX, const int dstY, const bool state) {
    if constexpr (Rotation == TextRotation::Rotated90CW) {
      renderer.drawPixel(outerBase + dstY, innerBase - dstX, state);
    } else if constexpr (Rotation == TextRotation::Rotated90CCW) {
      renderer.drawPixel(outerBase - dstY, innerBase + dstX, state);
    } else {
      renderer.drawPixel(innerBase + dstX, outerBase + dstY, state);
    }
  };

  // Enlarging interpolates between texels; shrinking averages the texels a destination pixel
  // covers. At 1:1 drawTextScaled() has already returned above.
  const bool interpolate = scale > 256;
  // Guarded by interpolate: scale is caller-supplied and drawTextScaled does not reject 0, which
  // would divide by zero here even though the loops below would not run.
  const int32_t stepFP = interpolate ? (256 << 16) / scale : 0;  // source texels per dst pixel, 16.16

  // A 2-bit glyph's lightest level is the outline's antialias fringe. Reading it as solid ink
  // (what binarize does) is right at text size, where a whole thin stroke can be drawn at that
  // level and treating it as partial coverage would erase the stroke. From 2x up every stroke is
  // several pixels wide and that trade reverses: promoting the fringe to solid fattens the letter
  // by a source texel all round, which rounds off corners and closes up counters -- an enlarged
  // initial goes blobby. Read the real coverage there so the half-coverage threshold below lands
  // on the outline instead of outside it.
  const bool crispEnlarge = fontData->is2Bit && scale >= 2 * 256;

  for (int dstY = 0; dstY < height; ++dstY) {
    // Destination pixel CENTRE mapped back into the source, less the half texel that puts texel
    // centres on integers. Off-by-a-half here shifts every glyph a subpixel and thickens one side.
    // Each branch divides only for the coordinate it uses; the other value is never read.
    const int32_t syFP = interpolate ? ((2 * dstY + 1) * stepFP) / 2 - 32768 : 0;
    const int srcY = interpolate ? 0 : std::min<int>(glyph->height - 1, (dstY * 256) / scale);
    const int srcYEnd = interpolate ? 0 : std::clamp<int>(((dstY + 1) * 256) / scale, srcY + 1, glyph->height);
    for (int dstX = 0; dstX < width; ++dstX) {
      // The BW pass reads the glyph as a solid shape; the grayscale passes need the real tones.
      const bool binarize = renderMode == GfxRenderer::BW && !crispEnlarge;
      uint8_t ink;
      if (interpolate) {
        const int32_t sxFP = ((2 * dstX + 1) * stepFP) / 2 - 32768;
        ink = sampleGlyphInk(bitmap, fontData->is2Bit, binarize, glyph->width, glyph->height, sxFP, syFP);
      } else {
        const int srcX = std::min<int>(glyph->width - 1, (dstX * 256) / scale);
        const int srcXEnd = std::clamp<int>(((dstX + 1) * 256) / scale, srcX + 1, glyph->width);
        ink = averageGlyphInk(bitmap, fontData->is2Bit, binarize, glyph->width, srcX, srcY, srcXEnd, srcYEnd);
      }
      if (renderMode == GfxRenderer::BW) {
        // Half coverage or more takes the pixel. The panel has one bit here, so this cannot be a
        // soft edge -- but the edge now lands where the outline is rather than where the source
        // grid happened to fall, which is what removes the staircase.
        //
        // ink is binarized here, so this is coverage of the shape the old renderer drew, and a
        // point sample is 0 or 255 either way -- an unenlarged glyph renders exactly as before.
        // Shrunk: a third of the block. A stroke one texel wide fills half of a two-texel block
        // and a third of a three-texel one, and it must survive both.
        const bool inked = interpolate ? ink >= 128 : ink >= 80;
        if (inked) plot(dstX, dstY, pixelState);
        continue;
      }
      if (!fontData->is2Bit) {
        // A 1-bit glyph has no tones to separate into planes: it draws in every pass, as before.
        if (ink >= 128) plot(dstX, dstY, pixelState);
        continue;
      }
      // Back to the 4 levels the planes encode. Round-trips exactly for a point sample (85 per
      // level), so only enlarged glyphs see the interpolated tones.
      const uint8_t raw = static_cast<uint8_t>((ink * 3 + 127) / 255);
      const uint8_t bmpVal = 3 - raw;
      if (renderMode == GfxRenderer::GRAYSCALE_MSB && (bmpVal == 1 || bmpVal == 2)) {
        plot(dstX, dstY, false);
      } else if (renderMode == GfxRenderer::GRAYSCALE_LSB && bmpVal == 1) {
        plot(dstX, dstY, false);
      }
    }
  }
}

// Draws one glyph of a word set at `scale`. A vector font's own glyph comes from a copy of the
// font rasterized at that size, at the same pen position, so it stays sharp; everything else
// (bitmap fonts, glyphs borrowed from a fallback, SUP/SUB) is the scaled bitmap.
template <TextRotation Rotation = TextRotation::None>
static void drawGlyphAtScale(const GfxRenderer& renderer, const GfxRenderer::RenderMode renderMode, const int fontId,
                             const EpdFontFamily& font, const uint32_t cp, const int cursorX, const int cursorY,
                             const bool black, const EpdFontFamily::Style style, const uint16_t scale) {
#if CROSSPOINT_VECTOR_FONTS
  const bool supSub = (style & (EpdFontFamily::SUP | EpdFontFamily::SUB)) != 0;
  if (scale != 256 && !supSub && font.getDataForGlyph(cp, style) == font.getData(style)) {
    if (TtfEpdFont* sized = renderer.sizedVectorFace(fontId, scale)) {
      const EpdFontFamily sharp = sized->family();
      renderCharImpl<Rotation>(renderer, renderMode, sharp, cp, cursorX, cursorY, black, style);
      return;
    }
  }
#else
  (void)fontId;
#endif
  renderCharAtScale<Rotation>(renderer, renderMode, font, cp, cursorX, cursorY, black, style, scale);
}

// IMPORTANT: This function is in critical rendering path and is called for every pixel. Please keep it as simple and
// efficient as possible.
void GfxRenderer::drawPixel(const int x, const int y, const bool state) const {
  if (x < clipLeft_ || y < clipTop_ || x >= clipRight_ || y >= clipBottom_) return;
  int phyX = 0;
  int phyY = 0;

  // Note: this call should be inlined for better performance
  rotateCoordinates(orientation, x, y, &phyX, &phyY, panelWidth, panelHeight);

  // Bounds checking against runtime panel dimensions. Silently CLIP out-of-range pixels --
  // this is normal for content larger than the panel (e.g. an XTC page authored for a wider
  // device). Logging here was per-pixel on the hot path: an oversized page produced tens of
  // thousands of LOG_ERR lines per render, and the serial I/O made page turns crawl.
  if (phyX < 0 || phyX >= panelWidth || phyY < 0 || phyY >= panelHeight) {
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

bool GfxRenderer::readPixel(const int x, const int y) const {
  if (_stripActive) return false;
  int phyX = 0;
  int phyY = 0;
  rotateCoordinates(orientation, x, y, &phyX, &phyY, panelWidth, panelHeight);
  if (phyX < 0 || phyX >= panelWidth || phyY < 0 || phyY >= panelHeight) return false;
  const uint8_t byte = frameBuffer[static_cast<uint32_t>(phyY) * panelWidthBytes + (phyX / 8)];
  return ((byte >> (7 - (phyX % 8))) & 1) == 0;  // a cleared bit is ink, as drawPixel writes it
}

int GfxRenderer::getTextWidth(const int fontId, const char* text, const EpdFontFamily::Style style,
                              const BidiUtils::BidiBaseDir baseDir, const int8_t letterSpacing) const {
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
  const VisualText visualText = resolveVisualText(text, visual, baseDir, fontMap, resolvedFontId, style);
  const char* renderedText = visualText.text;

  if (const FallbackScale redirected = redirectScale(fontId, resolvedFontId); !redirected.identity()) {
    return layoutTextScaled(resolvedFontId, 0, 0, renderedText, redirected.cjk, redirected.nonCjk, /*draw=*/false, true,
                            style, letterSpacing, visualText.shaped);
  }
  if (const FaceScale face = faceScaleFor(resolvedFontId); !face.identity()) {
    return layoutTextScaled(resolvedFontId, 0, 0, renderedText, face.own, face.fallback, /*draw=*/false, true, style,
                            letterSpacing, visualText.shaped);
  }

  // Redirected SD fallback or a custom UI font: batch-load before either advance-based or bounds-based measurement.
  if (resolvedFontId != fontId || fontIt->second.hasGlyphFallback())
    ensureSdGlyphsResident(resolvedFontId, renderedText, style, true);
  if (fontIt->second.getFallback() || letterSpacing != 0) {
    return getTextAdvanceX(fontId, renderedText, style, letterSpacing);
  }
  int w = 0, h = 0;
  fontIt->second.getTextDimensions(renderedText, &w, &h, style);
  return w;
}

int GfxRenderer::getTextWidthScaled(const int fontId, const char* text, const uint16_t scale,
                                    const EpdFontFamily::Style style, const BidiUtils::BidiBaseDir baseDir,
                                    const int8_t letterSpacing) const {
  if (scale == 256) return getTextWidth(fontId, text, style, baseDir, letterSpacing);
  if (text == nullptr || *text == '\0') return 0;
  // The same walk drawTextScaled() draws with, measuring only, so the two cannot disagree.
  const int resolvedFontId = resolveTextFontId(fontId, text, style);
  const FallbackScale redirected = redirectScale(fontId, resolvedFontId);
  const FaceScale face = resolvedFontId == fontId ? faceScaleFor(fontId) : FaceScale{};
  const auto compose = [scale](const uint32_t other) {
    return static_cast<uint16_t>((static_cast<uint32_t>(scale) * other) >> 8);
  };
  std::string visual;
  const VisualText visualText = resolveVisualText(text, visual, baseDir, fontMap, resolvedFontId, style);
  return layoutTextScaled(resolvedFontId, 0, 0, visualText.text, compose(redirected.cjk * face.own >> 8),
                          compose(redirected.nonCjk * face.fallback >> 8), /*draw=*/false, true, style, letterSpacing,
                          visualText.shaped);
}

void GfxRenderer::drawCenteredText(const int fontId, const int y, const char* text, const bool black,
                                   const EpdFontFamily::Style style, const BidiUtils::BidiBaseDir baseDir) const {
  const int x = (getScreenWidth() - getTextWidth(fontId, text, style, baseDir)) / 2;
  drawText(fontId, x, y, text, black, style, baseDir);
}

void GfxRenderer::drawText(const int fontId, const int x, const int y, const char* text, const bool black,
                           const EpdFontFamily::Style style, const BidiUtils::BidiBaseDir baseDir,
                           const int8_t letterSpacing) const {
  // cannot draw a NULL / empty string
  if (text == nullptr || *text == '\0') {
    return;
  }

  // Route non-Latin strings to the fallback font when the requested font
  // lacks the glyphs (e.g. Chinese book titles drawn with a Latin UI font).
  const int resolvedFontId = resolveTextFontId(fontId, text, style);
  if (const FallbackScale redirected = redirectScale(fontId, resolvedFontId); !redirected.identity()) {
    // A fallback of another size, drawn at the requested font's: its scaled line box centred in
    // the one the caller laid out for.
    const int top = y + (getLineHeight(fontId) - scalePositive(getLineHeight(resolvedFontId), redirected.cjk)) / 2;
    std::string visual;
    const VisualText visualText = resolveVisualText(text, visual, baseDir, fontMap, resolvedFontId, style);
    layoutTextScaled(resolvedFontId, x, top, visualText.text, redirected.cjk, redirected.nonCjk, /*draw=*/true, black,
                     style, letterSpacing, visualText.shaped);
    return;
  }
  if (const FaceScale face = faceScaleFor(resolvedFontId); !face.identity()) {
    std::string visual;
    const VisualText visualText = resolveVisualText(text, visual, baseDir, fontMap, resolvedFontId, style);
    layoutTextScaled(resolvedFontId, x, y, visualText.text, face.own, face.fallback, /*draw=*/true, black, style,
                     letterSpacing, visualText.shaped);
    return;
  }

  std::string visual;
  const VisualText visualText = resolveVisualText(text, visual, baseDir, fontMap, resolvedFontId, style);
  drawVisualText(fontId, resolvedFontId, x, y, visualText.text, visualText.shaped, black, style, letterSpacing);
}

void GfxRenderer::drawText(const int fontId, const int x, const int y, const LaidOutText& text, const bool black,
                           const EpdFontFamily::Style style, const BidiUtils::BidiBaseDir baseDir,
                           const int8_t tracking) const {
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

  if (fontCacheManager_ && fontCacheManager_->isScanning()) {
    fontCacheManager_->recordText(renderedText, resolvedFontId, style);
    return;
  }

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
      const EpdGlyph* combiningGlyph = font.getGlyph(cp, style);
      if (!combiningGlyph) continue;
      const auto anchor = combiningMark::anchorFor(cp);
      const int raiseBy =
          combiningMark::raiseAboveBase(anchor, combiningGlyph->top, combiningGlyph->height, lastBaseTop);
      const int combiningX = combiningMark::anchorOver(anchor, lastBaseX, lastBaseLeft, lastBaseWidth,
                                                       combiningGlyph->left, combiningGlyph->width);
      renderCharImpl<TextRotation::None>(*this, renderMode, font, cp, combiningX, yPos - raiseBy, black, style);
      continue;
    }

    if (!isShapedGlyph) cp = font.applyLigatures(cp, textCursor, style);

    // Differential rounding: snap (previous advance + current kern) as one unit so
    // identical character pairs always produce the same pixel step regardless of
    // where they fall on the line.
    if (prevCp != 0) {
      const auto kernFP = kernUnlessShaped(font, prevCp, cp, style, shapedText);  // 4.4 fixed-point kern
      const int step = fp4::toPixel(prevAdvanceFP + kernFP);
      // Glyphs of a shaped run sit where the shaper put them: no letter spacing between them.
      const bool insideShapedRun = shapedText && shaping::isGlyphToken(prevCp) && shaping::isGlyphToken(cp);
      lastBaseX += insideShapedRun ? step : textAdvance::withLetterSpacing(step, 1, tracking);
    }

    EpdGlyph solidFallback;
    const EpdGlyph* glyph = font.getGlyphMetrics(cp, solidFallback, style);

    lastBaseLeft = glyph ? glyph->left : 0;
    lastBaseWidth = glyph ? glyph->width : 0;
    lastBaseTop = glyph ? glyph->top : 0;
    prevAdvanceFP = shaped.advanceOr(glyph ? glyph->advanceX : 0);  // 12.4 fixed-point
    int dx = shaped.dx;
    int dy = shaped.dy;
    shaped.reset();

    const bool isSupSub = (style & (EpdFontFamily::SUP | EpdFontFamily::SUB)) != 0;
    if (isSupSub) {
      // Halve the advance so the cursor advances by the same amount the scaled glyph
      // actually occupies, keeping spacing correct without needing a separate smaller font.
      prevAdvanceFP = (prevAdvanceFP + 1) / 2;
      dx /= 2;
      dy /= 2;
    }

    if (isSupSub) {
      // yPos already carries the vertical offset applied by TextBlock::render().
      renderCharScaled(*this, renderMode, font, cp, lastBaseX + dx, yPos + dy, black, style);
    } else {
      renderCharImpl<TextRotation::None>(*this, renderMode, font, cp, lastBaseX + dx, yPos + dy, black, style);
    }
    prevCp = cp;
  }
}

void GfxRenderer::drawTextScaled(const int fontId, const int x, const int y, const char* text, const uint16_t scale,
                                 const bool black, const EpdFontFamily::Style style,
                                 const BidiUtils::BidiBaseDir baseDir, const int8_t letterSpacing) const {
  if (scale == 256) {
    drawText(fontId, x, y, text, black, style, baseDir, letterSpacing);
    return;
  }
  if (text == nullptr || *text == '\0') return;

  const int resolvedFontId = resolveTextFontId(fontId, text, style);
  // Both scales apply: the caller's, and the one that brings a fallback to this font's size.
  const FallbackScale redirected = redirectScale(fontId, resolvedFontId);
  const auto compose = [scale](const uint16_t other) {
    return static_cast<uint16_t>((static_cast<uint32_t>(scale) * other) >> 8);
  };
  const FaceScale face = resolvedFontId == fontId ? faceScaleFor(fontId) : FaceScale{};
  std::string visual;
  const VisualText visualText = resolveVisualText(text, visual, baseDir, fontMap, resolvedFontId, style);
  layoutTextScaled(resolvedFontId, x, y, visualText.text, compose(redirected.cjk * face.own >> 8),
                   compose(redirected.nonCjk * face.fallback >> 8), /*draw=*/true, black, style, letterSpacing,
                   visualText.shaped);
}

namespace {
// The scale a FaceScale font with sizeFallbacks draws one glyph at. Its own glyphs take `own`. Anything else -- the
// family's fallback cut, or a global fallback such as an SD font at the reader's size -- takes
// `fallback`, which is set for the family's fallback cut, corrected to the font the glyph really
// comes from -- by em for full-width scripts, by line height otherwise: a 16pt SD glyph in an 8pt
// row must end up 8pt too, not 2/3 of 16.
struct FaceGlyphScale {
  const EpdFontData* ownData;
  int fallbackAdvanceY;  // the family's fallback cut, 0 without one
  int fallbackEm;        // its full-width advance (12.4 fixed point), 0 when unknown

  FaceGlyphScale(const EpdFontFamily& font, const EpdFontFamily::Style style)
      : ownData(font.getData(style)), fallbackAdvanceY(0), fallbackEm(0) {
    if (const EpdFontFamily* fallback = font.getFallback()) {
      fallbackAdvanceY = fallback->getData(style)->advanceY;
      if (const EpdGlyph* one = fallback->getGlyph(0x4E00, style)) fallbackEm = one->advanceX;  // 一
    }
  }

  // Full-width scripts, whose advance is the font's em in every face: CJK symbols and kana,
  // ideographs and their extensions, compatibility ideographs and full-width forms.
  static bool fullWidth(const uint32_t cp) {
    return (cp >= 0x3000 && cp <= 0x9FFF) || (cp >= 0xF900 && cp <= 0xFAFF) || (cp >= 0xFF01 && cp <= 0xFF60) ||
           (cp >= 0x20000 && cp <= 0x3FFFF);
  }

  uint16_t at(const EpdFontFamily& font, const uint32_t cp, const EpdFontFamily::Style style, const uint16_t own,
              const uint16_t fallback) const {
    const EpdFontData* source = font.getDataForGlyph(cp, style);
    if (source == nullptr || source == ownData) return own;
    // Matching ems is what makes 西 from one font and 游 from another the same size; line
    // heights carry each font's own leading and do not.
    if (fallbackEm > 0 && fullWidth(cp)) {
      const EpdGlyph* glyph = font.getGlyph(cp, style);
      if (glyph && glyph->advanceX > 0) {
        return static_cast<uint16_t>(static_cast<uint32_t>(fallback) * fallbackEm / glyph->advanceX);
      }
    }
    if (fallbackAdvanceY <= 0 || source->advanceY <= 0) return fallback;
    return static_cast<uint16_t>(static_cast<uint32_t>(fallback) * fallbackAdvanceY / source->advanceY);
  }
};

// The em of the font's own glyphs (its 一), 0 when it borrows 一 too.
int32_t ownFullWidthEm(const EpdFontFamily& font, const EpdFontFamily::Style style) {
  if (font.getDataForGlyph(0x4E00, style) != font.getData(style)) return 0;
  const EpdGlyph* one = font.getGlyph(0x4E00, style);
  return one ? one->advanceX : 0;
}
}  // namespace

int GfxRenderer::layoutTextScaled(const int resolvedFontId, const int x, const int y, const char* renderedText,
                                  const uint16_t scale, const uint16_t nonCjkScale, const bool draw, const bool black,
                                  const EpdFontFamily::Style style, const int8_t letterSpacing,
                                  const bool shapedText) const {
  if (draw && fontCacheManager_ && fontCacheManager_->isScanning()) {
    fontCacheManager_->recordText(renderedText, resolvedFontId, style);
    return 0;
  }

  // An SD font keeps only what the page needed in RAM: batch-load this string's glyphs, as
  // drawText() does for a redirected string, or the loop below reads bitmaps that are not there.
  // A measurement whose advances are all in the advance table needs no glyphs.
  const auto sdIt = sdCardFonts_.find(resolvedFontId);
  SdCardFont* const sdFont = sdIt != sdCardFonts_.end() ? sdIt->second : nullptr;
  const uint8_t sdStyle = sdFont ? resolveSdCardStyle(*sdFont, style) : 0;
  const bool advancesOnly = !draw && !shapedText && sdFont && sdAdvancesCover(*sdFont, renderedText, sdStyle);
  if (sdFont && !advancesOnly) ensureSdGlyphsResident(resolvedFontId, renderedText, style, !draw);

  const auto fontIt = fontMap.find(resolvedFontId);
  if (fontIt == fontMap.end()) {
    LOG_ERR("GFX", "Font %d not found", resolvedFontId);
    return 0;
  }
  const auto& font = fontIt->second;
  const int yPos = y + scaleSigned(rawFontAscender(resolvedFontId), scale);
  // A FaceScale font scales each glyph by where it comes from (FaceGlyphScale).
  const bool faceScaled = faceScaleFor(resolvedFontId).sizeFallbacks;
  const FaceGlyphScale faceGlyph(font, style);
  // A scaled font (an SD font lent to a UI size) that lacks a CJK glyph gets it from another font
  // (the built-in jōyō subset, a companion) of a different size: draw that glyph at the em the
  // font's own glyphs have, not at the font's scale. The em is the font's own 一.
  const EpdFontData* ownData = font.getData(style);
  const int32_t ownEm =
      !faceScaled && (scale != 256 || faceScaleFor(resolvedFontId).matchOwnEm) ? ownFullWidthEm(font, style) : 0;
  int lastBaseX = x;
  int lastBaseLeft = 0;
  int lastBaseWidth = 0;
  int lastBaseTop = 0;
  int32_t prevAdvanceFP = 0;
  uint16_t prevScale = scale;
  // The pen is kept in 1/256 px and each advance enters it at its own glyph's scale, so it ends
  // at exactly the value this same walk reports as the width. Rounding each glyph's advance to a
  // pixel instead lets the errors add up: a long word drawn that way is several pixels wider than
  // it was measured, and overlaps the next word once scaled text goes through paragraph layout.
  int32_t pen256 = 0;
  const char* textCursor = renderedText;
  uint32_t cp;
  uint32_t prevCp = 0;
  shaping::PendingGlyph shaped;
  while ((cp = utf8NextCodepoint(reinterpret_cast<const uint8_t**>(&textCursor)))) {
    if (shapedText && shaped.consume(cp)) continue;
    const bool isShapedGlyph = shapedText && shaping::isGlyphToken(cp);
    if (!isShapedGlyph && (utf8IsCombiningMark(cp) || BidiUtils::isTransparentMark(cp))) {
      if (!draw) continue;
      const EpdGlyph* combiningGlyph = font.getGlyph(cp, style);
      if (!combiningGlyph) continue;
      const auto anchor = combiningMark::anchorFor(cp);
      const int raiseBy =
          combiningMark::raiseAboveBase(anchor, combiningGlyph->top, combiningGlyph->height, lastBaseTop);
      const int combiningX = combiningMark::anchorOver(
          anchor, lastBaseX, scaleSigned(lastBaseLeft, prevScale), scaleSigned(lastBaseWidth, prevScale),
          scaleSigned(combiningGlyph->left, prevScale), scaleSigned(combiningGlyph->width, prevScale));
      renderCharAtScale(*this, renderMode, font, cp, combiningX, yPos - scaleSigned(raiseBy, prevScale), black, style,
                        prevScale);
      continue;
    }

    if (!isShapedGlyph) cp = font.applyLigatures(cp, textCursor, style);
    if (prevCp != 0) {
      const auto kernFP = kernUnlessShaped(font, prevCp, cp, style, shapedText);
      const int step = fp4::toPixel(prevAdvanceFP + kernFP);
      // Glyphs of a shaped run sit where the shaper put them: no letter spacing between them.
      const bool insideShapedRun = shapedText && shaping::isGlyphToken(prevCp) && shaping::isGlyphToken(cp);
      pen256 += (insideShapedRun ? step : textAdvance::withLetterSpacing(step, 1, letterSpacing)) * prevScale;
      lastBaseX = x + static_cast<int>((pen256 + 128) / 256);
    }

    // Measure only: no glyph is read, so the combining-mark fields below stay zero. A character
    // drawn from the fallback family keeps that glyph's own advance.
    const uint16_t tableAdvance =
        advancesOnly && !font.drawsFromFallback(cp, style) ? sdFont->getAdvance(cp, sdStyle) : 0;
    const EpdGlyph* glyph = tableAdvance != 0 ? nullptr : font.getGlyph(cp, style);
    lastBaseLeft = glyph ? glyph->left : 0;
    lastBaseWidth = glyph ? glyph->width : 0;
    lastBaseTop = glyph ? glyph->top : 0;
    // A shaped glyph carries its own advance and offset.
    prevAdvanceFP = shaped.advanceOr(tableAdvance != 0 ? tableAdvance : glyph ? glyph->advanceX : 0);
    int shapedDx = shaped.dx;
    int shapedDy = shaped.dy;
    shaped.reset();
    const bool isSupSub = (style & (EpdFontFamily::SUP | EpdFontFamily::SUB)) != 0;
    if (isSupSub) {
      prevAdvanceFP = (prevAdvanceFP + 1) / 2;
      shapedDx /= 2;
      shapedDy /= 2;
    }
    // What the font borrows from its fallback family (a companion's built-in Latin) is that
    // family's size, not the font's: it takes its own scale.
    if (faceScaled) {
      prevScale = faceGlyph.at(font, cp, style, scale, nonCjkScale);
    } else if (nonCjkScale != scale && font.drawsFromFallback(cp, style)) {
      prevScale = nonCjkScale;
    } else if (ownEm > 0 && glyph && glyph->advanceX > 0 && FaceGlyphScale::fullWidth(cp) &&
               font.getDataForGlyph(cp, style) != ownData) {
      prevScale = static_cast<uint16_t>(static_cast<uint32_t>(scale) * ownEm / glyph->advanceX);
    } else {
      prevScale = scale;
    }
    if (draw) {
      drawGlyphAtScale(*this, renderMode, resolvedFontId, font, cp, lastBaseX + scaleSigned(shapedDx, prevScale),
                       yPos + scaleSigned(shapedDy, prevScale), black, style, prevScale);
    }
    prevCp = cp;
  }
  pen256 += fp4::toPixel(prevAdvanceFP) * prevScale;  // final glyph's advance
  return std::max(0, static_cast<int>((pen256 + 128) / 256));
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
  for (int i = 0; i < lineWidth; i++) {
    drawLine(x1, y1 + i, x2, y2 + i, state);
  }
}

void GfxRenderer::drawRect(const int x, const int y, const int width, const int height, const bool state) const {
  drawLine(x, y, x + width - 1, y, state);
  drawLine(x + width - 1, y, x + width - 1, y + height - 1, state);
  drawLine(x + width - 1, y + height - 1, x, y + height - 1, state);
  drawLine(x, y, x, y + height - 1, state);
}

// Border is inside the rectangle
void GfxRenderer::drawRect(const int x, const int y, const int width, const int height, const int lineWidth,
                           const bool state) const {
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
};

// Border is inside the rectangle, rounded corners
void GfxRenderer::drawRoundedRect(const int x, const int y, const int width, const int height, const int lineWidth,
                                  const int cornerRadius, bool state) const {
  drawRoundedRect(x, y, width, height, lineWidth, cornerRadius, true, true, true, true, state);
}

// Border is inside the rectangle, rounded corners
void GfxRenderer::drawRoundedRect(const int x, const int y, const int width, const int height, const int lineWidth,
                                  const int cornerRadius, bool roundTopLeft, bool roundTopRight, bool roundBottomLeft,
                                  bool roundBottomRight, bool state) const {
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

void GfxRenderer::fillRect(const int x, const int y, const int width, const int height, const bool state) const {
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
}

template <>
void GfxRenderer::drawPixelDither<Color::DarkGray>(const int x, const int y) const {
  drawPixel(x, y, (x + y) % 2 == 0);  // TODO: maybe find a better pattern?
}

void GfxRenderer::fillRectDither(const int x, const int y, const int width, const int height, Color color,
                                 const DitherMode mode) const {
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

void GfxRenderer::maskRoundedRectOutsideCorners(const int x, const int y, const int width, const int height,
                                                const int radius, const Color color) const {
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
}

void GfxRenderer::fillRoundedRect(const int x, const int y, const int width, const int height, const int cornerRadius,
                                  const Color color) const {
  fillRoundedRect(x, y, width, height, cornerRadius, true, true, true, true, color);
}

void GfxRenderer::fillRoundedRect(const int x, const int y, const int width, const int height, const int cornerRadius,
                                  bool roundTopLeft, bool roundTopRight, bool roundBottomLeft, bool roundBottomRight,
                                  const Color color) const {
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

void GfxRenderer::drawIcon(const uint8_t bitmap[], const int x, const int y, const int size) const {
  // Plot the icon pixel-by-pixel through drawPixel (which applies the orientation
  // transform) instead of the byte-aligned framebuffer blit. The blit snaps the
  // icon's position to 8px (one byte) along the rotated axis, which prevents it
  // from aligning with adjacent text; per-pixel plotting is pixel-precise.
  // Icons are square and 1bpp (MSB-first, bit==0 = ink). The (size-1-row, col)
  // mapping reproduces the Portrait orientation the blit produced; drawIcon is
  // only called by the UI themes, which all render in forced Portrait.
  const int rowBytes = (size + 7) / 8;
  for (int row = 0; row < size; row++) {
    for (int col = 0; col < size; col++) {
      const uint8_t byte = bitmap[row * rowBytes + (col >> 3)];
      const bool ink = ((byte >> (7 - (col & 7))) & 1) == 0;
      if (ink) {
        drawPixel(x + (size - 1 - row), y + col, true);
      }
    }
  }
}

bool GfxRenderer::drawBitmap(const Bitmap& bitmap, const int x, const int y, const int maxWidth, const int maxHeight,
                             const float cropX, const float cropY, const bool allowUpscale,
                             const bool whiteAsTransparent, const bool ditherGrays) const {
  // Deliberately skipped, not failed: a caller that treats false as a render error would show
  // an error screen for a background font scan that finishes on its own.
  if (fontCacheManager_ && fontCacheManager_->isScanning()) return true;
  // For 1-bit bitmaps, use optimized 1-bit rendering path (no crop support for 1-bit)
  if (bitmap.is1Bit() && cropX == 0.0f && cropY == 0.0f) {
    return drawBitmap1Bit(bitmap, x, y, maxWidth, maxHeight, allowUpscale);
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

  // Downscale only. The pixel loops below walk the SOURCE and map each pixel to a destination
  // position, so a scale > 1 leaves whole destination rows and columns unwritten -- a white
  // cross-hatch over the image (device photo, manga cover). Callers that need a small source to
  // fill a bigger box go through the uncropped 1-bit path, which upscales properly, or have the
  // thumbnail generated at the right size in the first place.
  if (hasTargetBounds && fitScale < 1.0f) {
    scale = fitScale;
    isScaled = true;
  }
  LOG_DBG("GFX", "Scaling by %f - %s", scale, isScaled ? "scaled" : "not scaled");

  // ESP32-C3 has no FPU -- a float multiply+floor per PIXEL is two soft-float library calls,
  // which dominated cover drawing in profiling. 16.16 fixed point gives identical results for
  // screen-scale values (arithmetic >>16 floors, matching std::floor for the negative
  // pre-crop rows too).
  const int32_t scaleFP = static_cast<int32_t>(scale * 65536.0f);

  // One SD transaction instead of one per row; false = fall back to row-wise reads.
  bitmap.preload();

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
      screenY = (screenY * scaleFP) >> 16;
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
        screenX = (screenX * scaleFP) >> 16;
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
        // Bayer 2x2 thresholds in eighths: dark gray (1) is 3/4 black, light gray (2) 1/4 black.
        static constexpr uint8_t BAYER_EIGHTHS[4] = {1, 5, 7, 3};
        if (!ditherGrays || val * 8 < BAYER_EIGHTHS[(screenY & 1) * 2 + (screenX & 1)] * 3) {
          drawPixel(screenX, screenY);
        }
      } else if (renderMode == GRAYSCALE_LSB || renderMode == GRAYSCALE_MSB) {
        const auto pixel = grayPlanePixel(val, renderMode == GRAYSCALE_MSB, absoluteGrayPlanes);
        if (pixel.write) drawPixel(screenX, screenY, pixel.black);
      }
    }
  }

  const int sourceWidth = bitmap.getWidth() - cropPixX * 2;
  const int sourceHeight = bitmap.getHeight() - cropPixY * 2;
  const int renderedWidth = isScaled ? static_cast<int>(std::floor((sourceWidth - 1) * scale)) + 1 : sourceWidth;
  const int renderedHeight = isScaled ? static_cast<int>(std::floor((sourceHeight - 1) * scale)) + 1 : sourceHeight;
  preserveImagePolarity(x, y, renderedWidth, renderedHeight);
  return true;
}

bool GfxRenderer::drawBitmap1Bit(const Bitmap& bitmap, const int x, const int y, const int maxWidth,
                                 const int maxHeight, const bool allowUpscale) const {
  const int srcW = bitmap.getWidth();
  const int srcH = bitmap.getHeight();
  if (srcW <= 0 || srcH <= 0) return false;

  // Fit within the target box preserving aspect. Shrink-to-fit is unconditional (covers, sleep
  // screens); growing past 1:1 happens only when the caller opts in (manga panel zoom passes
  // allowUpscale so a small mono crop fills the screen). Without the opt-in, scale is clamped to
  // <= 1.0f exactly as before, so every existing caller is byte-for-byte unchanged.
  float scale = 1.0f;
  bool hasBounds = false;
  if (maxWidth > 0) {
    scale = static_cast<float>(maxWidth) / static_cast<float>(srcW);
    hasBounds = true;
  }
  if (maxHeight > 0) {
    const float heightScale = static_cast<float>(maxHeight) / static_cast<float>(srcH);
    scale = hasBounds ? std::min(scale, heightScale) : heightScale;
    hasBounds = true;
  }
  if (!hasBounds) scale = 1.0f;
  if (scale > 1.0f && !allowUpscale) scale = 1.0f;

  const bool upscale = scale > 1.0f;
  const bool isScaled = scale != 1.0f;

  // Same fixed-point + preload treatment as drawBitmap() -- no FPU, so per-pixel float math
  // and per-row SD reads dominated this path too.
  const int32_t scaleFP = static_cast<int32_t>(scale * 65536.0f);
  bitmap.preload();

  // For 1-bit BMP, output is still 2-bit packed (for consistency with readNextRow)
  const int outputRowSize = (srcW + 3) / 4;
  const auto rowBytesSize = static_cast<size_t>(bitmap.getRowBytes());
  // Both row buffers in one block: separate allocations here fragmented the heap the
  // decoders draw from next.
  auto rowScratch = makeUniqueNoThrow<uint8_t[]>(static_cast<size_t>(outputRowSize) + rowBytesSize);
  if (!rowScratch) {
    LOG_ERR("GFX", "!! Failed to allocate 1-bit BMP row buffers");

    return false;
  }

  auto* outputRow = rowScratch.get();
  auto* rowBytes = rowScratch.get() + outputRowSize;

  const int screenW = getScreenWidth();
  const int screenH = getScreenHeight();

  for (int bmpY = 0; bmpY < srcH; bmpY++) {
    // Read rows sequentially using readNextRow
    if (bitmap.readNextRow(outputRow, rowBytes) != BmpReaderError::Ok) {
      LOG_ERR("GFX", "Failed to read row %d from 1-bit bitmap", bmpY);

      return false;
    }

    // Calculate screen Y based on whether BMP is top-down or bottom-up
    const int bmpYOffset = bitmap.isTopDown() ? bmpY : srcH - 1 - bmpY;

    if (upscale) {
      // Enlarging: nearest-neighbour leaves gaps, so each source pixel paints the whole
      // destination span it maps to. Spans are computed from adjacent scaled boundaries, so they
      // tile the output exactly -- neighbouring pixels neither overlap nor leave holes. Only black
      // is painted; white source pixels leave the (pre-cleared) background, so no darkest-wins
      // merge is needed at this scale.
      int screenY0 = y + ((bmpYOffset * scaleFP) >> 16);
      int screenY1 = y + (((bmpYOffset + 1) * scaleFP) >> 16);
      if (screenY0 < 0) screenY0 = 0;
      if (screenY1 > screenH) screenY1 = screenH;
      if (screenY1 <= screenY0) continue;

      for (int bmpX = 0; bmpX < srcW; bmpX++) {
        int screenX0 = x + ((bmpX * scaleFP) >> 16);
        if (screenX0 >= screenW) break;  // spans only advance rightward
        const uint8_t val = outputRow[bmpX / 4] >> (6 - ((bmpX * 2) % 8)) & 0x3;
        if (val >= 3) continue;  // white -> leave background
        int screenX1 = x + (((bmpX + 1) * scaleFP) >> 16);
        if (screenX0 < 0) screenX0 = 0;
        if (screenX1 > screenW) screenX1 = screenW;
        for (int sy = screenY0; sy < screenY1; sy++) {
          for (int sx = screenX0; sx < screenX1; sx++) {
            drawPixel(sx, sy, true);
          }
        }
      }
      continue;
    }

    int screenY = y + (isScaled ? ((bmpYOffset * scaleFP) >> 16) : bmpYOffset);
    if (screenY >= screenH) {
      continue;  // Continue reading to keep row counter in sync
    }
    if (screenY < 0) {
      continue;
    }

    for (int bmpX = 0; bmpX < srcW; bmpX++) {
      int screenX = x + (isScaled ? ((bmpX * scaleFP) >> 16) : bmpX);
      if (screenX >= screenW) {
        break;
      }
      if (screenX < 0) {
        continue;
      }

      // Get 2-bit value (result of readNextRow quantization)
      const uint8_t val = outputRow[bmpX / 4] >> (6 - ((bmpX * 2) % 8)) & 0x3;

      // Darkest-wins: if ANY source pixel at this screen position is black,
      // draw it. This preserves thin manga lines during downscale instead of
      // letting white pixels overwrite them via nearest-neighbor.
      if (val < 3) {
        drawPixel(screenX, screenY, true);
      }
    }
  }

  const int renderedWidth =
      isScaled ? static_cast<int>(std::floor((bitmap.getWidth() - 1) * scale)) + 1 : bitmap.getWidth();
  const int renderedHeight =
      isScaled ? static_cast<int>(std::floor((bitmap.getHeight() - 1) * scale)) + 1 : bitmap.getHeight();
  preserveImagePolarity(x, y, renderedWidth, renderedHeight);
  return true;
}

void GfxRenderer::invertRect(const int x, const int y, const int width, const int height) const {
  if (width <= 0 || height <= 0) return;
  if (fontCacheManager_ && fontCacheManager_->isScanning()) return;

  // Same clip -> rotate -> mask pipeline as fillRectImpl, with XOR in place of set/clear.
  const int lx0 = std::max(0, x);
  const int ly0 = std::max(0, y);
  const int lx1 = std::min(getScreenWidth(), x + width);
  const int ly1 = std::min(getScreenHeight(), y + height);
  if (lx0 >= lx1 || ly0 >= ly1) return;

  int paX, paY, pbX, pbY;
  rotateCoordinates(orientation, lx0, ly0, &paX, &paY, panelWidth, panelHeight);
  rotateCoordinates(orientation, lx1 - 1, ly1 - 1, &pbX, &pbY, panelWidth, panelHeight);

  const int phyX0 = std::min(paX, pbX);
  const int phyX1 = std::max(paX, pbX);  // inclusive
  int phyY0 = std::min(paY, pbY);
  int phyY1 = std::max(paY, pbY);

  uint8_t* target = getWriteTarget();
  if (!target) return;
  const int originY = getWriteOriginY();
  phyY0 = std::max(phyY0, originY);
  phyY1 = std::min(phyY1, originY + getWriteRows() - 1);
  if (phyY0 > phyY1) return;

  const int byteStart = phyX0 >> 3;
  const int byteEnd = phyX1 >> 3;  // inclusive
  const uint8_t headMask = static_cast<uint8_t>(0xFFu >> (phyX0 & 7));
  const uint8_t tailMask = static_cast<uint8_t>(0xFFu << (7 - (phyX1 & 7)));
  const int32_t panelStride = static_cast<int32_t>(panelWidthBytes);

  for (int py = phyY0; py <= phyY1; ++py) {
    uint8_t* row = target + static_cast<int32_t>(py - originY) * panelStride;
    if (byteStart == byteEnd) {
      row[byteStart] ^= static_cast<uint8_t>(headMask & tailMask);
      continue;
    }
    row[byteStart] ^= headMask;
    for (int b = byteStart + 1; b < byteEnd; ++b) row[b] ^= 0xFFu;
    row[byteEnd] ^= tailMask;
  }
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

// For performance measurement (using static to allow "const" methods).
// frameTimed gates the displayBuffer log: renders that draw over the existing
// frame WITHOUT a clearScreen (battery/status partial updates) used to log the
// time since the previous frame's clear -- minutes-old anchors that read as
// fake 6-43s "renders" in field logs and derailed a crash investigation.
static unsigned long start_ms = 0;
static bool frameTimed = false;

void GfxRenderer::clearScreen(const uint8_t color) const {
  start_ms = millis();
  frameTimed = true;
  if (!_stripActive) frameBufferContentsStale_ = false;  // whatever draws next owns the frame
  if (_stripActive) {
    // Clear only the active band's scratch, not the shared framebuffer.
    memset(_stripBuf, color, static_cast<size_t>(panelWidthBytes) * _stripRows);
#ifdef BOARD_HAS_PSRAM
    if (_grayPairMsb) memset(_grayPairMsb, color, static_cast<size_t>(panelWidthBytes) * _stripRows);
#endif
    return;
  }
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

HalDisplay::RefreshMode GfxRenderer::applyFastCleanup(const HalDisplay::RefreshMode refreshMode) const {
  if (refreshMode != HalDisplay::FAST_REFRESH) {
    fastSinceClean_ = 0;
    return refreshMode;
  }
  if (fastCleanupEvery_ == 0 || ++fastSinceClean_ < fastCleanupEvery_) return refreshMode;
  fastSinceClean_ = 0;
  return HalDisplay::HALF_REFRESH;
}

void GfxRenderer::displayBuffer(HalDisplay::RefreshMode refreshMode) const {
  if (frameTimed) {
    LOG_DBG("GFX", "Time = %lu ms from clearScreen to displayBuffer", millis() - start_ms);
    frameTimed = false;
  }
  // Residue is tracked against the mode the panel actually runs, not the one the caller asked
  // for -- a promotion to HALF/FULL scrubs just as well as a direct one.
  refreshMode = applyFastCleanup(applyPromotedRefresh(refreshMode));
  panelResidue_ = refreshMode == HalDisplay::FAST_REFRESH;
  // A HALF/FULL pass drives every pixel to its target, which re-establishes the B/W baseline in
  // the controller's RED RAM. A FAST pass does not, so a gray plane sitting there survives it.
  if (refreshMode != HalDisplay::FAST_REFRESH) grayPlanesResident_ = false;
  display.displayBuffer(refreshMode, fadingFix);
}

void GfxRenderer::displayBufferAsync(HalDisplay::RefreshMode refreshMode) const {
  refreshMode = applyFastCleanup(applyPromotedRefresh(refreshMode));
  panelResidue_ = refreshMode == HalDisplay::FAST_REFRESH;
  if (refreshMode != HalDisplay::FAST_REFRESH) grayPlanesResident_ = false;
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
  if (src == nullptr || w <= 0 || h <= 0) return;

  const AlignedMemRect mem = screenRectToAlignedMemRect(orientation, x, y, w, h, panelWidth, panelHeight);
  if (!mem.valid) return;

  const size_t rowBytes = mem.w / 8;  // exact: mem.w is a multiple of 8

  for (uint16_t row = 0; row < mem.h; ++row) {
    const uint8_t* srcRow = src + (static_cast<size_t>(row) * rowBytes);
    uint8_t* dstRow = frameBuffer + (static_cast<uint32_t>(mem.y + row) * panelWidthBytes) + (mem.x / 8);
    memcpy(dstRow, srcRow, rowBytes);
  }
}

std::string GfxRenderer::truncatedText(const int fontId, const char* text, const int maxWidth,
                                       const EpdFontFamily::Style style) const {
  if (!text || maxWidth <= 0) return "";

  // Warm the SD advance table for this exact string BEFORE measuring. drawText resolves
  // glyphs through the on-demand loader, so it renders a CJK title at full width; measurement
  // reads the advance table and, when that is still cold, prices every missing codepoint at 0
  // (both its fallbacks -- the companion table and getGlyphResident -- answer from RAM only).
  // The string then measures as ~0, counts as fitting, and is never truncated: on device a long
  // Japanese title ran straight off the tile with no ellipsis.
  ensureSdCardFontReady(resolveTextFontId(fontId, text, style), text, static_cast<uint8_t>(1u << (style & 0x03)));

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

  // Warm the SD advance table for this exact string BEFORE measuring. drawText resolves
  // glyphs through the on-demand loader, so it renders a CJK title at full width; measurement
  // reads the advance table and, when that is still cold, prices every missing codepoint at 0
  // (both its fallbacks -- the companion table and getGlyphResident -- answer from RAM only).
  // The string then measures as ~0, counts as fitting, and is never truncated: on device a long
  // Japanese title ran straight off the tile with no ellipsis.
  ensureSdCardFontReady(resolveTextFontId(fontId, text, style), text, static_cast<uint8_t>(1u << (style & 0x03)));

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
  return static_cast<size_t>(bytesPerRow) * static_cast<size_t>(rowCount);
}

bool GfxRenderer::copyRegionToBuffer(int lx, int ly, int lw, int lh, uint8_t* buf, size_t bufSize) const {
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
  return true;
}

bool GfxRenderer::copyBufferToRegion(int lx, int ly, int lw, int lh, const uint8_t* buf, size_t bufSize) const {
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
    uint8_t* dst = frameBuffer + (y0 + row) * panelWidthBytes + byteX0;
    memcpy(dst, buf + row * bytesPerRow, bytesPerRow);
  }
  return true;
}

int GfxRenderer::rawSpaceWidth(const int fontId, const EpdFontFamily::Style style, const int8_t letterSpacing) const {
  // Advance table fast-path for SD card fonts during layout
  auto sdIt = sdCardFonts_.find(fontId);
  if (sdIt != sdCardFonts_.end() && sdIt->second->hasAdvanceTable()) {
    // getSdCardSpaceAdvance() answers "what is this font's space", including the uncached case
    // where the advance table reports 0 but the glyph exists. Zero after that means the font has
    // no space glyph AT ALL -- a CJK-only face (UDDigiKyokasho) -- which collapsed every word gap
    // and rendered Latin text overlapping. The companion supplies it then, through the same
    // helper so its own table misses are recovered too.
    int32_t advFP = getSdCardSpaceAdvance(*sdIt->second, style);
    if (advFP == 0 && fallbackSdFont_) advFP = getSdCardSpaceAdvance(*fallbackSdFont_, style);
    if (advFP != 0) return textAdvance::withLetterSpacing(fp4::toPixel(advFP), 1, letterSpacing);
  }

  const auto fontIt = fontMap.find(fontId);
  if (fontIt == fontMap.end()) {
    LOG_ERR("GFX", "Font %d not found", fontId);
    return 0;
  }

  const EpdGlyph* spaceGlyph = fontIt->second.getGlyph(' ', style);
  if (spaceGlyph && spaceGlyph->advanceX != 0)
    return textAdvance::withLetterSpacing(fp4::toPixel(spaceGlyph->advanceX), 1, letterSpacing);
  // No usable space glyph anywhere in the chain (some cpfonts ship without one, and without a
  // replacement glyph the advance table can't stage it either): synthesize the typographic
  // default of ~1/4 em rather than collapsing every word gap to zero.
  return std::max(1, textAdvance::withLetterSpacing(std::max(2, rawLineHeight(fontId) / 4), 1, letterSpacing));
}

int GfxRenderer::rawSpaceAdvance(const int fontId, const uint32_t leftCp, const uint32_t rightCp,
                                 const EpdFontFamily::Style style, const int8_t letterSpacing) const {
  // Advance table fast-path for SD card fonts during layout.
  // Kern data is not loaded during layout (consistent with previous metadataOnly behavior),
  // so we return just the space advance without kerning.
  auto sdIt = sdCardFonts_.find(fontId);
  if (sdIt != sdCardFonts_.end() && sdIt->second->hasAdvanceTable()) {
    int32_t advFP = getSdCardSpaceAdvance(*sdIt->second, style);
    if (advFP == 0 && fallbackSdFont_) advFP = getSdCardSpaceAdvance(*fallbackSdFont_, style);
    if (advFP != 0)
      return textAdvance::withLetterSpacing(fp4::toPixel(advFP), 1,
                                            letterSpacing);  // 0 = no space glyph anywhere: fallback chain below
  }

  const auto fontIt = fontMap.find(fontId);
  if (fontIt == fontMap.end()) return 0;
  const auto& font = fontIt->second;
  const EpdGlyph* spaceGlyph = font.getGlyph(' ', style);
  int32_t spaceAdvanceFP = spaceGlyph ? static_cast<int32_t>(spaceGlyph->advanceX) : 0;
  if (spaceAdvanceFP == 0) {
    // Synthesized ~1/4 em space -- see getSpaceWidth. (12.4 fixed-point: px << 4.)
    return std::max(1, textAdvance::withLetterSpacing(std::max(2, rawLineHeight(fontId) / 4), 1, letterSpacing));
  }
  // Combine space advance + flanking kern into one fixed-point sum before snapping.
  // Snapping the combined value avoids the +/-1 px error from snapping each component separately.
  const int32_t kernFP = static_cast<int32_t>(font.getKerning(leftCp, ' ', style)) +
                         static_cast<int32_t>(font.getKerning(' ', rightCp, style));
  return textAdvance::withLetterSpacing(fp4::toPixel(spaceAdvanceFP + kernFP), 1, letterSpacing);
}

int GfxRenderer::rawKerning(const int fontId, const uint32_t leftCp, const uint32_t rightCp,
                            const EpdFontFamily::Style style, const int8_t tracking) const {
  const auto fontIt = fontMap.find(fontId);
  if (fontIt == fontMap.end()) return 0;
  const int kernFP = fontIt->second.getKerning(leftCp, rightCp, style);      // 4.4 fixed-point
  return fp4::toPixel(kernFP) + trackingBetween(leftCp, rightCp, tracking);  // snap 4.4 fixed-point to nearest pixel
}

int GfxRenderer::getTextAdvanceX(const int fontId, const char* text, EpdFontFamily::Style style,
                                 const int8_t letterSpacing, const BidiUtils::BidiBaseDir baseDir,
                                 const TextMeasureMode mode) const {
  // Rendered asks for render-truth advance, which is exactly what getRenderAdvanceX resolves
  // (on-demand glyph load) -- delegate rather than duplicate the loop.
  if (mode == TextMeasureMode::Rendered) return getRenderAdvanceX(fontId, text, style);
  (void)baseDir;
  // Match the font drawText would use for CJK-bearing strings (see resolveTextFontId).
  const int resolvedFontId = resolveTextFontId(fontId, text, style);
  // Measure the exact codepoint stream drawText renders: bidi-reordered and
  // Arabic-shaped (contextual presentation forms, Lam-Alef collapse).
  // Measuring the raw logical text counts the Alef a ligature absorbs and
  // uses base-letter advances instead of presentation-form advances, so RTL
  // lines come out wider than they draw — uneven word gaps and a ragged
  // right margin.
  std::string visual;
  const VisualText visualText = resolveVisualText(text, visual, baseDir, fontMap, resolvedFontId, style);
  // A fallback of another size is drawn scaled to this font's (see drawText); measure it the same way.
  if (const FallbackScale redirected = redirectScale(fontId, resolvedFontId); !redirected.identity()) {
    return layoutTextScaled(resolvedFontId, 0, 0, visualText.text, redirected.cjk, redirected.nonCjk, /*draw=*/false,
                            true, style, letterSpacing, visualText.shaped);
  }
  if (const FaceScale face = faceScaleFor(resolvedFontId); !face.identity()) {
    return layoutTextScaled(resolvedFontId, 0, 0, visualText.text, face.own, face.fallback, /*draw=*/false, true, style,
                            letterSpacing, visualText.shaped);
  }
  return measureVisualText(resolvedFontId, visualText.text, visualText.shaped, style, letterSpacing, mode);
}

int GfxRenderer::getTextAdvanceX(const int fontId, const LaidOutText& text, const EpdFontFamily::Style style,
                                 const int8_t tracking, const BidiUtils::BidiBaseDir baseDir,
                                 const TextMeasureMode mode) const {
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
    const bool isSupSub = (style & (EpdFontFamily::SUP | EpdFontFamily::SUB)) != 0;
    const uint8_t styleIdx = resolveSdCardStyle(*sdIt->second, style);
    const auto fontIt = fontMap.find(resolvedFontId);
    if (fontIt == fontMap.end()) {
      LOG_ERR("GFX", "Font %d not found", resolvedFontId);
      return 0;
    }
    const auto& font = fontIt->second;
    size_t glyphCount = 0;
    bool prevShaped = false;
    shaping::PendingGlyph shaped;
    while (uint32_t cp = utf8NextCodepoint(reinterpret_cast<const uint8_t**>(&text))) {
      if (shapedText && shaped.consume(cp)) continue;
      if (shapedText && shaping::isGlyphToken(cp)) {
        // A shaped glyph carries its own advance, and a run of them takes letter spacing once.
        const int32_t advFP = shaped.advanceOr(0);
        shaped.reset();
        widthPx += fp4::toPixel(isSupSub ? (advFP + 1) / 2 : advFP);
        if (!prevShaped) glyphCount++;
        prevShaped = true;
        continue;
      }
      // RTL vowel marks (niqqud/harakat) and combining marks are zero-advance overlays in drawText.
      if (BidiUtils::isTransparentMark(cp) || utf8IsCombiningMark(cp)) {
        continue;
      }
      prevShaped = false;
      int32_t advFP = sdIt->second->getAdvance(cp, styleIdx);
      if (advFP == 0) {
        // Missing from the selected SD font: price it from the companion's advance table
        // (resident RAM), else any already-resident fallback glyph -- never the on-demand SD
        // loader, which costs a seek+read per glyph and cripples indexing.
        if (fallbackSdFont_) advFP = fallbackSdFont_->getAdvance(cp, styleIdx);
        if (advFP == 0) {
          const EpdGlyph* glyph = font.getGlyphResident(cp, style);
          advFP = glyph ? glyph->advanceX : 0;
        }
      }
      widthPx += fp4::toPixel(isSupSub ? (advFP + 1) / 2 : advFP);
      glyphCount++;
    }
    return textAdvance::withLetterSpacing(widthPx, glyphCount, tracking);
  }

  const auto fontIt = fontMap.find(resolvedFontId);
  if (fontIt == fontMap.end()) {
    LOG_ERR("GFX", "Font %d not found", resolvedFontId);
    return 0;
  }

  uint32_t cp;
  uint32_t prevCp = 0;
  int widthPx = 0;
  size_t glyphCount = 0;
  int32_t prevAdvanceFP = 0;  // 12.4 fixed-point: prev glyph's advance + next kern for snap
  const auto& font = fontIt->second;
  if (font.hasGlyphFallback()) ensureSdGlyphsResident(resolvedFontId, text, style, true);
  shaping::PendingGlyph shaped;
  while ((cp = utf8NextCodepoint(reinterpret_cast<const uint8_t**>(&text)))) {
    if (shapedText && shaped.consume(cp)) continue;
    const bool isShapedGlyph = shapedText && shaping::isGlyphToken(cp);
    // RTL vowel marks (niqqud/harakat) are zero-advance overlays in drawText — no width.
    if (!isShapedGlyph && (BidiUtils::isTransparentMark(cp) || utf8IsCombiningMark(cp))) {
      continue;
    }
    if (!isShapedGlyph) cp = font.applyLigatures(cp, text, style);

    // Differential rounding: snap (previous advance + current kern) together,
    // matching drawText so measurement and rendering agree exactly.
    if (prevCp != 0) {
      const auto kernFP = kernUnlessShaped(font, prevCp, cp, style, shapedText);  // 4.4 fixed-point kern
      widthPx += fp4::toPixel(prevAdvanceFP + kernFP) + trackingUnlessShaped(prevCp, cp, tracking, shapedText);
    }

    // A vector (TTF/OTF) face has no resident glyph table: FreeType rasterizes on demand, so
    // getGlyphResident() answers null for nearly every codepoint. Pricing those from the
    // companion .cpfont would space this font's glyphs with another font's advances -- the
    // text draws in the selected face but sits at the companion's widths, and line breaking
    // inherits the error. Resolve through getGlyph() instead, which is what rendering does.
    // The per-glyph cost the resident-first path exists to avoid is an SD read on the C3;
    // vector fonts are PSRAM-boards-only, where the face is already in memory.
    const bool vectorFace = isVectorFont(resolvedFontId);
    // Shaped glyphs carry their advance; only fetch the glyph when they don't.
    const bool shapedAdvance = isShapedGlyph && shaped.advanceFP >= 0;
    const EpdGlyph* glyph = shapedAdvance ? nullptr
                            : vectorFace  ? font.getGlyph(cp, style)
                                          : font.getGlyphResident(cp, style);
    prevAdvanceFP = shaped.advanceOr(glyph ? glyph->advanceX : 0);
    shaped.reset();
    if (prevAdvanceFP == 0 && !shapedAdvance && !vectorFace && fallbackSdFont_) {
      // Not resident anywhere: companion SD font's advance table (RAM), never the on-demand
      // glyph loader -- measurement must not do per-glyph SD reads (indexing speed).
      prevAdvanceFP = fallbackSdFont_->getAdvance(cp, 0);
    }

    if ((style & (EpdFontFamily::SUP | EpdFontFamily::SUB)) != 0) {
      prevAdvanceFP = (prevAdvanceFP + 1) / 2;
    }
    // A run of shaped glyphs takes letter spacing once, as drawVisualText steps it.
    if (!(isShapedGlyph && shapedText && shaping::isGlyphToken(prevCp))) glyphCount++;
    prevCp = cp;
  }
  widthPx += fp4::toPixel(prevAdvanceFP);  // final glyph's advance
  return textAdvance::withLetterSpacing(widthPx, glyphCount, tracking);
}

int GfxRenderer::getRenderAdvanceX(const int fontId, const char* text, const EpdFontFamily::Style style) const {
  // Render-truth measurement: walks the same glyph/kerning sequence as drawText and
  // drawTextRotated90CCW, resolving glyphs through getGlyph() (on-demand SD load) exactly
  // as rendering will. getTextAdvanceX's fast paths price non-resident glyphs from advance
  // tables or a companion font and can under-report -- observed on device as a rotated
  // year-run measuring ~half its drawn width, so the following kanji overprinted its tail.
  // Short strings only: each cold glyph costs an SD read, so bulk word indexing must keep
  // using getTextAdvanceX.
  if (text == nullptr || *text == '\0') return 0;
  if (const FaceScale face = faceScaleFor(fontId); !face.identity()) {
    return layoutTextScaled(fontId, 0, 0, text, face.own, face.fallback, /*draw=*/false, true, style, 0);
  }
  const auto fontIt = fontMap.find(fontId);
  if (fontIt == fontMap.end()) {
    LOG_ERR("GFX", "Font %d not found", fontId);
    return 0;
  }
  const auto& font = fontIt->second;
  int widthPx = 0;
  int32_t prevAdvanceFP = 0;  // 12.4 fixed-point, same snap arithmetic as the draw loops
  uint32_t cp;
  uint32_t prevCp = 0;
  while ((cp = utf8NextCodepoint(reinterpret_cast<const uint8_t**>(&text)))) {
    if (cp >= 0x0591 && cp <= 0x05C7) continue;
    if (utf8IsCombiningMark(cp)) continue;
    cp = font.applyLigatures(cp, text, style);
    if (prevCp != 0) {
      const auto kernFP = font.getKerning(prevCp, cp, style);
      widthPx += fp4::toPixel(prevAdvanceFP + kernFP);
    }
    const EpdGlyph* glyph = font.getGlyph(cp, style);
    prevAdvanceFP = glyph ? glyph->advanceX : 0;
    if ((style & (EpdFontFamily::SUP | EpdFontFamily::SUB)) != 0) {
      // drawText halves the cursor advance for scaled SUP/SUB glyphs; mirror it so the
      // render-truth contract holds for those styles too.
      prevAdvanceFP = (prevAdvanceFP + 1) / 2;
    }
    prevCp = cp;
  }
  widthPx += fp4::toPixel(prevAdvanceFP);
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

bool GfxRenderer::rawGlyphMetrics(const int fontId, const uint32_t cp, const EpdFontFamily::Style style, int* left,
                                  int* width, int* top, int* height) const {
  if (!left || !width || !top || !height) return false;
  const auto fontIt = fontMap.find(fontId);
  if (fontIt == fontMap.end()) {
    LOG_ERR("GFX", "Font %d not found", fontId);
    return false;
  }
  const EpdGlyph* glyph = fontIt->second.getGlyph(cp, style);
  if (!glyph) return false;
  *left = glyph->left;
  *width = glyph->width;
  *top = glyph->top;
  *height = glyph->height;
  return true;
}

int GfxRenderer::rawFontAscender(const int fontId) const {
  const auto fontIt = fontMap.find(fontId);
  if (fontIt == fontMap.end()) {
    LOG_ERR("GFX", "Font %d not found", fontId);
    return 0;
  }

  return fontIt->second.getData(EpdFontFamily::REGULAR)->ascender;
}

int GfxRenderer::rawFontInkHeight(const int fontId) const {
  const auto fontIt = fontMap.find(fontId);
  if (fontIt == fontMap.end()) {
    LOG_ERR("GFX", "Font %d not found", fontId);
    return 0;
  }
  const auto* data = fontIt->second.getData(EpdFontFamily::REGULAR);
  // descender is stored as a signed distance below the baseline; take its magnitude either way.
  const int descender = data->descender;
  return data->ascender + (descender < 0 ? -descender : descender);
}

int GfxRenderer::rawLineHeight(const int fontId) const {
  const auto fontIt = fontMap.find(fontId);
  if (fontIt == fontMap.end()) {
    LOG_ERR("GFX", "Font %d not found", fontId);
    return 0;
  }

  return fontIt->second.getData(EpdFontFamily::REGULAR)->advanceY;
}

int GfxRenderer::getLineHeightScaled(const int fontId, const uint16_t scale) const {
  if (scale == 256) return getLineHeight(fontId);
  return std::max(1, scalePositive(getLineHeight(fontId), scale));
}

int GfxRenderer::getLineHeight(const int fontId, const float compression) const {
  const auto fontIt = fontMap.find(fontId);
  if (fontIt == fontMap.end()) {
    LOG_ERR("GFX", "Font %d not found", fontId);
    return 0;
  }
  // A FaceScale id shares the base face's family, so its size is the base size scaled.
  const float sizePx = fontIt->second.getSizeInPixels() * faceScaleFor(fontId).own / 256.0f;
  return static_cast<int>(sizePx * compression + 0.5f);
}

int GfxRenderer::textBaselineOffset(const int fontId, const char* text, const EpdFontFamily::Style style) const {
  // Mirrors drawText()'s own yPos derivation; keep the two in step.
  const int resolvedFontId = resolveTextFontId(fontId, text, style);
  const uint16_t redirected = redirectScale(fontId, resolvedFontId).cjk;
  int offset = scalePositive(getFontAscenderSize(resolvedFontId), redirected);
  if (resolvedFontId != fontId) {
    offset += (getLineHeight(fontId) - scalePositive(getLineHeight(resolvedFontId), redirected)) / 2;
  }
  return offset;
}

int GfxRenderer::rawTextHeight(const int fontId) const {
  const auto fontIt = fontMap.find(fontId);
  if (fontIt == fontMap.end()) {
    LOG_ERR("GFX", "Font %d not found", fontId);
    return 0;
  }
  return fontIt->second.getData(EpdFontFamily::REGULAR)->ascender;
}

void GfxRenderer::drawTextRotated90CW(const int fontId, const int x, const int y, const char* text, const bool black,
                                      const EpdFontFamily::Style style) const {
  // Cannot draw a NULL / empty string
  if (text == nullptr || *text == '\0') {
    return;
  }

  // Route non-Latin strings to the fallback font (see resolveTextFontId).
  const int resolvedFontId = resolveTextFontId(fontId, text, style);
  if (const FaceScale face = faceScaleFor(resolvedFontId); !face.identity()) {
    drawTextRotatedScaled(resolvedFontId, x, y, text, black, style, /*clockwise=*/true, face);
    return;
  }
  // Redirected to the SD fallback: batch-load the string's glyphs so the draw
  // loop below doesn't fault them in one SD read at a time (#2725).
  if (resolvedFontId != fontId) {
    ensureSdGlyphsResident(resolvedFontId, text, style, false);
  }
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
      const EpdGlyph* combiningGlyph = font.getGlyph(cp, style);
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

    // Differential rounding: snap (previous advance + current kern) as one unit,
    // subtracting for the rotated coordinate direction.
    if (prevCp != 0) {
      const auto kernFP = kernUnlessShaped(font, prevCp, cp, style, visualText.shaped);  // 4.4 fixed-point kern
      lastBaseY -= fp4::toPixel(prevAdvanceFP + kernFP);  // snap 12.4 fixed-point to nearest pixel
    }

    EpdGlyph solidFallback;
    const EpdGlyph* glyph = font.getGlyphMetrics(cp, solidFallback, style);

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

void GfxRenderer::drawTextRotated90CCW(const int fontId, const int x, const int y, const char* text, const bool black,
                                       const EpdFontFamily::Style style) const {
  if (text == nullptr || *text == '\0') return;
  if (const FaceScale face = faceScaleFor(fontId); !face.identity()) {
    drawTextRotatedScaled(fontId, x, y, text, black, style, /*clockwise=*/false, face);
    return;
  }

  const auto fontIt = fontMap.find(fontId);
  if (fontIt == fontMap.end()) {
    LOG_ERR("GFX", "Font %d not found", fontId);
    return;
  }

  const auto& font = fontIt->second;
  int lastBaseY = y;
  int32_t prevAdvanceFP = 0;

  uint32_t cp;
  uint32_t prevCp = 0;
  while ((cp = utf8NextCodepoint(reinterpret_cast<const uint8_t**>(&text)))) {
    if (cp >= 0x0591 && cp <= 0x05C7) continue;
    if (utf8IsCombiningMark(cp)) continue;

    cp = font.applyLigatures(cp, text, style);

    if (prevCp != 0) {
      const auto kernFP = font.getKerning(prevCp, cp, style);
      lastBaseY += fp4::toPixel(prevAdvanceFP + kernFP);
    }

    const EpdGlyph* glyph = font.getGlyph(cp, style);
    prevAdvanceFP = glyph ? glyph->advanceX : 0;

    renderCharImpl<TextRotation::Rotated90CCW>(*this, renderMode, font, cp, x, lastBaseY, black, style);
    prevCp = cp;
  }
}

bool GfxRenderer::drawCharUpscaled(const int fontId, const uint32_t cp, const int scale, const int inkLeftX,
                                   const int inkTopY, const bool black, const EpdFontFamily::Style style,
                                   int* inkWidthOut, int* inkHeightOut) const {
  if (scale < 1) return false;
  const auto fontIt = fontMap.find(fontId);
  if (fontIt == fontMap.end()) {
    LOG_ERR("GFX", "Font %d not found", fontId);
    return false;
  }
  const auto& font = fontIt->second;
  const EpdGlyph* glyph = font.getGlyph(cp, style);
  if (!glyph) return false;

  const EpdFontData* fontData = font.getDataForGlyph(cp, style);
  const uint8_t* bitmap = getGlyphBitmap(fontData, glyph);
  if (!bitmap) return false;

  const int srcW = glyph->width;
  const int srcH = glyph->height;
  if (inkWidthOut) *inkWidthOut = srcW * scale;
  if (inkHeightOut) *inkHeightOut = srcH * scale;

  // Destination-space walk with the same sampler the scaled-word path uses: point-replicating each
  // source texel into a scale x scale block magnifies the source grid's staircase along with the
  // glyph, which is what makes a drop cap look blocky beside the text it opens. Reading the
  // coverage BETWEEN texels puts the edge where the outline actually is. The ink box origin is the
  // caller's, so no bearing arithmetic leaks out of here.
  const int dstW = srcW * scale;
  const int dstH = srcH * scale;
  const int32_t stepFP = 65536 / scale;  // source texels per destination pixel, 16.16
  // See renderCharAtScale: from 2x up, the antialias fringe of a 2-bit glyph is coverage to
  // interpolate, not ink to replicate. Reading it as solid is what makes an enlarged letter look
  // heavy and swallows its counters.
  // Absolute gray planes replace the whole frame, so the glyph draws solid in both.
  const RenderMode mode = absoluteGrayPlanes ? BW : renderMode;
  const bool binarize = mode == BW && !(fontData->is2Bit && scale >= 2);

  for (int dstY = 0; dstY < dstH; dstY++) {
    // Destination pixel CENTRE mapped back into the source, less the half texel that puts texel
    // centres on integers -- off by a half here thickens one side of every stroke.
    const int32_t syFP = ((2 * dstY + 1) * stepFP) / 2 - 32768;
    for (int dstX = 0; dstX < dstW; dstX++) {
      const int32_t sxFP = ((2 * dstX + 1) * stepFP) / 2 - 32768;
      const uint8_t ink = sampleGlyphInk(bitmap, fontData->is2Bit, binarize, srcW, srcH, sxFP, syFP);
      if (mode == BW || !fontData->is2Bit) {
        // One bit per pixel on the panel, so the edge cannot be soft -- but at half coverage it
        // lands on the outline instead of on the source grid, and that is what removes the steps.
        if (ink >= 128) drawPixel(inkLeftX + dstX, inkTopY + dstY, black);
        continue;
      }
      // Back to the 4 levels the grayscale planes encode.
      const uint8_t raw = static_cast<uint8_t>((ink * 3 + 127) / 255);
      const uint8_t bmpVal = 3 - raw;
      if (mode == GRAYSCALE_MSB && (bmpVal == 1 || bmpVal == 2)) {
        drawPixel(inkLeftX + dstX, inkTopY + dstY, false);
      } else if (mode == GRAYSCALE_LSB && bmpVal == 1) {
        drawPixel(inkLeftX + dstX, inkTopY + dstY, false);
      }
    }
  }
  return true;
}

void GfxRenderer::drawCharVerticalCornerTopRight(const int fontId, const int cellLeftX, const int cellTopY,
                                                 const int cellSize, const uint32_t cp, const bool black,
                                                 const EpdFontFamily::Style style) const {
  const auto fontIt = fontMap.find(fontId);
  if (fontIt == fontMap.end()) {
    LOG_ERR("GFX", "Font %d not found", fontId);
    return;
  }
  const auto& font = fontIt->second;
  const EpdGlyph* glyph = font.getGlyph(cp, style);
  if (!glyph) return;

  const int top = glyph->top;
  const int height = glyph->height;
  const int left = glyph->left;
  const int width = glyph->width;
  // Keep small kana in the top-right quarter, but with enough inset to avoid
  // touching neighboring columns/rows at small sizes.
  const int padX = std::max(1, cellSize / 4);

  // Upright maps: screenX in [cursorX + left, cursorX + left + (width-1)],
  //               screenY in [cursorY - top, cursorY - top + (height-1)].
  // Place the ink bbox flush to the cell's top-right (small padding).
  const int cursorX = cellLeftX + cellSize - padX - width - left;

  // Small kana should sit in the right half but vertically around the middle
  // of the cell (not at the very top), otherwise they collide with the
  // previous character in the column.
  int topPos = cellTopY + cellSize / 2 - height / 2;
  const int minTop = cellTopY + 1;
  const int maxTop = cellTopY + std::max(1, cellSize - height - 1);
  topPos = std::clamp(topPos, minTop, maxTop);
  const int cursorY = topPos + top;

  renderCharImpl<TextRotation::None>(*this, renderMode, font, cp, cursorX, cursorY, black, style);
}

// Shared by the drawing path and by verticalPunctInkBox(): when inkTopOut is non-null the
// function stops once the ink box is known and reports it instead of painting. Vertical layout
// needs the SAME numbers the drawer uses -- rotated punctuation is placed from its cell box with
// several font-adaptive nudges, and a layout that guessed instead ran embedded Latin words into
// the brackets around them (device photo, 「Furz」).
// Round parens, angle brackets and braces are symmetric about the column axis, so they are drawn
// ink-centred across it. The corner/lenticular/tortoise family is not: its ink hugs one side of
// the em box, and it is flushed to the matching edge of the cell instead.
static bool isSymmetricBracket(const uint32_t cp) {
  switch (cp) {
    case 0x0028:  // (
    case 0x0029:  // )
    case 0xFF08:  // （
    case 0xFF09:  // ）
    case 0x3008:  // 〈
    case 0x3009:  // 〉
    case 0x300A:  // 《
    case 0x300B:  // 》
    case 0xFF5B:  // ｛
    case 0xFF5D:  // ｝
      return true;
    default:
      return false;
  }
}

void GfxRenderer::drawTextRotated90CCWScaled(const int fontId, const int x, const int y, const char* text,
                                             const uint16_t scale, const bool black,
                                             const EpdFontFamily::Style style) const {
  if (scale == 256) {
    drawTextRotated90CCW(fontId, x, y, text, black, style);
    return;
  }
  if (text == nullptr || *text == '\0') return;
  FaceScale face = faceScaleFor(fontId);
  face.own = static_cast<uint16_t>(face.own * scale / 256);
  face.fallback = static_cast<uint16_t>(face.fallback * scale / 256);
  drawTextRotatedScaled(fontId, x, y, text, black, style, /*clockwise=*/false, face);
}

void GfxRenderer::drawCharVerticalRotatedInCell(const int fontId, const int cellLeftX, const int cellTopY,
                                                const int cellSize, const uint32_t cp, const int shiftType,
                                                const bool black, const EpdFontFamily::Style style, int* inkTopOut,
                                                int* inkHeightOut, const uint16_t scale) const {
  // Ellipsis glyphs are often horizontally designed and become too tall/ink-heavy
  // when rotated from proportional fonts. Render a centered vertical dot stack
  // directly in the cell to keep stable spacing and avoid overlaps.
  if (cp == 0x2026 || cp == 0x2025) {
    // Three dots (two for U+2025) evenly spaced across the em, each filling half its slot --
    // the pitch and the ink both follow from the em, with no separately chosen dot size.
    const int dotCount = (cp == 0x2026) ? 3 : 2;
    const int pitch = std::max(2, cellSize / 3);
    const int dotSize = std::max(1, pitch / 2);
    const int gap = pitch - dotSize;
    const int totalH = dotCount * dotSize + (dotCount - 1) * gap;
    // Centred in its cell, like the upright glyphs around it.
    const int startY = cellTopY + (cellSize - totalH) / 2;
    if (inkTopOut) {
      *inkTopOut = startY;
      *inkHeightOut = totalH;
      return;
    }
    const int startX = cellLeftX + (cellSize - dotSize) / 2;
    for (int i = 0; i < dotCount; i++) {
      const int y = startY + i * (dotSize + gap);
      fillRect(startX, y, dotSize, dotSize, black);
    }
    return;
  }

  const auto fontIt = fontMap.find(fontId);
  if (fontIt == fontMap.end()) {
    LOG_ERR("GFX", "Font %d not found", fontId);
    return;
  }
  const auto& font = fontIt->second;
  const EpdGlyph* glyph = font.getGlyph(cp, style);
  if (!glyph) return;

  // SUP/SUB are rendered at 50% by the scaled path (see renderCharScaled); getGlyph returns the
  // full-size glyph regardless, so the extents -- and the blit below -- have to halve to match
  // or a ruby annotation's rotated glyph is drawn twice the size of the text around it.
  const bool scaledStyle = (style & (EpdFontFamily::SUP | EpdFontFamily::SUB)) != 0;
  // After CCW rotation, glyph height maps to X extent and glyph width maps to Y extent.
  const bool sized = !scaledStyle && scale != 256;  // drawn at a CSS font-size
  const int rotatedW = scaledStyle ? (glyph->height + 1) / 2
                       : sized     ? scalePositive(glyph->height, scale)
                                   : glyph->height;
  const int rotatedH = scaledStyle ? (glyph->width + 1) / 2 : sized ? scalePositive(glyph->width, scale) : glyph->width;

  // Centre the rotated ink box in the cell -- the same rule the upright glyphs follow, so
  // punctuation lands on the column's axis by construction. Brackets override this below.
  int drawX = cellLeftX + (cellSize - rotatedW) / 2;
  int drawY = cellTopY + (cellSize - rotatedH) / 2;

  if (shiftType == 2) {  // closing bracket/quote
    // Corner/lenticular/tortoise brackets (」』】〕) have their rotated ink hugging the
    // right of the em box, so pull them left onto the column axis. Angle brackets 〉》 are
    // symmetric chevrons -- the same pull pushed them visibly LEFT of the column (device
    // photo, 〈夏〉); leave them ink-centered.
    // JLREQ: a closing bracket is a half-em glyph in the FIRST half of its em, adjacent to the
    // character it closes, and on the LEFT across the column.
    drawY = cellTopY + (cellSize / 2 - rotatedH) / 2;
    // Only the asymmetric shapes flush: their ink hugs one side of the em, so the flush is what
    // puts them on the column axis. Symmetric ones would be pushed off it.
    if (!isSymmetricBracket(cp)) drawX = cellLeftX;
  } else if (shiftType == 3) {  // opening bracket/quote
    // Bias reduced from 2/3 to 1/2 cell and shifted a bit right: dead-centered and pushed too
    // deep, the bracket read as hanging low/left of the character it opens (device photos with
    // UDDigiKyokasho). The maxX clamp below already grants opening brackets right overhang.
    // Round parens and angle brackets stay purely ink-centered: the corner-bracket right
    // shift pushed the paren arc -- and the symmetric 〈《 chevrons (device photo, 〈夏〉) --
    // off the column axis to the RIGHT.
    // JLREQ: an opening bracket is a half-em glyph in the SECOND half of its em, adjacent to the
    // character it opens, and on the RIGHT across the column. The layout reads the result back
    // through verticalPunctInkBox(), so the spacing around it follows.
    drawY = cellTopY + cellSize / 2 + (cellSize / 2 - rotatedH) / 2;
    if (!isSymmetricBracket(cp)) drawX = cellLeftX + cellSize - rotatedW;
  }

  const int minX = cellLeftX;
  // A rotated glyph wider than its cell leaves no room to slide in: without the max() the
  // upper bound drops below the lower one, which is UB in std::clamp. Pin it flush left and
  // let it overhang instead.
  const int maxX = std::max(minX, cellLeftX + cellSize - rotatedW);
  const int minY = cellTopY;
  // An opening bracket is placed into the following cell on purpose, so the box spans two.
  const int maxY = cellTopY + cellSize * 2;
  drawX = std::clamp(drawX, minX, maxX);
  drawY = std::clamp(drawY, minY, maxY);

  if (inkTopOut) {
    *inkTopOut = drawY;
    *inkHeightOut = rotatedH;
    return;
  }

  // Rotated90CCW mapping:
  //   screenX in [cursorX + top - (height-1), cursorX + top]
  //   screenY in [cursorY + left, cursorY + left + (width-1)]
  // Solve for cursor so the rotated bbox starts at (drawX, drawY).
  // Both renderers derive their origin from the glyph's own bearings, and the scaled one halves
  // them -- so solve for the cursor with the same halving the chosen renderer will apply.
  if (scaledStyle) {
    const int cursorXs = (drawX + rotatedW - 1) - glyph->top / 2;
    const int cursorYs = drawY - glyph->left / 2;
    renderCharScaled<TextRotation::Rotated90CCW>(*this, renderMode, font, cp, cursorXs, cursorYs, black, style);
    return;
  }
  if (sized) {
    const int cursorXs = (drawX + rotatedW - 1) - scaleSigned(glyph->top, scale);
    const int cursorYs = drawY - scaleSigned(glyph->left, scale);
    renderCharAtScale<TextRotation::Rotated90CCW>(*this, renderMode, font, cp, cursorXs, cursorYs, black, style, scale);
    return;
  }
  const int cursorX = (drawX + rotatedW - 1) - glyph->top;
  const int cursorY = drawY - glyph->left;

  renderCharImpl<TextRotation::Rotated90CCW>(*this, renderMode, font, cp, cursorX, cursorY, black, style);
}

bool GfxRenderer::verticalPunctInkBox(const int fontId, const uint32_t cp, const EpdFontFamily::Style style,
                                      const int cellTopY, const int cellSize, const int shiftType, int* inkTop,
                                      int* inkHeight, const uint16_t scale) const {
  if (!inkTop || !inkHeight) return false;
  *inkTop = INT32_MIN;
  drawCharVerticalRotatedInCell(fontId, 0, cellTopY, cellSize, cp, shiftType, true, style, inkTop, inkHeight, scale);
  if (*inkTop == INT32_MIN) return false;  // no glyph / font missing
  // The box the drawer itself reports: VerticalTextBlock places every shape where
  // drawCharVerticalRotatedInCell does, with no drop of its own to mirror here.
  return true;
}

uint8_t* GfxRenderer::getFrameBuffer() const { return frameBuffer; }

size_t GfxRenderer::getBufferSize() const { return frameBufferSize; }

// unused
// void GfxRenderer::grayscaleRevert() const { display.grayscaleRevert(); }

void GfxRenderer::displayGrayscaleBase(HalDisplay::RefreshMode fallback) const {
  // Grayscale pipeline in progress: the plane passes that follow leave gray
  // charge no single HALF scrubs (see panelResidue_), whatever the fallback.
  panelResidue_ = true;
  grayPlanesResident_ = true;
  absoluteGrayPlanes = false;
  display.displayGrayscaleBase(applyPromotedRefresh(fallback), fadingFix);
}

bool GfxRenderer::displayGrayscaleBase(HalDisplay::GrayscaleMode mode, HalDisplay::RefreshMode fallback) const {
  absoluteGrayPlanes = false;
  if (!display.displayGrayscaleBase(mode, promotedRefreshPending_ ? promotedRefresh_ : fallback, fadingFix))
    return false;
  promotedRefreshPending_ = false;
  absoluteGrayPlanes = mode != HalDisplay::GrayscaleMode::Overlay;
  // Same tracking as the other base/displayGrayBuffer paths: the plane passes that
  // follow leave gray charge no single HALF scrubs, and RED RAM now holds a gray
  // plane rather than the B/W baseline. panelHasGrayPlanes() drives the clean-base
  // decision for the NEXT image page, so this path must set it too.
  panelResidue_ = true;
  grayPlanesResident_ = true;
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
  panelResidue_ = true;        // gray plane drive: charge a HALF alone cannot scrub
  grayPlanesResident_ = true;  // RED RAM now holds a gray plane, not the B/W baseline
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

bool GfxRenderer::supportsStripGrayscale() const { return grayscaleCapabilities().stripUploads; }

void GfxRenderer::writeGrayscalePlaneStrip(bool lsbPlane, const uint8_t* scratch, int yStart, int numRows) const {
  panelResidue_ = true;        // tiled gray planes (X4 image pages): same charge as displayGrayBuffer
  grayPlanesResident_ = true;  // RED RAM now holds a gray plane, not the B/W baseline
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
bool GfxRenderer::storeBwBuffer(const size_t headroom) {
  // A new store replaces any earlier copy, which is stale. Free it first: refused for want of the
  // heap it held, the earlier copy stayed allocated while the caller's flag said nothing was stored,
  // and 48 KB stayed out of reach until the reader exited.
  freeBwBufferChunks();
  // Refuse up front when the copy cannot fit: every caller has a fallback (re-render, skip the
  // grays), while an attempt that fails at chunk N leaves N freed 8 KB holes behind.
  if (ESP.getFreeHeap() < frameBufferSize + headroom || ESP.getMaxAllocHeap() < BW_BUFFER_CHUNK_SIZE) {
    LOG_DBG("GFX", "Not storing BW buffer: free=%u maxAlloc=%u", ESP.getFreeHeap(), ESP.getMaxAllocHeap());
    return false;
  }
  // Allocate and copy each chunk
  for (size_t i = 0; i < bwBufferChunks.size(); i++) {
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
    // RED RAM now holds the B/W baseline again, so the next page may diff against it.
    // panelResidue_ deliberately stays: the gray CHARGE is still on the glass and only a
    // HALF or FULL pass scrubs it.
    grayPlanesResident_ = false;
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
    // See restoreBwBuffer: the baseline is restored, the charge is not.
    grayPlanesResident_ = false;
  }
}

void GfxRenderer::getOrientedViewableTRBL(int* outTop, int* outRight, int* outBottom, int* outLeft) const {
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

// --- FaceScale: the public metrics of a font drawn at a fixed scale ---

int GfxRenderer::getFontAscenderSize(const int fontId) const {
  return scaleSigned(rawFontAscender(fontId), faceScaleFor(fontId).own);
}

int GfxRenderer::getFontInkHeight(const int fontId) const {
  return scalePositive(rawFontInkHeight(fontId), faceScaleFor(fontId).own);
}

int GfxRenderer::getLineHeight(const int fontId) const {
  const uint16_t own = faceScaleFor(fontId).own;
  return own == 256 ? rawLineHeight(fontId) : std::max(1, scalePositive(rawLineHeight(fontId), own));
}

int GfxRenderer::getTextHeight(const int fontId) const {
  return scalePositive(rawTextHeight(fontId), faceScaleFor(fontId).own);
}

int GfxRenderer::getSpaceWidth(const int fontId, const EpdFontFamily::Style style, const int8_t letterSpacing) const {
  return scalePositive(rawSpaceWidth(fontId, style, letterSpacing), faceScaleFor(fontId).own);
}

int GfxRenderer::getSpaceAdvance(const int fontId, const uint32_t leftCp, const uint32_t rightCp,
                                 const EpdFontFamily::Style style, const int8_t letterSpacing) const {
  return scaleSigned(rawSpaceAdvance(fontId, leftCp, rightCp, style, letterSpacing), faceScaleFor(fontId).own);
}

int GfxRenderer::getKerning(const int fontId, const uint32_t leftCp, const uint32_t rightCp,
                            const EpdFontFamily::Style style, const int8_t tracking) const {
  return scaleSigned(rawKerning(fontId, leftCp, rightCp, style, tracking), faceScaleFor(fontId).own);
}

bool GfxRenderer::drawsSyntheticSolid(const int fontId, const uint32_t cp, const EpdFontFamily::Style style) const {
  if (!syntheticGlyph::isSolid(cp)) return false;
  const auto it = fontMap.find(fontId);
  if (it == fontMap.end()) return false;
  EpdGlyph solidFallback;
  return it->second.getGlyphMetrics(cp, solidFallback, style) == &solidFallback;
}

bool GfxRenderer::getGlyphMetrics(const int fontId, const uint32_t cp, const EpdFontFamily::Style style, int* left,
                                  int* width, int* top, int* height) const {
  if (!rawGlyphMetrics(fontId, cp, style, left, width, top, height)) return false;
  const FaceScale face = faceScaleFor(fontId);
  uint16_t own = face.own;
  // Same scale layoutTextScaled() draws a borrowed full-width glyph at.
  if (face.matchOwnEm && FaceGlyphScale::fullWidth(cp)) {
    const auto& font = fontMap.at(fontId);
    const int32_t ownEm = ownFullWidthEm(font, style);
    const EpdGlyph* glyph = font.getGlyph(cp, style);
    if (ownEm > 0 && glyph && glyph->advanceX > 0 && font.getDataForGlyph(cp, style) != font.getData(style)) {
      own = static_cast<uint16_t>(static_cast<uint32_t>(own) * ownEm / glyph->advanceX);
    }
  }
  if (own != 256) {
    *left = scaleSigned(*left, own);
    *width = scalePositive(*width, own);
    *top = scaleSigned(*top, own);
    *height = scalePositive(*height, own);
  }
  return true;
}

void GfxRenderer::drawTextRotatedScaled(const int fontId, const int x, const int y, const char* text, const bool black,
                                        const EpdFontFamily::Style style, const bool clockwise,
                                        const FaceScale scale) const {
  const auto fontIt = fontMap.find(fontId);
  if (fontIt == fontMap.end()) {
    LOG_ERR("GFX", "Font %d not found", fontId);
    return;
  }
  const auto& font = fontIt->second;
  const FaceGlyphScale faceGlyph(font, style);
  // The pen runs along y, in 1/256 px as in layoutTextScaled(): up the screen clockwise, down it
  // counter-clockwise. Combining marks are skipped, as the unscaled counter-clockwise path does.
  int32_t pen256 = 0;
  int32_t prevAdvanceFP = 0;
  uint16_t prevScale = scale.own;
  uint32_t cp;
  uint32_t prevCp = 0;
  while ((cp = utf8NextCodepoint(reinterpret_cast<const uint8_t**>(&text)))) {
    if (utf8IsCombiningMark(cp) || BidiUtils::isTransparentMark(cp)) continue;
    cp = font.applyLigatures(cp, text, style);
    if (prevCp != 0) pen256 += fp4::toPixel(prevAdvanceFP + font.getKerning(prevCp, cp, style)) * prevScale;
    const EpdGlyph* glyph = font.getGlyph(cp, style);
    prevAdvanceFP = glyph ? glyph->advanceX : 0;
    if (scale.sizeFallbacks) {
      prevScale = faceGlyph.at(font, cp, style, scale.own, scale.fallback);
    } else {
      prevScale = scale.fallback != scale.own && font.drawsFromFallback(cp, style) ? scale.fallback : scale.own;
    }
    const int offset = static_cast<int>((pen256 + 128) / 256);
    if (clockwise) {
      drawGlyphAtScale<TextRotation::Rotated90CW>(*this, renderMode, fontId, font, cp, x, y - offset, black, style,
                                                  prevScale);
    } else {
      drawGlyphAtScale<TextRotation::Rotated90CCW>(*this, renderMode, fontId, font, cp, x, y + offset, black, style,
                                                   prevScale);
    }
    prevCp = cp;
  }
}
