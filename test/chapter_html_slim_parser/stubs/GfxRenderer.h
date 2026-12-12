#pragma once

#include <EpdFontFamily.h>
#include <GfxRenderer/FontVariantProvider.h>
#include <ShapingTokens.h>
#include <Utf8.h>

#include <algorithm>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <vector>

namespace BidiUtils {
enum class BidiBaseDir : signed char { AUTO = -1, LTR = 0, RTL = 1 };
}

enum Color : uint8_t { Clear = 0x00, White = 0x01, LightGray = 0x05, DarkGray = 0x0A, Black = 0x10 };

class GfxRenderer {
 public:
  int boldGlyphAdvance = 8;
  int boldGlyphTop = 10;
  int boldGlyphHeight = 10;
  int uppercaseGlyphTop = 10;
  mutable size_t fontPreparations = 0;
  mutable size_t inkMeasurements = 0;
  std::function<void()> onFontPrepare;
  enum class TextMeasureMode { Layout, Rendered };
  enum RenderMode { BW, GRAYSCALE_LSB, GRAYSCALE_MSB };
  RenderMode renderMode = BW;
  bool absoluteGrayPlanes = false;
  RenderMode getRenderMode() const { return renderMode; }
  bool grayPlanesAreAbsolute() const { return absoluteGrayPlanes; }
  // The fixture has no framebuffer to lend; image probes run as without a loan.
  class FrameBufferLoan {
   public:
    explicit FrameBufferLoan(GfxRenderer&) {}
    void end() {}
  };
  // Fixture metrics: every glyph is 8 px wide, a space is 4 px, kerning is zero.
  static int trackingBetween(uint32_t left, uint32_t right, int8_t tracking) {
    return left == 0 || left == ' ' || right == ' ' ? 0 : tracking;
  }
  bool isFontCacheScanning() const { return false; }
  // Active gray strip band as a logical rectangle [x0, x1) x [y0, y1). Unset, it
  // matches everything, as the real renderer does outside strip mode.
  struct StripBand {
    int x0, y0, x1, y1;
  };
  std::optional<StripBand> strip;
  bool glyphIntersectsStrip(int x0, int y0, int x1, int y1) const {
    return !strip || !(x1 < strip->x0 || x0 >= strip->x1 || y1 < strip->y0 || y0 >= strip->y1);
  }
  mutable int lastLineY = -1;
  mutable int drawnLineCount = 0;
  struct RectDraw {
    int x;
    int y;
    int width;
    int height;
  };
  mutable std::vector<RectDraw> rectFills;
  void drawLine(int, int y, int, int, int, bool) const {
    lastLineY = y;
    ++drawnLineCount;
  }
  mutable std::string boxPaints;
  void fillRect(int x, int y, int width, int height, bool = true) const {
    boxPaints += 'b';
    rectFills.push_back({x, y, width, height});
  }
  void fillRectDither(int, int, int, int, Color) const { boxPaints += 's'; }
  // Fixture glyphs: 8 px advance, capitals 10 px tall.
  int drawScaledCodepoint(int, uint32_t, EpdFontFamily::Style, int, int, int scale256) const {
    return 8 * scale256 / 256;
  }
  bool getCodepointMetrics(int, uint32_t, EpdFontFamily::Style, int32_t& advanceFP, int& top) const {
    advanceFP = 8 << 4;
    top = 10;
    return true;
  }
  bool getCodepointMetrics(int, uint32_t cp, EpdFontFamily::Style style, int32_t& advanceFP, int& top, int& height,
                           int& left, int& width) const {
    advanceFP = 8 << 4;
    top = (style & EpdFontFamily::BOLD) != 0 ? boldGlyphTop : cp == 'A' ? uppercaseGlyphTop : 10;
    height = (style & EpdFontFamily::BOLD) != 0 ? boldGlyphHeight : cp == 'g' ? 13 : 10;
    left = 0;
    width = 8;
    return true;
  }
  struct LaidOutText {
    const char* text;
    const char* display;
  };
  bool extendTextInkBounds(int, int y, const LaidOutText& text, EpdFontFamily::Style style, BidiUtils::BidiBaseDir,
                           int& top, int& bottom) const {
    ++inkMeasurements;
    const auto* cursor = reinterpret_cast<const unsigned char*>(text.display ? text.display : text.text);
    shaping::PendingGlyph position;
    while (const auto cp = utf8NextCodepoint(&cursor)) {
      if (text.display && position.consume(cp)) continue;
      const auto upper = (style & EpdFontFamily::SMALL_CAPS) ? utf8SmallCapsUpper(cp) : cp;
      const int scale = (style & (EpdFontFamily::SUP | EpdFontFamily::SUB)) ? 2 : (cp != upper ? 3 : 4);
      int32_t advance;
      int bearing, height, left, width;
      getCodepointMetrics(0, upper, style, advance, bearing, height, left, width);
      const int dy = scale == 2 ? position.dy / 2 : (scale == 3 ? 0 : position.dy);
      const int glyphY = y + 12 + dy - bearing * scale / 4;
      top = std::min(top, glyphY - 1);
      bottom = std::max(bottom, glyphY + (height * scale + 3) / 4 + 1);
      position.reset();
    }
    return true;
  }
  struct TextDraw {
    int x;
    std::string text;
    EpdFontFamily::Style style;
    BidiUtils::BidiBaseDir direction;
  };
  // Every string drawText received, in order (a laid-out word's display form when it has one).
  mutable std::vector<TextDraw> textDraws;
  void drawText(int, int x, int, const char* text, bool, EpdFontFamily::Style style,
                BidiUtils::BidiBaseDir direction = BidiUtils::BidiBaseDir::AUTO, int8_t = 0) const {
    textDraws.push_back({x, text, style, direction});
  }
  void drawText(int font, int x, int y, const LaidOutText& text, bool black, EpdFontFamily::Style style,
                BidiUtils::BidiBaseDir baseDir = BidiUtils::BidiBaseDir::AUTO, int8_t tracking = 0) const {
    drawText(font, x, y, text.display ? text.display : text.text, black, style, baseDir, tracking);
  }
  int getTextWidth(int font, const char* text, EpdFontFamily::Style style,
                   BidiUtils::BidiBaseDir = BidiUtils::BidiBaseDir::AUTO) const {
    return getTextAdvanceX(font, text, style);
  }
  int getScreenWidth() const { return 480; }
  int getScreenHeight() const { return 800; }
  std::map<int, int> fontLineHeights;
  std::map<int, float> fontSizePixels;
  std::map<int, int> fontAscenders;
  int getLineHeight(int fontId) const {
    const auto found = fontLineHeights.find(fontId);
    return found == fontLineHeights.end() ? 16 : found->second;
  }
  int getLineHeight(int fontId, float compression) const {
    const auto found = fontSizePixels.find(fontId);
    const float size = found == fontSizePixels.end() ? getLineHeight(fontId) : found->second;
    return static_cast<int>(size * compression + 0.5f);
  }
  const std::map<int, EpdFontFamily>& getFontMap() const { return fontMap; }
  void setFontVariantProvider(const FontVariantProvider& provider) { fontVariantProvider_ = provider; }
  int resolveFontVariant(int fontId, float scale) const { return fontVariantProvider_.resolveFont(fontId, scale); }
  // Fixture small caps companion font (0 = none): small caps lowercase letters measure
  // smallCapsAdvance px from it, so layout widths change when it is used.
  int smallCapsCompanion = 0;
  int smallCapsAdvance = 8;
  int smallCapsFontId(int) const { return smallCapsCompanion; }
  bool ensureFontLoaded(int fontId) const {
    if (fontMap.count(fontId) != 0 || fontId == 0) return true;
    return fontVariantProvider_.load && fontVariantProvider_.load(fontVariantProvider_.ctx, fontId) &&
           fontMap.count(fontId) != 0;
  }
  // Fixture embedded fonts: family i resolves to 900000 + i * 1000 + scale * 100.
  std::vector<uint32_t> embeddedFamilies;
  int resolveFontFamily(uint32_t family, float scale) const {
    for (size_t i = 0; i < embeddedFamilies.size(); ++i) {
      if (embeddedFamilies[i] == family)
        return 900000 + static_cast<int>(i) * 1000 + static_cast<int>(scale * 100 + 0.5f);
    }
    return 0;
  }
  std::map<int, EpdFontFamily> fontMap;
  int getFontAscenderSize(int fontId) const {
    const auto found = fontAscenders.find(fontId);
    return found == fontAscenders.end() ? 12 : found->second;
  }
  int getSpaceWidth(int, EpdFontFamily::Style) const { return 4; }
  bool sdFont = false;
  mutable size_t coldMeasurements = 0;
  mutable std::set<std::tuple<int, uint8_t, uint32_t>> preparedAdvances;
  int getTextAdvanceX(int fontId, const char* text, EpdFontFamily::Style style, int8_t tracking = 0,
                      BidiUtils::BidiBaseDir = BidiUtils::BidiBaseDir::AUTO,
                      TextMeasureMode = TextMeasureMode::Layout) const {
    int width = 0;
    uint32_t previous = 0;
    while (const uint32_t cp = utf8NextCodepoint(reinterpret_cast<const uint8_t**>(&text))) {
      if (utf8IsCombiningMark(cp)) continue;
      const uint32_t measured = (style & EpdFontFamily::SMALL_CAPS) ? utf8SmallCapsUpper(cp) : cp;
      const bool fromCompanion = measured != cp && smallCapsCompanion != 0;
      const int measuredFont = fromCompanion ? smallCapsCompanion : fontId;
      if (sdFont && !preparedAdvances.count({measuredFont, static_cast<uint8_t>(style) & 3, measured})) {
        ++coldMeasurements;
      }
      const int advance = fromCompanion ? smallCapsAdvance : (style & EpdFontFamily::BOLD) ? boldGlyphAdvance : 8;
      width += advance + trackingBetween(previous, cp, tracking);
      previous = cp;
    }
    return width;
  }
  int getTextAdvanceX(int font, const LaidOutText& text, EpdFontFamily::Style style, int8_t tracking = 0,
                      BidiUtils::BidiBaseDir baseDir = BidiUtils::BidiBaseDir::AUTO,
                      TextMeasureMode mode = TextMeasureMode::Layout) const {
    return getTextAdvanceX(font, text.display ? text.display : text.text, style, tracking, baseDir, mode);
  }
  int getKerning(int, uint32_t left, uint32_t right, EpdFontFamily::Style, int8_t tracking = 0) const {
    return trackingBetween(left, right, tracking);
  }
  int getSpaceAdvance(int, uint32_t, uint32_t, EpdFontFamily::Style) const { return 4; }
  bool isSdCardFont(int) const { return sdFont; }
  void ensureSdCardFontReady(int fontId, const char* text, uint8_t mask, bool includeSmallCaps = false) const {
    const auto* cursor = reinterpret_cast<const uint8_t*>(text);
    while (const uint32_t cp = utf8NextCodepoint(&cursor)) {
      for (uint8_t style = 0; style < 4; ++style) {
        if (mask & (1 << style)) {
          preparedAdvances.emplace(fontId, style, cp);
          if (includeSmallCaps) preparedAdvances.emplace(fontId, style, utf8SmallCapsUpper(cp));
        }
      }
    }
  }
  void ensureSdCardFontReady(int fontId, const char* const* segments, const size_t* lengths, size_t count,
                             bool includeSpace, bool includeHyphen, uint8_t mask, bool includeSmallCaps = false) const {
    ++fontPreparations;
    if (onFontPrepare) onFontPrepare();
    for (size_t i = 0; i < count; ++i) {
      const char* word = segments[i];
      while (word < segments[i] + lengths[i]) {
        ensureSdCardFontReady(fontId, word, mask, includeSmallCaps);
        word += std::char_traits<char>::length(word) + 1;
      }
    }
    if (includeSpace) ensureSdCardFontReady(fontId, " ", mask);
    if (includeHyphen) ensureSdCardFontReady(fontId, "-", mask);
  }

  bool resolveForDisplay(int, const char*, EpdFontFamily::Style, std::string&) const { return false; }
  inline static unsigned shapingMemoStarts = 0;
  struct ShapingMemoScope {
    explicit ShapingMemoScope(bool enabled = true) {
      if (enabled) ++shapingMemoStarts;
    }
    ~ShapingMemoScope() {}
  };

 private:
  FontVariantProvider fontVariantProvider_;
};
