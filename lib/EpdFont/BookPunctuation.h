#pragma once

#include <EpdFontFamily.h>
#include <Utf8.h>

#include <string_view>

#include "ShapingTokens.h"

namespace bookPunctuation {
enum class Style : uint8_t { Latin, Chinese, Japanese };
#if FREEINK_NOTO_SLIM || (defined(FREEINK_NOTO_CJK) && !FREEINK_NOTO_CJK)
inline constexpr Style style = Style::Latin;
constexpr bool enabled = false;
#else
inline Style style = Style::Latin;
constexpr bool enabled = true;
#endif

// Keep the two readings of U+2019 distinct through the page scan. Input text
// cannot supply this spare value between the advance and offset tokens.
constexpr uint32_t APOSTROPHE = 0xFFFFE;
static_assert(shaping::inTokenPlanes(APOSTROPHE) && !shaping::isPositionToken(APOSTROPHE) &&
              !shaping::isGlyphToken(APOSTROPHE));

constexpr uint32_t source(uint32_t cp) { return enabled && cp == APOSTROPHE ? U'’' : cp; }

// Unicode letters in the Latin script within the fonts' BMP repertoire.
inline bool latinLetter(uint32_t cp) {
  if (cp < 128) return (cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z');
  static constexpr uint16_t ranges[][2] = {
      {0x00AA, 0x00AA}, {0x00BA, 0x00BA}, {0x00C0, 0x00D6}, {0x00D8, 0x00F6}, {0x00F8, 0x02B8}, {0x02E0, 0x02E4},
      {0x1D00, 0x1D25}, {0x1D2C, 0x1D5C}, {0x1D62, 0x1D65}, {0x1D6B, 0x1D77}, {0x1D79, 0x1DBE}, {0x1E00, 0x1EFF},
      {0x2071, 0x2071}, {0x207F, 0x207F}, {0x2090, 0x209F}, {0x212A, 0x212B}, {0x2132, 0x2132}, {0x214E, 0x214E},
      {0x2183, 0x2184}, {0x2C60, 0x2C7F}, {0xA722, 0xA787}, {0xA78B, 0xA7DD}, {0xA7E2, 0xA7E2}, {0xA7F1, 0xA7FF},
      {0xAB30, 0xAB5A}, {0xAB5C, 0xAB64}, {0xAB66, 0xAB69}, {0xAB6C, 0xAB6D}, {0xFB00, 0xFB06}, {0xFF21, 0xFF3A},
      {0xFF41, 0xFF5A}};
  for (const auto* range : ranges) {
    if (cp < range[0]) break;
    if (cp <= range[1]) return true;
  }
  return false;
}

// A style change or a Focus Reading split can separate an apostrophe from its neighbors.
struct Edges {
#if FREEINK_NOTO_SLIM || (defined(FREEINK_NOTO_CJK) && !FREEINK_NOTO_CJK)
  // Carry no edge flags in builds without Chinese punctuation.
  static constexpr bool leading = false;
  static constexpr bool trailing = false;
  constexpr Edges(bool = false, bool = false) {}
#else
  bool leading = false;
  bool trailing = false;
#endif
  // The low two bits of a font slot select the font.
  static constexpr uint8_t LEADING = 0x04;
  static constexpr uint8_t TRAILING = 0x08;
  static constexpr uint8_t MASK = LEADING | TRAILING;
  constexpr uint8_t bits() const { return (leading ? LEADING : 0) | (trailing ? TRAILING : 0); }
  static constexpr Edges fromSlot(uint8_t slot) { return {(slot & LEADING) != 0, (slot & TRAILING) != 0}; }

  uint32_t first(uint32_t cp) const { return leading && cp == U'’' ? APOSTROPHE : cp; }
  uint32_t last(uint32_t cp) const { return trailing && cp == U'’' ? APOSTROPHE : cp; }
};

inline bool startsLatin(std::string_view text) {
  const auto* p = reinterpret_cast<const unsigned char*>(text.data());
  return !text.empty() && latinLetter(utf8NextCodepoint(&p));
}

inline bool endsLatin(std::string_view text) {
  if (text.empty()) return false;
  size_t i = text.size() - 1;
  while (i && (static_cast<uint8_t>(text[i]) & 0xC0) == 0x80) --i;
  return startsLatin(text.substr(i));
}

inline Edges joined(std::string_view word, std::string_view left, std::string_view right) {
  if (style != Style::Chinese) return {};
  constexpr std::string_view quote = "’";
  if (word == quote) {
    const bool both = endsLatin(left) && startsLatin(right);
    return {both, both};
  }
  return {word.starts_with(quote) && endsLatin(left) && startsLatin(word.substr(quote.size())),
          word.ends_with(quote) && startsLatin(right) && endsLatin(word.substr(0, word.size() - quote.size()))};
}

struct Split {
  Edges prefix;
  Edges suffix;
};

inline Split split(std::string_view word, size_t offset, Edges outer) {
  if (style != Style::Chinese) return {};
  const auto left = word.substr(0, offset);
  const auto right = word.substr(offset);
  return {{outer.leading, left == "’" ? outer.leading : joined(left, {}, right).trailing},
          {right == "’" ? outer.trailing : joined(right, left, {}).leading, outer.trailing}};
}

// Follow the input letters, before ligatures, fallback or the page scan can change them.
class Decoder {
 public:
  explicit Decoder(const EpdFontData* data, Edges edges = {})
      : chinese(style == Style::Chinese && data && data->metricsHandler), edges(edges) {}

  Decoder(const EpdFontFamily& family, EpdFontFamily::Style face, Edges edges = {})
      : Decoder(style == Style::Chinese ? family.getData(face) : nullptr, edges) {}

  uint32_t next(const char*& text) {
    const auto* cursor = reinterpret_cast<const unsigned char*>(text);
    const uint32_t cp = utf8NextCodepoint(&cursor);
    text = reinterpret_cast<const char*>(cursor);
    if (!enabled || !chinese) return cp;

    const uint32_t left = previous;
    previous = cp;
    if (cp != U'’') return cp;
    if ((!left && edges.leading) || (!*cursor && edges.trailing)) return APOSTROPHE;
    if (!latinLetter(left)) return cp;
    return latinLetter(utf8NextCodepoint(&cursor)) ? APOSTROPHE : cp;
  }

 private:
  const bool chinese;
  const Edges edges;
  uint32_t previous = 0;
};
}  // namespace bookPunctuation
