#pragma once

#include <EpdFontFamily.h>

#include <cstdint>
#include <map>

class FontDecompressor;
class SdCardFont;
class TtfEpdFont;

class FontCacheManager {
 public:
  FontCacheManager(const std::map<int, EpdFontFamily>& fontMap, const std::map<int, SdCardFont*>& sdCardFonts,
                   const std::map<int, TtfEpdFont*>& ttfFonts);

  void setFontDecompressor(FontDecompressor* d);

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
  enum class PrewarmMode : uint8_t {
    Page,
    Incremental,
#ifdef BOARD_HAS_PSRAM
    PageWithSdAccumulation,
#endif
  };
  bool prewarmCache(int fontId, const char* utf8Text, uint8_t styleMask = 0x0F,
                    PrewarmMode mode = PrewarmMode::Incremental);
  // Recommended lookahead depth for idle prewarming. TTF fonts on PSRAM
  // accumulate glyphs across multiple pages; single-page SD fonts use 1.
  int getIdleLookaheadPages(int fontId) const;
  void resetStats();

  // Scan-mode API: called by GfxRenderer::drawText() during scan pass
  bool isScanning() const;
  void recordText(const char* text, int fontId, EpdFontFamily::Style style);

  // The FontDecompressor pointer, needed by GfxRenderer::getGlyphBitmap()
  FontDecompressor* getDecompressor() const { return fontDecompressor_; }

  // RAII scope for two-pass prewarm pattern
  class PrewarmScope {
   public:
    explicit PrewarmScope(FontCacheManager& manager, PrewarmMode mode);
    ~PrewarmScope();
    bool endScanAndPrewarm();
    PrewarmScope(PrewarmScope&& other) noexcept;
    PrewarmScope& operator=(PrewarmScope&&) = delete;
    PrewarmScope(const PrewarmScope&) = delete;
    PrewarmScope& operator=(const PrewarmScope&) = delete;

   private:
    FontCacheManager* manager_;
    bool active_ = true;
    PrewarmMode mode_;
  };
  PrewarmScope createPrewarmScope(PrewarmMode mode = PrewarmMode::Page);

 private:
  ReleaseCallback releaseCb_ = nullptr;
  void* releaseCtx_ = nullptr;
  const std::map<int, EpdFontFamily>& fontMap_;
  const std::map<int, SdCardFont*>& sdCardFonts_;
  // Read only when CROSSPOINT_VECTOR_FONTS is on (PSRAM boards).
  [[maybe_unused]] const std::map<int, TtfEpdFont*>& ttfFonts_;
  FontDecompressor* fontDecompressor_ = nullptr;

  enum class ScanMode : uint8_t { None, Scanning };
  ScanMode scanMode_ = ScanMode::None;

  // A render pass touches at most a handful of font ids. Codepoints are packed
  // with a compact font slot and resolved style, then grouped for prewarming.
  static constexpr uint8_t MAX_SCAN_FONTS = 4;
  static constexpr uint16_t MAX_SCAN_CODEPOINTS = 512;
  static constexpr uint8_t SCAN_STYLE_SHIFT = 21;
  static constexpr uint8_t SCAN_FONT_SHIFT = SCAN_STYLE_SHIFT + 2;
  static constexpr uint32_t SCAN_CODEPOINT_MASK = (1U << SCAN_STYLE_SHIFT) - 1;
  static constexpr uint8_t SCAN_GROUP_COUNT = MAX_SCAN_FONTS * 4;

  uint8_t resolveScanStyle(int fontId, EpdFontFamily::Style style) const;
  int scanFontIds_[MAX_SCAN_FONTS] = {};
  uint32_t scanCodepoints_[MAX_SCAN_CODEPOINTS + 1] = {};
  uint16_t scanGroupCounts_[SCAN_GROUP_COUNT] = {};
  uint16_t scanCodepointCount_ = 0;
  uint8_t scanFontCount_ = 0;
  bool scanOverflowWarned_ = false;
};
