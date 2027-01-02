#include "MathWord.h"

#if CROSSPOINT_MATHML

namespace MathWord {

namespace {

// Operation characters. Numbers use 'A'..'P' and 'a'..'p', so these never collide.
constexpr char OP_STATE = '1';  // font, style, scale
constexpr char OP_GLYPH = '2';  // cp, x, y
constexpr char OP_RECT = '3';   // x, y, w, h
constexpr char OP_SHAPE = '4';  // shape, x, y, w, h, stroke

// Longer words would overflow the uint16_t text offsets of a line.
constexpr size_t MAX_WORD_BYTES = 12000;

// A number is its zigzag value in base 16, low digit first: 'a'..'p' for a digit that
// another follows, 'A'..'P' for the last one.
void putNumber(std::string& out, const int32_t value) {
  uint32_t v = (static_cast<uint32_t>(value) << 1) ^ static_cast<uint32_t>(value >> 31);
  while (v >= 16) {
    out.push_back(static_cast<char>('a' + (v & 15)));
    v >>= 4;
  }
  out.push_back(static_cast<char>('A' + v));
}

}  // namespace

bool encode(const Extent& extent, const Item* items, const size_t count, std::string& out) {
  const size_t start = out.size();
  out.append(MARK, MARK_LEN);
  putNumber(out, extent.width);
  putNumber(out, extent.ascent);
  putNumber(out, extent.descent);
  uint8_t font = ReaderFont;
  uint8_t style = 0;
  uint16_t scale = 256;
  for (size_t i = 0; i < count; ++i) {
    const Item& item = items[i];
    switch (item.kind) {
      case Item::Glyph:
        if (item.font != font || item.style != style || item.scale256 != scale) {
          font = item.font;
          style = item.style;
          scale = item.scale256;
          out.push_back(OP_STATE);
          putNumber(out, font | (style << 1));
          putNumber(out, scale);
        }
        out.push_back(OP_GLYPH);
        putNumber(out, static_cast<int32_t>(item.cp));
        putNumber(out, item.x);
        putNumber(out, item.y);
        break;
      case Item::Rect:
        out.push_back(OP_RECT);
        putNumber(out, item.x);
        putNumber(out, item.y);
        putNumber(out, item.w);
        putNumber(out, item.h);
        break;
      case Item::ShapeItem:
        out.push_back(OP_SHAPE);
        putNumber(out, item.shape);
        putNumber(out, item.x);
        putNumber(out, item.y);
        putNumber(out, item.w);
        putNumber(out, item.h);
        putNumber(out, item.scale256);
        break;
    }
    if (out.size() - start > MAX_WORD_BYTES) {
      out.resize(start);
      return false;
    }
  }
  out.append(MARK, MARK_LEN);
  return true;
}

Reader::Reader(const std::string_view word) : cursor_(word.data()), end_(word.data() + word.size()) {
  if (!is(word)) return;
  cursor_ += MARK_LEN;
  end_ -= MARK_LEN;
  int32_t width = 0;
  int32_t ascent = 0;
  int32_t descent = 0;
  if (!number(width) || !number(ascent) || !number(descent) || width < 0 || width > UINT16_MAX) return;
  extent.width = static_cast<uint16_t>(width);
  extent.ascent = static_cast<int16_t>(ascent);
  extent.descent = static_cast<int16_t>(descent);
  ok_ = true;
}

bool Reader::number(int32_t& value) {
  uint32_t v = 0;
  for (int shift = 0; shift < 32 && cursor_ < end_; shift += 4) {
    const char c = *cursor_++;
    if (c >= 'a' && c <= 'p') {
      v |= static_cast<uint32_t>(c - 'a') << shift;
      continue;
    }
    if (c < 'A' || c > 'P') return false;
    v |= static_cast<uint32_t>(c - 'A') << shift;
    value = static_cast<int32_t>(v >> 1) ^ -static_cast<int32_t>(v & 1);
    return true;
  }
  return false;
}

bool Reader::next(Item& item) {
  if (!ok_) return false;
  while (cursor_ < end_) {
    const char op = *cursor_++;
    int32_t n[6] = {};
    const auto read = [&](const int count) {
      for (int i = 0; i < count; ++i) {
        if (!number(n[i])) return false;
      }
      return true;
    };
    switch (op) {
      case OP_STATE:
        if (!read(2)) break;
        font_ = static_cast<uint8_t>(n[0] & 1);
        style_ = static_cast<uint8_t>((n[0] >> 1) & 3);
        scale_ = static_cast<uint16_t>(n[1]);
        continue;
      case OP_GLYPH:
        if (!read(3)) break;
        item = Item{};
        item.kind = Item::Glyph;
        item.font = font_;
        item.style = style_;
        item.scale256 = scale_;
        item.cp = static_cast<uint32_t>(n[0]);
        item.x = static_cast<int16_t>(n[1]);
        item.y = static_cast<int16_t>(n[2]);
        return true;
      case OP_RECT:
        if (!read(4)) break;
        item = Item{};
        item.kind = Item::Rect;
        item.x = static_cast<int16_t>(n[0]);
        item.y = static_cast<int16_t>(n[1]);
        item.w = static_cast<int16_t>(n[2]);
        item.h = static_cast<int16_t>(n[3]);
        return true;
      case OP_SHAPE:
        if (!read(6) || n[0] < 0 || n[0] >= ShapeCount) break;
        item = Item{};
        item.kind = Item::ShapeItem;
        item.shape = static_cast<uint8_t>(n[0]);
        item.x = static_cast<int16_t>(n[1]);
        item.y = static_cast<int16_t>(n[2]);
        item.w = static_cast<int16_t>(n[3]);
        item.h = static_cast<int16_t>(n[4]);
        item.scale256 = static_cast<uint16_t>(n[5]);
        return true;
      default:
        break;
    }
    ok_ = false;
    return false;
  }
  return false;
}

bool readExtent(const std::string_view word, Extent& out) {
  const Reader reader(word);
  if (!reader.valid()) return false;
  out = reader.extent;
  return true;
}

}  // namespace MathWord

#endif  // CROSSPOINT_MATHML
