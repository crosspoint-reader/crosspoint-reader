#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "MathConfig.h"

// A laid-out piece of a MathML formula travels through paragraph layout and the page
// cache as one word. Its text is the drawing list below, written in ASCII between two
// U+F8F0 marks, so the line breaker, the page cache and the word arena handle it like
// any other word and need no storage of their own for math.
//
// Coordinates are pixels from the word's left edge and its baseline, y down.
namespace MathWord {

// U+F8F0 (private use): no font draws it and no kerning or script table lists it.
inline constexpr char MARK[] = "\xEF\xA3\xB0";
inline constexpr size_t MARK_LEN = 3;

// Font of a glyph item.
enum Font : uint8_t { ReaderFont = 0, MathFont = 1 };

// Shapes drawn from lines because no font glyph stretches to the size needed.
enum Shape : uint8_t {
  ParenLeft = 0,
  ParenRight,
  BracketLeft,
  BracketRight,
  BraceLeft,
  BraceRight,
  Bar,
  DoubleBar,
  AngleLeft,
  AngleRight,
  FloorLeft,
  FloorRight,
  CeilLeft,
  CeilRight,
  Surd,
  ArrowRight,
  ArrowLeft,
  ArrowBoth,
  Hat,
  Tilde,
  BraceOver,
  BraceUnder,
  Slash,
  ShapeCount,
};

struct Item {
  enum Kind : uint8_t { Glyph, Rect, ShapeItem };
  Kind kind = Glyph;
  uint8_t font = ReaderFont;  // Glyph
  uint8_t style = 0;          // Glyph: EpdFontFamily style bits 0-1 (bold, italic)
  uint8_t shape = 0;          // ShapeItem
  int16_t x = 0;              // Glyph: pen position. Rect, ShapeItem: left edge
  int16_t y = 0;              // Glyph: baseline. Rect, ShapeItem: top edge
  int16_t w = 0;              // Rect, ShapeItem
  int16_t h = 0;              // Rect, ShapeItem
  uint16_t scale256 = 256;    // Glyph: size relative to the font's own. ShapeItem: stroke width
  uint32_t cp = 0;            // Glyph
};

struct Extent {
  uint16_t width = 0;
  int16_t ascent = 0;   // above the baseline
  int16_t descent = 0;  // below the baseline
};

#if CROSSPOINT_MATHML
inline bool is(const std::string_view word) {
  return word.size() >= 2 * MARK_LEN + 3 && word.compare(0, MARK_LEN, MARK) == 0 &&
         word.compare(word.size() - MARK_LEN, MARK_LEN, MARK) == 0;
}
#else
// A build without MathML makes no math words, so the text paths that ask compile to nothing.
constexpr bool is(std::string_view) { return false; }
#endif

// Appends the word for `items` to `out`. Returns false, leaving `out` as it was, when the
// word would not fit the 16-bit sizes a line stores.
bool encode(const Extent& extent, const Item* items, size_t count, std::string& out);

// False when `word` is not a math word.
#if CROSSPOINT_MATHML
bool readExtent(std::string_view word, Extent& out);
#else
constexpr bool readExtent(std::string_view, const Extent&) { return false; }
#endif

// Calls visit(item) for each item; stops and returns false on malformed text.
class Reader {
  const char* cursor_;
  const char* end_;
  bool ok_ = false;
  uint8_t font_ = ReaderFont;
  uint8_t style_ = 0;
  uint16_t scale_ = 256;
  bool number(int32_t& value);

 public:
  explicit Reader(std::string_view word);
  bool valid() const { return ok_; }
  Extent extent;
  // False at the end of the word or on malformed text (valid() tells them apart).
  bool next(Item& item);
};

}  // namespace MathWord
