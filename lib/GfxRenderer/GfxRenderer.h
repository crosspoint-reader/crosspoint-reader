#pragma once

#include <EpdFontFamily.h>
#include <HalDisplay.h>
#include <HalMemory.h>

#include <algorithm>
#include <cmath>

namespace BidiUtils {
// Paragraph base direction for the Unicode BiDi algorithm (UAX#9).
// AUTO: scan text for first strong directional character (P2/P3 rules)
// LTR:  force left-to-right paragraph embedding level
// RTL:  force right-to-left paragraph embedding level
enum class BidiBaseDir : signed char { AUTO = -1, LTR = 0, RTL = 1 };
}  // namespace BidiUtils

class FontCacheManager;
class SdCardFont;
class TtfEpdFont;

#include <array>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "Bitmap.h"
#include "FontVariantProvider.h"

namespace glyphBitmap {
struct Frame;
}

// GfxRenderer::drawMask() exists (lets adapters test for it). Only on the
// gray-UI board, the one it has been checked on; every other board keeps the
// per-pixel bitmap path it had.
#if CROSSPOINT_GRAY_UI
#define GFX_RENDERER_HAS_DRAW_MASK 1
#endif

// Color representation: uint8_t mapped to 4x4 Bayer matrix dithering levels
// 0 = transparent, 1-16 = gray levels (white to black)
enum Color : uint8_t { Clear = 0x00, White = 0x01, LightGray = 0x05, DarkGray = 0x0A, Black = 0x10 };

class GfxRenderer {
 public:
  enum RenderMode { BW, GRAYSCALE_LSB, GRAYSCALE_MSB };
  enum class DitherMode { Replace, PreserveInk };

  // Logical screen orientation from the perspective of callers
  enum Orientation {
    Portrait,                  // 480x800 logical coordinates (current default)
    LandscapeClockwise,        // 800x480 logical coordinates, rotated 180° (swap top/bottom)
    PortraitInverted,          // 480x800 logical coordinates, inverted
    LandscapeCounterClockwise  // 800x480 logical coordinates, native panel orientation
  };

#if CROSSPOINT_HIRES_UI_ICONS
  // A square 1-bit icon (`sourceSize` pixels a side) and the same artwork at
  // `hiResSize`, in the same bit layout. An icon matches a row when it has the
  // source's size and bytes.
  struct HiResIcon {
    const uint8_t* source;
    const uint8_t* hiRes;
    uint8_t sourceSize;
    uint8_t hiResSize;
  };
#endif

 private:
  static constexpr float uiScale_ = HalDisplay::UI_SCALE;
#if CROSSPOINT_HIRES_UI_ICONS
  const HiResIcon* hiResIcons_ = nullptr;
  size_t hiResIconCount_ = 0;
  const HiResIcon* hiResIcon(const uint8_t* bits, int size) const;
#endif
#if CROSSPOINT_UI_SCALE
  // Per task: input measures the screen while the render task is in a PhysicalScope.
  static inline thread_local bool uiScaleActive_ = uiScale_ != 1.0f;
#else
  static constexpr bool uiScaleActive_ = false;
#endif
  static int sp(const int v) { return static_cast<int>(lroundf(static_cast<float>(v) * uiScale_)); }
  static int lp(const int v) { return static_cast<int>(lroundf(static_cast<float>(v) / uiScale_)); }
  // Line widths never scale below one physical pixel.
  static int spw(const int v) { return v <= 0 ? v : std::max(1, sp(v)); }
  static void spRect(int& x, int& y, int& w, int& h) {
    const int x1 = sp(x + w), y1 = sp(y + h);
    x = sp(x);
    y = sp(y);
    w = x1 - x;
    h = y1 - y;
  }
  void drawIconScaled(const uint8_t bitmap[], int x, int y, int size, int outSize) const;
#if CROSSPOINT_GRAY_UI
  // One physical pixel of a scaled mask at `coverage` / 256: inked from half
  // coverage, and during a gray frame recorded at its real level.
  void plotCoverage(int x, int y, bool black, int coverage) const;
#endif
  void drawImageScaled(const uint8_t bitmap[], int x, int y, int width, int height, int outWidth, int outHeight) const;

  static constexpr size_t BW_BUFFER_CHUNK_SIZE = 8000;  // 8KB chunks to allow for non-contiguous memory

  HalDisplay& display;
  RenderMode renderMode;
  mutable bool absoluteGrayPlanes = false;
  bool ditherImagesInBw = false;
  Orientation orientation;
  bool fadingFix;
  uint8_t* frameBuffer = nullptr;
  uint32_t frameBufferLoans = 0;
  uint16_t panelWidth = HalDisplay::DISPLAY_WIDTH;
  uint16_t panelHeight = HalDisplay::DISPLAY_HEIGHT;
  uint16_t panelWidthBytes = HalDisplay::DISPLAY_WIDTH_BYTES;
  uint32_t frameBufferSize = HalDisplay::BUFFER_SIZE;
  std::vector<uint8_t*> bwBufferChunks;
  std::map<int, EpdFontFamily> fontMap;
  // Mutable because ensureSdCardFontReady() is const (called from layout code
  // that holds a const GfxRenderer&) but triggers SD card reads and heap
  // allocation inside the SdCardFont objects. Same pragmatic compromise as
  // fontCacheManager_ below.
  mutable std::map<int, SdCardFont*> sdCardFonts_;
  // TTF (vector) fonts: rebuilt per page by ensureSdCardFontReady(). Mutable for
  // the same reason as sdCardFonts_ (const layout path triggers a rebuild).
  mutable std::map<int, TtfEpdFont*> ttfFonts_;

