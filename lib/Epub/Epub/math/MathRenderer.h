#pragma once

#include <cstdint>
#include <string_view>

#include "MathLayout.h"

class GfxRenderer;

// Math on the reader's renderer: font measurements for layout, and drawing.
namespace MathRenderer {

// Renderer font id of the built-in math symbol font ("MATH").
inline constexpr int MATH_FONT_ID = 0x4D415448;

class Metrics final : public MathMetrics {
 public:
  Metrics(const GfxRenderer& renderer, const int readerFontId) : renderer_(renderer), readerFontId_(readerFontId) {}
  int emPixels() const override;
  bool glyph(uint8_t font, uint32_t cp, uint8_t style, int scale256, bool anyFont, MathGlyph& out) const override;

 private:
  const GfxRenderer& renderer_;
  int readerFontId_;
};

// Draws a math word with its left edge at x and its baseline at baselineY.
void draw(const GfxRenderer& renderer, int readerFontId, std::string_view word, int x, int baselineY);

}  // namespace MathRenderer
