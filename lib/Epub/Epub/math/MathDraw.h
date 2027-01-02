#pragma once

#include <cstdint>
#include <string_view>

#include "MathConfig.h"

// Where a math word is drawn. The reader draws on its renderer, tests on a bitmap.
class MathCanvas {
 public:
  virtual ~MathCanvas() = default;
  virtual void fillRect(int x, int y, int width, int height) = 0;
  // `font` is a MathWord::Font, `style` the bold and italic bits of EpdFontFamily::Style.
  virtual void glyph(uint8_t font, uint32_t cp, uint8_t style, int x, int baselineY, int scale256) = 0;
  // False while the caller only collects the glyphs a page needs; nothing else is drawn then.
  virtual bool drawsShapes() const { return true; }
};

namespace MathDraw {

// Draws a math word with its left edge at x and its baseline at baselineY.
void draw(std::string_view word, MathCanvas& canvas, int x, int baselineY);

// Draws one MathWord::Shape into the box (x, y, width, height) with lines `stroke` thick.
void drawShape(MathCanvas& canvas, uint8_t shape, int x, int y, int width, int height, int stroke);

}  // namespace MathDraw