  // Mutable because drawText() is const but needs to delegate scan-mode
  // recording to the (non-const) FontCacheManager. Same pragmatic compromise
  // as before, concentrated in a single pointer instead of four fields.
  mutable FontCacheManager* fontCacheManager_ = nullptr;

  // One-shot refresh promotion (see promoteNextRefresh). Mutable because
  // Display entry points are const but must consume the flag.
  mutable bool promotedRefreshPending_ = false;
  mutable HalDisplay::RefreshMode promotedRefresh_ = HalDisplay::FAST_REFRESH;
  // promoteAfterTransient(): the next displayTransient() arms this promotion;
  // any real paint first drops it.
  mutable bool transientPromotionPending_ = false;
  mutable HalDisplay::RefreshMode transientPromotion_ = HalDisplay::FAST_REFRESH;
  // Swap in (and clear) the promoted mode, if one is pending.
  HalDisplay::RefreshMode applyPromotedRefresh(HalDisplay::RefreshMode refreshMode) const;

  // Tiled grayscale strip target. When active, drawPixel()/clearScreen()
  // operate on a caller-owned scratch holding one horizontal band of physical
  // rows [_stripY0, _stripY0 + _stripRows) (panelWidthBytes wide) instead of
  // the shared framebuffer, clipping pixels outside the band. Lets grayscale
  // planes render band-by-band straight to the controller without destroying
  // the BW framebuffer (no storeBwBuffer). Mutable because the render path is
  // const. See beginStripTarget()/endStripTarget().
  mutable uint8_t* _stripBuf = nullptr;
#ifdef BOARD_HAS_PSRAM
  mutable uint8_t* _grayPairMsb = nullptr;
#endif
  mutable int _stripY0 = 0;
  mutable int _stripRows = 0;
  mutable bool _stripActive = false;
#if CROSSPOINT_GRAY_UI
  // Gray frame (see beginGrayFrame): one byte per panel pixel, row-major.
  // GRAY_FOLLOWS_FB means the pixel is whatever the framebuffer says; any
  // other value is its ink, 0 = white .. 15 = black.
  static constexpr uint8_t GRAY_FOLLOWS_FB = 0xFF;
  // Measured overlay levels for anti-aliased edges.
  static constexpr uint8_t GRAY_EDGE_LIGHT_INK = 9;
  static constexpr uint8_t GRAY_EDGE_DARK_INK = 12;
  mutable HalMemory::PsramBuffer grayInk_;
  mutable HalMemory::PsramBuffer grayImage_;  // the packed 16-level image handed to the display
  mutable bool grayFrameActive_ = false;
  mutable bool grayInkCurrent_ = false;     // grayInk_ still matches the framebuffer
  mutable bool grayLevelsApplied_ = false;  // the panel has been given kGrayUiLevels
  // Show the framebuffer and the recorded levels as one 16-level image.
  bool displayGrayFrame(HalDisplay::RefreshMode refreshMode, bool asyncOk = false) const;
  // Compose rows [y0, y1) of grayImage_ across the full line width.
  void composeGrayImageRows(int y0, int y1) const;
  // Ink of panel pixel (px, py) as drawn so far.
  uint8_t grayUnder(int px, int py) const;
  // Blend ink `target` over logical pixel (x, y) at coverage / 256.
  void grayBlend(int x, int y, int target, int coverage) const;
  void recordGlyphInk(const uint8_t* bitmap, int width, int height, const glyphBitmap::Frame& physical, bool twoBit,
                      bool state, int left, int top, int right, int bottom) const;
  void clearGrayRect(int x0, int y0, int x1, int y1) const;
  // Soften the outer edge of a quarter disc of `radius` (and the inner edge of
  // a ring from `innerRadius`, 0 = disc) just drawn in `ink` around (cx, cy).
  void grayArcEdge(int radius, int innerRadius, int cx, int cy, int xDir, int yDir, int ink) const;
#endif
  mutable int clipLeft_ = 0;
  mutable int clipTop_ = 0;
  mutable int clipRight_ = 32767;
  mutable int clipBottom_ = 32767;

  // CJK UI font fallback map: primary (built-in, Latin-only) UI font id -> a
  // size-matched SD-card font id that carries CJK glyphs. When a string drawn
  // or measured with a mapped primary font contains a CJK codepoint the primary
  // cannot render, the whole string is routed to the mapped fallback so it
  // appears at the same point size as the surrounding UI text. Populated by the
  // app-level SD font setup when an SD family is loaded. See resolveTextFontId().
  std::map<int, int> fallbackFontMap_;
  std::map<int, int> glyphFallbackIds_;  // see setGlyphFallbackFont
  void relinkGlyphFallbacks();
  FontVariantProvider fontVariantProvider_;

  // If `text` contains a CJK codepoint that `fontId` cannot render and `fontId`
  // has a registered fallback, returns the fallback id; otherwise returns
  // fontId unchanged. The whole string is routed as a unit so each draw/measure
  // call stays single-font (consistent bit depth, metrics, wrapping).
  int resolveTextFontId(int fontId, const char* text, EpdFontFamily::Style style) const;

