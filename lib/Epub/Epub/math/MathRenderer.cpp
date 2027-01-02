#include "MathRenderer.h"

#if CROSSPOINT_MATHML

#include <EpdFontData.h>
#include <GfxRenderer.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <new>

#include "MathDraw.h"
#include "MathWord.h"

namespace {

constexpr int FALLBACK_EM = 24;

const EpdFontFamily* findFont(const GfxRenderer& renderer, const int fontId) {
  const auto& fonts = renderer.getFontMap();
  const auto it = fonts.find(fontId);
  return it == fonts.end() ? nullptr : &it->second;
}

// Font sizes are physical pixels; layout works in the renderer's logical ones.
float logicalEm(const EpdFontFamily& font) {
  const float size = font.getSizeInPixels() / GfxRenderer::uiScale();
  return size >= 4.0f ? size : static_cast<float>(FALLBACK_EM);
}

uint32_t mathFontKey = 0;

// The math font's glyphs are read from the SD card one by one while a chapter is laid
// out, and a formula asks for the same few (+ = ( ) and so on) again and again.
struct CachedGlyph {
  uint32_t cp = 0;  // 0: empty
  EpdGlyph glyph;
};
constexpr size_t GLYPH_CACHE_SIZE = 64;
// Allocated once when a math font is registered (about 1.3 KB), so it costs nothing without one.
CachedGlyph* glyphCache = nullptr;

const EpdGlyph* mathGlyph(const EpdFontFamily& family, const uint32_t cp, EpdGlyph& scratch) {
  if (!glyphCache) return family.getGlyphMetrics(cp, scratch, EpdFontFamily::REGULAR);
  CachedGlyph& slot = glyphCache[(cp ^ (cp >> 6) ^ (cp >> 12)) % GLYPH_CACHE_SIZE];
  if (slot.cp != cp) {
    const EpdGlyph* glyph = family.getGlyphMetrics(cp, scratch, EpdFontFamily::REGULAR);
    if (!glyph) return nullptr;
    slot.glyph = *glyph;
    slot.cp = cp;
  }
  return &slot.glyph;
}

class Canvas final : public MathCanvas {
 public:
  Canvas(const GfxRenderer& renderer, const int readerFontId) : renderer_(renderer), readerFontId_(readerFontId) {}
  void fillRect(const int x, const int y, const int width, const int height) override {
    renderer_.fillRect(x, y, width, height, true);
  }
  void glyph(const uint8_t font, const uint32_t cp, const uint8_t style, const int x, const int baselineY,
             const int scale256) override {
    const int fontId = font == MathWord::MathFont ? MathRenderer::MATH_FONT_ID : readerFontId_;
    renderer_.drawScaledCodepoint(fontId, cp, static_cast<EpdFontFamily::Style>(style & 3), x, baselineY, scale256);
  }
  // The scan before a page is drawn only collects glyphs for the font cache.
  bool drawsShapes() const override { return !renderer_.isFontCacheScanning(); }

 private:
  const GfxRenderer& renderer_;
  int readerFontId_;
};

}  // namespace

namespace MathRenderer {

uint32_t fontKey() { return mathFontKey; }

void setFontKey(const uint32_t key) {
  mathFontKey = key;
  if (key != 0 && !glyphCache) glyphCache = new (std::nothrow) CachedGlyph[GLYPH_CACHE_SIZE];
  if (glyphCache) std::fill_n(glyphCache, GLYPH_CACHE_SIZE, CachedGlyph{});
}

int Metrics::emPixels() const {
  const EpdFontFamily* font = findFont(renderer_, readerFontId_);
  return font ? static_cast<int>(lroundf(logicalEm(*font))) : FALLBACK_EM;
}

bool Metrics::glyph(const uint8_t font, const uint32_t cp, const uint8_t style, const int scale256, const bool anyFont,
                    MathGlyph& out) const {
  out = MathGlyph{};
  const bool mathFont = font == MathWord::MathFont;
  const EpdFontFamily* family = findFont(renderer_, mathFont ? MATH_FONT_ID : readerFontId_);
  if (!family) return anyFont;
  const auto fontStyle = static_cast<EpdFontFamily::Style>(style & 3);
  if (!anyFont && !family->hasCodepoint(cp, fontStyle)) return false;
  int drawScale = scale256;
  if (mathFont) {
    // The math font has one size; scale it to the reader font's.
    const EpdFontFamily* reader = findFont(renderer_, readerFontId_);
    const float readerEm = reader ? logicalEm(*reader) : static_cast<float>(FALLBACK_EM);
    drawScale = static_cast<int>(lroundf(static_cast<float>(scale256) * readerEm / logicalEm(*family)));
  }
  drawScale = std::clamp(drawScale, 1, 4096);
  out.drawScale = static_cast<uint16_t>(drawScale);
  EpdGlyph scratch;
  const EpdGlyph* glyph = mathFont ? mathGlyph(*family, cp, scratch) : family->getGlyphMetrics(cp, scratch, fontStyle);
  if (!glyph) return anyFont;
  // The same rounding as GfxRenderer::drawScaledCodepoint, then physical to logical pixels.
  const float toLogical = 1.0f / GfxRenderer::uiScale();
  const auto logical = [toLogical](const int value) { return static_cast<int16_t>(lroundf(value * toLogical)); };
  const int advance = fp4::toPixel(static_cast<int32_t>(glyph->advanceX) * drawScale / 256);
  out.advance = logical(advance);
  if (glyph->height == 0) {
    if (glyph->width == 0 && cp != ' ' && cp != 0xA0 && advance > 0) {
      // A font that gives only advances while a chapter is laid out (SD-card fonts):
      // assume the proportions of a typical text face.
      const int em = static_cast<int>(logicalEm(*family) * static_cast<float>(drawScale) / 256.0f);
      const bool xHeight = cp < 0x80 && strchr("acegmnopqrsuvwxyz", static_cast<int>(cp)) != nullptr;
      const bool descends = cp < 0x80 && strchr("gjpqy()[]{}|,;", static_cast<int>(cp)) != nullptr;
      out.top = static_cast<int16_t>(em * (xHeight ? 50 : 72) / 100);
      out.bottom = static_cast<int16_t>(descends ? em * 21 / 100 : 0);
      out.right = out.advance;
    }
    return true;
  }
  const int top = glyph->top * drawScale / 256;
  const int height = (glyph->height * drawScale + 255) / 256;
  const int left = glyph->left * drawScale / 256;
  const int width = (glyph->width * drawScale + 255) / 256;
  out.top = logical(top);
  out.bottom = logical(height - top);
  out.right = logical(left + width);
  return true;
}

void draw(const GfxRenderer& renderer, const int readerFontId, const std::string_view word, const int x,
          const int baselineY) {
  Canvas canvas(renderer, readerFontId);
  MathDraw::draw(word, canvas, x, baselineY);
}

}  // namespace MathRenderer

#endif  // CROSSPOINT_MATHML
