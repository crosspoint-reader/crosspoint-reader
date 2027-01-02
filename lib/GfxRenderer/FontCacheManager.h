#pragma once

#include <BookPunctuation.h>
#include <EpdFontFamily.h>
#include <FontScratch.h>
#include <PackedPlane.h>

#include <cstdint>
#include <map>

class SdCardFont;
class TtfEpdFont;

class FontCacheManager {
 public:
  FontCacheManager(const std::map<int, EpdFontFamily>& fontMap, const std::map<int, SdCardFont*>& sdCardFonts,
                   const std::map<int, TtfEpdFont*>& ttfFonts);

  void clearCache();
  // Release every rebuildable font cache while keeping the fonts loaded:
  //   * SD (.cpfont): mini glyph/kern arenas, ligature tables, overflow
  //     rings, advance tables (SdCardFont::releaseResidentCaches).
  //   * TTF (vector): byte arenas, glyph tables, and the lazy bold/italic
  //     FreeType faces (TtfEpdFont::releaseResidentCaches).
  // Everything faults back in on demand. For heap-critical transitions (e.g.
  // web-server + WiFi startup, image decode, dictionary, sleep).
  using ReleaseCallback = void (*)(void* ctx);
  void setReleaseCallback(ReleaseCallback cb, void* ctx) {
    releaseCb_ = cb;
    releaseCtx_ = ctx;
  }
  void releaseSdFontCaches();
  // The page that a turn will show next, drawn while the reader was idle. Freed with the caches above.
  PackedPlane& nextPage() { return nextPage_; }
  bool prewarmCache(int fontId, const char* utf8Text, uint8_t styleMask = 0x0F, bool accumulate = true);
  // Recommended lookahead depth for idle prewarming. TTF fonts on PSRAM
  // accumulate glyphs across multiple pages; single-page SD fonts use 1.
  int getIdleLookaheadPages(int fontId) const;

  // Scan-mode API: called by GfxRenderer::drawText() during scan pass
  bool isScanning() const;
  // Working memory for builtinFonts::setScratch().
  FontScratch* scratch() { return &scratch_; }
  void recordText(const char* text, int fontId, EpdFontFamily::Style style, bookPunctuation::Edges edges = {});

  // RAII scope for two-pass prewarm pattern
  class PrewarmScope {
   public:
    explicit PrewarmScope(FontCacheManager& manager, bool accumulate = false);
    ~PrewarmScope();
    bool endScanAndPrewarm();
    // End this page before drawing another one during the panel refresh.
    void finish();
    PrewarmScope(PrewarmScope&& other) noexcept;
    PrewarmScope& operator=(PrewarmScope&&) = delete;
    PrewarmScope(const PrewarmScope&) = delete;
    PrewarmScope& operator=(const PrewarmScope&) = delete;

   private:
    FontCacheManager* manager_;
    bool active_ = true;
    bool accumulate_ = false;
  };
  PrewarmScope createPrewarmScope(bool accumulate = false);

 private:
  void clearOtherCaches();
  PackedPlane nextPage_;
  ReleaseCallback releaseCb_ = nullptr;
  void* releaseCtx_ = nullptr;
  const std::map<int, EpdFontFamily>& fontMap_;
  const std::map<int, SdCardFont*>& sdCardFonts_;
  // Read only when CROSSPOINT_VECTOR_FONTS is on (PSRAM boards).
  [[maybe_unused]] const std::map<int, TtfEpdFont*>& ttfFonts_;

  // A render pass touches at most a handful of font ids. Codepoints are packed
  // with a compact font slot and resolved style, then grouped for prewarming.
  static constexpr uint8_t MAX_SCAN_FONTS = 4;
  static constexpr uint16_t MAX_SCAN_CODEPOINTS = FontScratch::MAX_CODES;
  static constexpr uint8_t SCAN_STYLE_SHIFT = 21;
  static constexpr uint8_t SCAN_FONT_SHIFT = SCAN_STYLE_SHIFT + 2;
  static constexpr uint32_t SCAN_CODEPOINT_MASK = (1U << SCAN_STYLE_SHIFT) - 1;
  static constexpr uint8_t SCAN_GROUP_COUNT = MAX_SCAN_FONTS * 4;

  uint8_t resolveScanStyle(int fontId, EpdFontFamily::Style style) const;
  int scanFontIds_[MAX_SCAN_FONTS] = {};
  FontScratch scratch_;  // The scanned codepoints, or the built-in fonts' working memory
  uint16_t scanGroupCounts_[SCAN_GROUP_COUNT] = {};
  uint16_t scanCodepointCount_ = 0;
  uint8_t scanFontCount_ = 0;
  bool scanOverflowWarned_ = false;
};