  // Batch-load `text`'s glyphs into an SD-card font's resident mini tables
  // before a per-glyph measure/draw loop runs. Called when resolveTextFontId
  // redirected a string to the SD fallback: UI screens (file browser, home)
  // draw those strings without the reader's PrewarmScope, and every glyph
  // would otherwise fault through SdCardFont::onGlyphMiss — one .cpfont file
  // open + seek + read per glyph, per redraw, through an 8-slot overflow ring
  // (#2725). One prewarm per string costs a single file open; re-measuring or
  // re-drawing resident glyphs is a RAM-only subset check. No-op for built-in
  // fonts.
  void ensureSdGlyphsResident(int fontId, const char* text, EpdFontFamily::Style style, bool metadataOnly) const;

  void freeBwBufferChunks();
  template <Color color>
  void drawPixelDither(int x, int y) const;
  template <Color color>
  void fillArc(int maxRadius, int cx, int cy, int xDir, int yDir) const;
  // Byte-aligned, orientation-specialized rectangle fill. Rotates the rect's
  // two opposing corners into physical-framebuffer space once, then walks each
  // physical row with head-mask / middle memset / tail-mask byte writes — no
  // per-pixel rotation, no per-pixel RMW.
  template <Color color>
  void fillRectImpl(int x, int y, int width, int height, DitherMode mode = DitherMode::Replace) const;

 public:
  explicit GfxRenderer(HalDisplay& halDisplay)
      : display(halDisplay), renderMode(BW), orientation(Portrait), fadingFix(false) {}
  ~GfxRenderer() { freeBwBufferChunks(); }

  // Setup
  void begin();  // must be called right after display.begin()
  void insertFont(int fontId, EpdFontFamily font);
  // Clears the flash-font map, any SD-font registration and the glyph fallback
  // registered for fontId.
  // Coupled to avoid dangling SdCardFont* in sdCardFonts_ when callers free
  // the underlying SdCardFont and forget the SD-side unregister.
  void removeFont(int fontId) {
    fontMap.erase(fontId);
    sdCardFonts_.erase(fontId);
    glyphFallbackIds_.erase(fontId);
    relinkGlyphFallbacks();
  }
  // fontId draws the glyphs it lacks from fallbackFontId, one glyph at a time.
  // Held by id: the link is remade whenever either font is inserted or removed,
  // so an SD font that is unloaded and reloaded never leaves a dangling pointer.
  // Removing fontId itself drops its registration; register again after reinserting it.
  void setGlyphFallbackFont(int fontId, int fallbackFontId);
  void setFontCacheManager(FontCacheManager* m) { fontCacheManager_ = m; }
  FontCacheManager* getFontCacheManager() const { return fontCacheManager_; }
  // Batch-prewarm CJK fallback glyphs for a screenful of static strings in ONE
  // SD pass. List screens redraw every visible row on each repaint; without an
  // up-front batch each row's draw prewarms per-string, and under heap
  // pressure (union merge disabled) each string evicts the previous one — SD
  // reads on every repaint forever. Call once when the screen's strings are
  // known (data load); later measures/draws become RAM-only subset hits.
  // No-op when nothing routes to an SD fallback.
  // The getter form fetches strings one at a time (allocation-free — callers
  // must NOT build a concatenated std::string: its bare-new growth aborts on
  // the heap-tight screens this exists for). A null getter result skips that
  // index.
  using TextGetter = const char* (*)(const void* ctx, uint32_t index);
  void prewarmFallbackText(int fontId, TextGetter getter, const void* ctx, uint32_t textCount,
                           EpdFontFamily::Style style = EpdFontFamily::REGULAR) const;
  bool isFontCacheScanning() const;
  const std::map<int, EpdFontFamily>& getFontMap() const { return fontMap; }
  void registerSdCardFont(int fontId, SdCardFont* font) { sdCardFonts_[fontId] = font; }
  const std::map<int, SdCardFont*>& getSdCardFonts() const { return sdCardFonts_; }
  bool isSdCardFont(int fontId) const { return sdCardFonts_.count(fontId) > 0; }
  // TTF (vector) fonts rendered via TtfEpdFont/FreeInkFont. Registered like an
  // ordinary EpdFontFamily (insertFont), plus tracked here so ensureSdCardFontReady()
  // rebuilds their per-page glyph set on demand — the eager analogue of the SD
  // font prewarm. The TtfEpdFont is owned by the caller (SdCardFontSystem).
  void registerTtfFont(int fontId, TtfEpdFont* font) { ttfFonts_[fontId] = font; }
  void unregisterTtfFont(int fontId) { ttfFonts_.erase(fontId); }
  const std::map<int, TtfEpdFont*>& getTtfFonts() const { return ttfFonts_; }
  // Register/clear size-matched CJK UI fallbacks (see fallbackFontMap_).
  // setFallbackFont maps a primary UI font id to an SD font id of the same size.
  void setFallbackFont(int primaryFontId, int fallbackFontId) { fallbackFontMap_[primaryFontId] = fallbackFontId; }
  void clearFallbackFonts() { fallbackFontMap_.clear(); }

