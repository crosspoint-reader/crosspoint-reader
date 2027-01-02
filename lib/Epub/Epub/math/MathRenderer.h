#pragma once

#include <cstdint>
#include <string_view>

#include "MathLayout.h"

class GfxRenderer;

// Math on the reader's renderer: font measurements for layout, and drawing.
namespace MathRenderer {

// Renderer font id of the math symbol font ("MATH"). The font is optional and comes from
// the SD card (src/MathFont.h); without it formulas use what the reader font has.
inline constexpr int MATH_FONT_ID = 0x4D415448;

#if CROSSPOINT_MATHML
// Identifies the loaded math font in the section cache; 0 when there is none.
uint32_t fontKey();
// Called when the math font is registered with or removed from the renderer.
void setFontKey(uint32_t key);
#else
// A key no font has: sections made by a build without MathML hold formulas as plain text,
// and sections made with it hold math words, so neither build may reuse the other's.
constexpr uint32_t fontKey() { return 0xFFFFFFFF; }
#endif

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
#if CROSSPOINT_MATHML
void draw(const GfxRenderer& renderer, int readerFontId, std::string_view word, int x, int baselineY);
#else
inline void draw(const GfxRenderer&, int, std::string_view, int, int) {}
#endif

}  // namespace MathRenderer
