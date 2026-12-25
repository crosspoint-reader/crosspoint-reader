#pragma once

#include "Canvas.h"
#include "PdfFile.h"

namespace pdf {

struct Glyph {
  uint32_t code;  // as in the string, for Type 3
  int index;      // in the font file; 0 draws nothing useful but is still drawn, -1 is not drawn
  float width;    // text space units for font size 1
  float stretch;  // horizontal scale that fits a replacement font to the original widths
  bool space;     // a one-byte code 32, which word spacing applies to
};

struct Font;

// Fonts stay loaded until trimFonts() finds them unused. Never null.
Font* loadFont(Value dictionary);
// Call between pages: releases fonts the last page did not use when they take too much memory.
void trimFonts();

bool isType3(const Font& font);
// Type 3 only: the drawing instructions of a glyph, its resources and its matrix.
Value type3Glyph(const Font& font, uint32_t code);
Value type3Resources(const Font& font);
Matrix type3Matrix(const Font& font);

// Reads the next character. False at the end of the string.
bool nextGlyph(const Font& font, const uint8_t*& at, const uint8_t* end, Glyph& glyph);

// `matrix` maps one em to device pixels.
void drawGlyph(Font& font, const Glyph& glyph, const Matrix& matrix, const Clip& clip, const Paint& paint);
// Outline of a glyph for stroking.
void addGlyphPath(Font& font, const Glyph& glyph, const Matrix& matrix, Path& path);

}  // namespace pdf