  void setFontVariantProvider(const FontVariantProvider& provider) { fontVariantProvider_ = provider; }
  int resolveFontVariant(const int fontId, const float scale) const {
    return fontVariantProvider_.resolveFont(fontId, scale);
  }
  int resolveFontFamily(const uint32_t family, const float scale) const {
    return fontVariantProvider_.resolveFamily
               ? fontVariantProvider_.resolveFamily(fontVariantProvider_.ctx, family, scale)
               : 0;
  }
  // The smaller reader font that small caps draw their lowercase letters from, or 0
  // when there is none and they are scaled down from the full-size capitals.
  int smallCapsFontId(int fontId) const;
  // True when fontId is registered, loading it through the variant provider if needed.
  bool ensureFontLoaded(const int fontId) const {
    if (fontMap.count(fontId) != 0) return true;
    return fontVariantProvider_.load && fontVariantProvider_.load(fontVariantProvider_.ctx, fontId) &&
           fontMap.count(fontId) != 0;
  }
  // Ensure SD card font glyph data is loaded for the given text. Called from layout code
  // (which holds a const GfxRenderer&) before measuring word widths. Safe to call on non-SD fonts (no-op).
  // styleMask: bitmask of styles to prepare (bit 0=regular, 1=bold, 2=italic, 3=bold-italic).
  void ensureSdCardFontReady(int fontId, const char* utf8Text, uint8_t styleMask = 0x0F) const;
  // Packed variant for the paragraph layout path: each segment holds
  // consecutive NUL-terminated words (WordStore chunks), so a whole paragraph
  // is scanned without materializing per-word strings.
  void ensureSdCardFontReady(int fontId, const char* const* segments, const size_t* segmentLens, size_t segmentCount,
                             bool includeSpace, bool includeHyphen, uint8_t styleMask = 0x0F,
                             bool includeSmallCaps = false) const;

  // Orientation control (affects logical width/height and coordinate transforms)
  void setOrientation(const Orientation o) { orientation = o; }
  Orientation getOrientation() const { return orientation; }

  // Fading fix control
  void setFadingFix(const bool enabled) { fadingFix = enabled; }

  // Screen ops
  int getScreenWidth() const;
  int getScreenHeight() const;
  // Always returns logical UI units, independent of the render task's PhysicalScope.
  void tapToLogical(float nx, float ny, int& outX, int& outY) const;
  void displayBuffer(HalDisplay::RefreshMode refreshMode = HalDisplay::FAST_REFRESH) const;
  // One-shot: the next displayBuffer(), displayBufferAsync(), or
  // displayGrayscaleBase() call uses `mode`
  // instead of what its caller asked for, then the override clears itself.
  // Lets a closing overlay (the control center's refresh tile) hand a
  // ghost-cleanup waveform to the repaint of whatever screen is underneath,
  // which it cannot reach directly. A promotion only ever strengthens the
  // refresh: two pending promotions keep the stronger, and a caller that
  // already asks for a stronger mode keeps its own.
  void promoteNextRefresh(const HalDisplay::RefreshMode mode) const {
    promotedRefresh_ = promotedRefreshPending_ ? strongerRefresh(promotedRefresh_, mode) : mode;
    promotedRefreshPending_ = true;
  }
  // FULL_REFRESH < HALF_REFRESH < FAST_REFRESH in enum order: lower is stronger.
  static_assert(HalDisplay::FULL_REFRESH < HalDisplay::HALF_REFRESH &&
                    HalDisplay::HALF_REFRESH < HalDisplay::FAST_REFRESH,
                "strongerRefresh() relies on RefreshMode ordering FULL < HALF < FAST");
  static HalDisplay::RefreshMode strongerRefresh(const HalDisplay::RefreshMode a, const HalDisplay::RefreshMode b) {
    return a < b ? a : b;
  }
  // Drops a pending promotion (the sleep screen paints its own refresh).
  void cancelPromotedRefresh() const {
    promotedRefreshPending_ = false;
    transientPromotionPending_ = false;
  }
  bool hasPromotedRefresh() const { return promotedRefreshPending_; }
  // Promote the real paint that follows an interim frame: if the next frame
  // shown is a displayTransient() one, it arms promoteNextRefresh(mode); a real
  // paint before that drops this instead. For a screen change whose promotion
  // the old screen already spent on its own clean exit.
  void promoteAfterTransient(const HalDisplay::RefreshMode mode) const {
    transientPromotion_ = mode;
    transientPromotionPending_ = true;
  }
  // displayBuffer() for an interim frame that the screen's real paint will replace
  // (popups, loading progress, image placeholders): sends `refreshMode` as asked and
  // leaves a pending promotion for that real paint instead of spending it here.
  void displayTransient(HalDisplay::RefreshMode refreshMode = HalDisplay::FAST_REFRESH) const;
  // Non-blocking refresh: starts the waveform and returns so CPU work (e.g.
  // grayscale strip rendering) can overlap the panel's refresh time. The
  // framebuffer must stay untouched until waitRefreshComplete(). Falls back to
  // a blocking refresh when fadingFix is enabled or the panel lacks deferral
  // support. See HalDisplay::displayBufferAsync for the baseline contract.
  void displayBufferAsync(HalDisplay::RefreshMode refreshMode = HalDisplay::FAST_REFRESH) const;
  void waitRefreshComplete() const;
  // True when displayBufferAsync() genuinely overlaps: panel defers and
  // fadingFix isn't forcing the blocking path. Callers can skip overlap
  // scaffolding (e.g. whole-plane grayscale buffers) when false.
  bool supportsAsyncRefresh() const;
  // When checking stripUploads, pass the grayscale mode used for the planes.
  HalDisplay::GrayscaleCapabilities grayscaleCapabilities(
      HalDisplay::GrayscaleMode mode = HalDisplay::GrayscaleMode::Overlay) const;
  // Only pixels inside this screen rectangle may have changed since the last display.
  void displayWindow(int x, int y, int width, int height) const;
  // Repaint a B/W rectangle over retained gray pixels; false means the caller must use its normal paint.
  bool displayRetainedGrayscaleOverlay(int x, int y, int width, int height, bool restore = false) const;
  void invertScreen() const;
  void clearScreen(uint8_t color = 0xFF) const;
  void getOrientedViewableTRBL(int* outTop, int* outRight, int* outBottom, int* outLeft) const;

  // Tiled grayscale strip target. While active, drawPixel() and clearScreen()
  // operate on `scratch` (panelWidthBytes * stripRows bytes, holding physical
  // rows [stripY0, stripY0 + stripRows)) instead of the framebuffer; pixels
  // whose physical row falls outside the band are clipped. The clip is applied
  // after the orientation rotate, so it is orientation-agnostic. Used to render
  // grayscale planes band-by-band without a full second buffer.
  void beginStripTarget(uint8_t* scratch, int stripY0, int stripRows) const;
#ifdef BOARD_HAS_PSRAM
  // Caller owns both equally sized targets until endStripTarget(). Text-only passes.
  void beginGrayPairTarget(uint8_t* lsb, uint8_t* msb, int rows) const;
#endif
  void endStripTarget() const;

  // Band culling for tiled grayscale. Takes a glyph bounding box in logical
  // screen coords and returns false only when a strip is active AND the box's
  // physical y-extent lies entirely outside the active band, letting callers
  // skip an expensive bitmap decode. Returns true when no strip is active.
  // Corners are rotated to physical, so it is orientation-aware.
  bool glyphIntersectsStrip(int x0, int y0, int x1, int y1) const;

  // Active pixel-write target for raw writers (DirectPixelWriter) that bypass
  // drawPixel for speed. When a strip target is active these return the band
  // scratch plus its physical-row origin and extent; otherwise the full
  // framebuffer ([0, panelHeight)). Writers subtract the origin and clip to the
  // extent, so they honor tiled-grayscale banding without per-pixel method calls.
  uint8_t* getWriteTarget() const { return _stripActive ? _stripBuf : frameBuffer; }
  int getWriteOriginY() const { return _stripActive ? _stripY0 : 0; }
  int getWriteRows() const { return _stripActive ? _stripRows : panelHeight; }

  // Drawing
  // UI drawing clip in logical coordinates; independent of panel orientation.
  std::array<int, 4> getClipRect() const {
    if (uiScaleActive_) {
      return {lp(clipLeft_), lp(clipTop_), lp(clipRight_ - clipLeft_), lp(clipBottom_ - clipTop_)};
    }
    return {clipLeft_, clipTop_, clipRight_ - clipLeft_, clipBottom_ - clipTop_};
  }
  void setClipRect(int x, int y, int width, int height) const {
    if (uiScaleActive_) spRect(x, y, width, height);
    clipLeft_ = x;
    clipTop_ = y;
    clipRight_ = x + width;
    clipBottom_ = y + height;
  }
  void drawPixel(int x, int y, bool state = true) const;
  // Draw glyph ink with clipping and orientation resolved once per glyph.
  void drawGlyphBitmap(const uint8_t* bitmap, int width, int height, const glyphBitmap::Frame& frame, bool twoBit,
                       RenderMode mode, bool state) const;
  void drawLine(int x1, int y1, int x2, int y2, bool state = true) const;
  void drawLine(int x1, int y1, int x2, int y2, int lineWidth, bool state) const;
  void drawArc(int maxRadius, int cx, int cy, int xDir, int yDir, int lineWidth, bool state) const;
  void drawRect(int x, int y, int width, int height, bool state = true) const;
  void drawRect(int x, int y, int width, int height, int lineWidth, bool state) const;
  void drawRoundedRect(int x, int y, int width, int height, int lineWidth, int cornerRadius, bool state) const;
  void drawRoundedRect(int x, int y, int width, int height, int lineWidth, int cornerRadius, bool roundTopLeft,
                       bool roundTopRight, bool roundBottomLeft, bool roundBottomRight, bool state) const;
  void maskRoundedRectOutsideCorners(int x, int y, int width, int height, int radius, Color color = Color::White) const;
  void fillRect(int x, int y, int width, int height, bool state = true) const;
  // PreserveInk adds the pattern's black pixels without clearing existing ink.
  void fillRectDither(int x, int y, int width, int height, Color color, DitherMode mode = DitherMode::Replace) const;
  void fillRoundedRect(int x, int y, int width, int height, int cornerRadius, Color color) const;
  void fillRoundedRect(int x, int y, int width, int height, int cornerRadius, bool roundTopLeft, bool roundTopRight,
                       bool roundBottomLeft, bool roundBottomRight, Color color) const;
  void drawImage(const uint8_t bitmap[], int x, int y, int width, int height) const;
  void drawIcon(const uint8_t bitmap[], int x, int y, int size) const;
#if CROSSPOINT_HIRES_UI_ICONS
  // Under a UI scale, drawIcon and drawMask draw an icon's hi-res artwork when
  // the table has it. The table must outlive the renderer.
  void setHiResIcons(const HiResIcon* icons, size_t count) {
    hiResIcons_ = icons;
    hiResIconCount_ = count;
  }
#endif
#if CROSSPOINT_GRAY_UI
  // Draw a 1-bit mask (row-major, MSB first, natural orientation) scaled to
  // width x height at (x, y). `inkIsZero` says which bit value is ink; black
  // false draws the ink white. Scaling is bilinear, so curves and diagonals
  // stay even at the board's UI scale.
  void drawMask(const uint8_t* bits, int srcWidth, int srcHeight, bool inkIsZero, int x, int y, int width, int height,
                bool black = true) const;
#endif
  // Board UI scale (BoardProfile::uiScale). While active, every public draw
  // and measure call takes and returns logical coordinates, multiplied by the
  // scale on the way to the panel; glyphs, icons and bitmaps are drawn at
  // physical resolution. 1.0 (every board but the dense ones) is the identity.
  static float uiScale() { return uiScale_; }
  // Converts a rect in the caller's units to physical pixels (unchanged when
  // no UI scale is active).
  // A scaled board changes uiScaleActive_ at run time.
  // cppcheck-suppress functionStatic
  void physicalRect(int& x, int& y, int& width, int& height) const {
    if (uiScaleActive_) spRect(x, y, width, height);
  }
  // While alive, this task's drawing calls take and return physical pixels. Scaled public
  // calls use it so their implementation is not scaled again; callers use it
  // for content that already is panel pixels: book images, XTC pages, sleep
  // and BMP images.
  struct PhysicalScope {
#if CROSSPOINT_UI_SCALE
    const bool previous = uiScaleActive_;
    explicit PhysicalScope(const GfxRenderer&) { uiScaleActive_ = false; }
    ~PhysicalScope() { uiScaleActive_ = previous; }
#else
    explicit PhysicalScope(const GfxRenderer&) {}
#endif
  };
  // A bitmap's size in the caller's units: its pixels are physical, so under
  // UI scale it covers fewer logical units.
  // A scaled board changes uiScaleActive_ at run time.
  // cppcheck-suppress functionStatic
  int bitmapWidth(const Bitmap& bitmap) const { return uiScaleActive_ ? lp(bitmap.getWidth()) : bitmap.getWidth(); }
  // cppcheck-suppress functionStatic
  int bitmapHeight(const Bitmap& bitmap) const { return uiScaleActive_ ? lp(bitmap.getHeight()) : bitmap.getHeight(); }
  bool drawBitmap(const Bitmap& bitmap, int x, int y, int maxWidth, int maxHeight, float cropX = 0, float cropY = 0,
                  bool whiteAsTransparent = false) const;
  bool drawBitmap1Bit(const Bitmap& bitmap, int x, int y, int maxWidth, int maxHeight) const;
  // Counter-invert content images in the logical framebuffer so output-level
  // dark mode leaves their original polarity unchanged.
  void preserveImagePolarity(int x, int y, int width, int height) const;
  void fillPolygon(const int* xPoints, const int* yPoints, int numPoints, bool state = true) const;

  // Snapshot / restore a screen-coordinate framebuffer region (byte-aligned in
  // panel memory). readFramebufferRegion returns the bytes written to dst, or
  // 0 when the region is empty, offscreen, or exceeds dstCapacity. Pass the
  // same rectangle to writeFramebufferRegion to restore the saved pixels.
  // Enables partial-repaint patterns (e.g. moving a selection highlight)
  // without re-rendering the whole page.
  size_t readFramebufferRegion(int x, int y, int w, int h, uint8_t* dst, size_t dstCapacity) const;
  void writeFramebufferRegion(int x, int y, int w, int h, const uint8_t* src);

  // Text
  // Layout may use advance-only SD font tables; rendered measurement includes kerning and ligatures.
  enum class TextMeasureMode { Layout, Rendered };
  int getTextWidth(int fontId, const char* text, EpdFontFamily::Style style = EpdFontFamily::REGULAR,
                   BidiUtils::BidiBaseDir baseDir = BidiUtils::BidiBaseDir::AUTO) const;
  void drawCenteredText(int fontId, int y, const char* text, bool black = true,
                        EpdFontFamily::Style style = EpdFontFamily::REGULAR,
                        BidiUtils::BidiBaseDir baseDir = BidiUtils::BidiBaseDir::AUTO) const;
  void drawText(int fontId, int x, int y, const char* text, bool black = true,
                EpdFontFamily::Style style = EpdFontFamily::REGULAR,
                BidiUtils::BidiBaseDir baseDir = BidiUtils::BidiBaseDir::AUTO, int8_t tracking = 0) const;

  // A word as layout measured it: `text` is its logical form, which picks the
  // font as for any string, and `display` the form resolveForDisplay() made
  // of it, or nullptr when it made none. The overloads taking one draw and
  // measure a display form without shaping again, so a page turn draws what
  // layout measured; without one they resolve `text` like any string.
  struct LaidOutText {
    const char* text;
    const char* display;
  };
  void drawText(int fontId, int x, int y, const LaidOutText& text, bool black = true,
                EpdFontFamily::Style style = EpdFontFamily::REGULAR,
                BidiUtils::BidiBaseDir baseDir = BidiUtils::BidiBaseDir::AUTO, int8_t tracking = 0) const;
  // Draws one glyph at scale256/256 of its size with its baseline at baselineY (drop caps).
  // Outlines are bilinearly resampled from the font bitmap, so no larger font is loaded,
  // and drawn as gray levels so the gray passes anti-alias them.
  // Returns the scaled advance in pixels.
  int drawScaledCodepoint(int fontId, uint32_t cp, EpdFontFamily::Style style, int x, int baselineY,
                          int scale256) const;
  // Unscaled metrics for laying out drawScaledCodepoint: advance (12.4 fixed point) and top bearing.
  bool getCodepointMetrics(int fontId, uint32_t cp, EpdFontFamily::Style style, int32_t& advanceFP, int& top) const;
  int getSpaceWidth(int fontId, EpdFontFamily::Style style = EpdFontFamily::REGULAR) const;
  /// Returns the total inter-word advance: fp4::toPixel(spaceAdvance + kern(leftCp,' ') + kern(' ',rightCp)).
  /// Using a single snap avoids the +/-1 px rounding error that arises when space advance and kern are
  /// snapped separately and then added as integers.
  int getSpaceAdvance(int fontId, uint32_t leftCp, uint32_t rightCp, EpdFontFamily::Style style) const;
  /// Returns kerning plus optional tracking between two adjacent codepoints.
  int getKerning(int fontId, uint32_t leftCp, uint32_t rightCp, EpdFontFamily::Style style, int8_t tracking = 0) const;
  int getTextAdvanceX(int fontId, const char* text, EpdFontFamily::Style style, int8_t tracking = 0,
                      BidiUtils::BidiBaseDir baseDir = BidiUtils::BidiBaseDir::AUTO,
                      TextMeasureMode mode = TextMeasureMode::Layout) const;
  int getTextAdvanceX(int fontId, const LaidOutText& text, EpdFontFamily::Style style, int8_t tracking = 0,
                      BidiUtils::BidiBaseDir baseDir = BidiUtils::BidiBaseDir::AUTO,
                      TextMeasureMode mode = TextMeasureMode::Layout) const;

  // The form getTextAdvanceX measures a complex-script `text` in: shaped
  // glyph tokens (ShapingTokens.h), or reordered vowel signs when the font
  // cannot shape. A font that shapes but could not shape `text` just now
  // (e.g. memory ran short) gets the unshaped form, so the page draws the width
  // layout measured. Returns false, leaving `out` untouched, when `text`
  // draws as it is: a font that cannot shape needs no reordering, or the font
  // does not draw the script. Tied to this font and style; layout stores it
  // in the page cache as a LaidOutText display form.
  bool resolveForDisplay(int fontId, const char* text, EpdFontFamily::Style style, std::string& out) const;

  // While one of these is alive, repeated runs shape once (see
  // ComplexShaper::beginMemo). Scope it to a paragraph's layout.
  class ShapingMemoScope {
    const bool enabled;

   public:
    explicit ShapingMemoScope(bool enabled = true);
    ~ShapingMemoScope();
    ShapingMemoScope(const ShapingMemoScope&) = delete;
    ShapingMemoScope& operator=(const ShapingMemoScope&) = delete;
  };

 private:
  // drawText and getTextAdvanceX once `text` is the visual stream (bidi
  // resolved, complex scripts shaped) and `resolvedFontId` the font it draws in.
  // `shapedText`: `text` may hold shaping tokens; other text skips token handling.
  void drawVisualText(int fontId, int resolvedFontId, int x, int y, const char* text, bool shapedText, bool black,
                      EpdFontFamily::Style style, int8_t tracking) const;
  int measureVisualText(int resolvedFontId, const char* text, bool shapedText, EpdFontFamily::Style style,
                        int8_t tracking, TextMeasureMode mode) const;

 public:
  int getFontAscenderSize(int fontId) const;
  int getLineHeight(int fontId) const;
  // Explicit line spacing scales font size; the one-argument form returns font metrics.
  int getLineHeight(int fontId, float compression) const;
  std::string truncatedText(int fontId, const char* text, int maxWidth,
                            EpdFontFamily::Style style = EpdFontFamily::REGULAR) const;
  /// Word-wrap \p text into at most \p maxLines lines, each no wider than
  /// \p maxWidth pixels. Overflowing words and excess lines are UTF-8-safely
  /// truncated with an ellipsis (U+2026).
  std::vector<std::string> wrappedText(int fontId, const char* text, int maxWidth, int maxLines,
                                       EpdFontFamily::Style style = EpdFontFamily::REGULAR) const;

  // Helper for drawing rotated text (90 degrees clockwise, for side buttons)
  void drawTextRotated90CW(int fontId, int x, int y, const char* text, bool black = true,
                           EpdFontFamily::Style style = EpdFontFamily::REGULAR) const;
  int getTextHeight(int fontId) const;

#if CROSSPOINT_GRAY_UI
  // Gray frame: between begin and end, drawing goes to the framebuffer as
  // usual. The extra plane records gray edges for text, icons and corners.
  // begin returns false when the panel takes no 16-level image or the buffers
  // cannot be allocated. A frame drawn over the last gray one, without
  // clearScreen(), keeps the levels of what it does not redraw.
  bool beginGrayFrame() const;
  void endGrayFrame() const { grayFrameActive_ = false; }
  bool grayFrameActive() const { return grayFrameActive_; }
  // Show a still picture in the panel's 16 levels, placed as drawBitmap()
  // places it, in one clean frame of the panel's own table (smooth levels; a
  // still does not mind that they pass through black). The levels come from
  // the bitmap itself when it has 8 or more bits per pixel, else from the
  // 8-bit gray copy stored after it. False, with nothing shown, when there is
  // neither or the panel takes no 16-level image; the bitmap's read position
  // is then undefined (rewindToData() before drawing it another way).
  bool displayGray16Bitmap(const Bitmap& bitmap, int x, int y, int maxWidth, int maxHeight, float cropX = 0,
                           float cropY = 0) const;
#else
  static constexpr bool grayFrameActive() { return false; }
#endif

  // Grayscale functions
  void setRenderMode(RenderMode mode);
  RenderMode getRenderMode() const { return renderMode; }
  // Settle the full frame after displaying the B/W base and before writing
  // the grayscale planes (no-op on X4).
  void preconditionGrayscale() const;
  // Display the framebuffer as the base frame for a grayscale overlay that
  // follows (X3: OEM differential base waveform; others: plain display with
  // `fallback`).
  void displayGrayscaleBase(HalDisplay::RefreshMode fallback = HalDisplay::HALF_REFRESH) const;
  bool displayGrayscaleBase(HalDisplay::GrayscaleMode mode,
                            HalDisplay::RefreshMode fallback = HalDisplay::HALF_REFRESH) const;
  void copyGrayscaleLsbBuffers() const;
  void copyGrayscaleMsbBuffers() const;
  void displayGrayBuffer() const;
  // idleWork: see HalDisplay::displayGrayBuffer().
  void displayGrayBuffer(void (*idleWork)(void* ctx), void* ctx) const;
  // Active input encoding, used when drawing monochrome overlays into planes.
  bool grayPlanesAreAbsolute() const { return absoluteGrayPlanes; }
  // B/W pass: draw 2-bit image pixels as a 2x2 ordered dither instead of
  // "any ink is black". Only for pages that get no image grayscale pass,
  // because overlay gray planes expect every gray pixel black in the base.
  void setDitherImagesInBw(bool enabled) { ditherImagesInBw = enabled; }
  bool imagesDitheredInBw() const { return ditherImagesInBw; }

  // Tiled grayscale (X4): stream one band of a plane straight to controller RAM
  // from `scratch` (panelWidthBytes * numRows, physical rows [yStart, yStart+
  // numRows)), bypassing the framebuffer. Check grayscaleCapabilities(mode).stripUploads
  // with the same grayscale mode used for the planes.
  void writeGrayscalePlaneStrip(bool lsbPlane, const uint8_t* scratch, int yStart, int numRows) const;
  bool storeBwBuffer();  // Returns true if buffer was stored successfully
  // Restore and free the stored buffer. resyncPanelBaseline rewrites the
  // controller's differential baseline to the restored frame — correct after
  // a grayscale render (the glass matches the stored BW plane), WRONG when
  // the glass shows content painted after the store (overlay chrome): the
  // next differential would treat that content as already erased and leave
  // it on the glass. Such callers pass false so the baseline keeps tracking
  // what was last pushed.
  void restoreBwBuffer(bool resyncPanelBaseline = true);
  // Free a stored buffer without restoring it (the page under it changed).
  void discardStoredBwBuffer() { freeBwBufferChunks(); }
  void cleanupGrayscaleWithFrameBuffer() const;

  // Font helpers
  const uint8_t* getGlyphBitmap(const GlyphBitmapSource& source, const EpdGlyph* glyph) const;

  // Lend the 48 KB framebuffer's bytes to a memory-hungry phase (chapter
  // builds) WITHOUT freeing the allocation, so it never moves and repeated
  // loans cannot fragment the heap. Between release and restore NOTHING may
  // draw or display — the panel keeps showing its last refreshed image. The
  // lent bytes are published via buildscratch::claim() for consumers like
  // InflateStream. restore returns the buffer white, so the caller must
  // redraw the full screen; it cannot fail (no allocation involved).
  void releaseFrameBufferForBuild();
  bool restoreFrameBufferAfterBuild();
  bool hasFrameBuffer() const { return frameBuffer != nullptr; }
  // Bumped by every loan. A loan returns the buffer white, so a caller that ran code which may lend
  // (e.g. a background chapter-build step) compares this to know the page it drew is gone.
  uint32_t frameBufferLoanCount() const { return frameBufferLoans; }

  // RAII form of the loan above, for blocking build regions with early-return
  // error paths: restores on scope exit (or explicitly via end()). Display the
  // popup/screen the panel should hold BEFORE constructing one. Constructing
  // while the framebuffer is already lent yields an inert loan (nesting-safe).
  class FrameBufferLoan {
   public:
    explicit FrameBufferLoan(GfxRenderer& renderer);
    ~FrameBufferLoan() { end(); }
    void end();
    FrameBufferLoan(const FrameBufferLoan&) = delete;
    FrameBufferLoan& operator=(const FrameBufferLoan&) = delete;

   private:
    GfxRenderer& renderer_;
    bool active_ = false;
  };

  // Low level functions
  uint8_t* getFrameBuffer() const;
  size_t getBufferSize() const;
  uint16_t getDisplayWidth() const { return panelWidth; }
  uint16_t getDisplayHeight() const { return panelHeight; }
  uint16_t getDisplayWidthBytes() const { return panelWidthBytes; }

  // Region cache: take a logical (orientation-aware) rect, hit the framebuffer
  // bytes that the rect can have touched, and pump them in or out of a caller-
  // supplied buffer. Used by HomeActivity to snapshot just the cover tile
  // (~16 KB in Portrait) instead of cloning the entire 48 KB framebuffer.
  //
  // getRegionByteSize: required buffer length for the rect at current orientation.
  // copyRegionToBuffer / copyBufferToRegion: false if `bufSize` is smaller than that.
  size_t getRegionByteSize(int logicalX, int logicalY, int logicalW, int logicalH) const;
  bool copyRegionToBuffer(int logicalX, int logicalY, int logicalW, int logicalH, uint8_t* buf, size_t bufSize) const;
  bool copyBufferToRegion(int logicalX, int logicalY, int logicalW, int logicalH, const uint8_t* buf,
                          size_t bufSize) const;
};
