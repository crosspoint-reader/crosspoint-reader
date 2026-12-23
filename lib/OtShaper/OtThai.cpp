#include "OtShaperInternal.h"

// The Thai and Lao shaper: the default pipeline after one text rewrite. A
// port of HarfBuzz's hb-ot-shaper-thai.cc without its fallback for fonts with
// no Thai GSUB (PUA glyph substitution): fonts the converter prepares always
// carry the script's layout tables.

namespace ot {

namespace {

// Thai codepoints; the Lao ones are the same plus 0x80.
constexpr uint32_t SARA_AM = 0x0E33;
constexpr uint32_t SARA_AA = 0x0E32;
constexpr uint32_t NIKHAHIT = 0x0E4D;

bool isSaraAm(const uint32_t u) { return (u & ~0x0080u) == SARA_AM; }

bool isAboveBaseMark(const uint32_t u) {
  const uint32_t t = u & ~0x0080u;
  return (t >= 0x0E34 && t <= 0x0E37) || (t >= 0x0E47 && t <= 0x0E4E) || t == 0x0E31 || t == 0x0E3B;
}

}  // namespace

// preprocess_text_thai(): SARA AM becomes NIKHAHIT + SARA AA, and the
// NIKHAHIT moves back over the above-base marks before it, as Uniscribe
// does: <0E14, 0E4B, 0E33> -> <0E14, 0E4D, 0E4B, 0E32>.
void thaiPreprocess(Buffer& buffer) {
  const unsigned count = buffer.len();
  bool found = false;
  for (unsigned i = 0; i < count && !found; i++) found = isSaraAm(buffer.info[i].codepoint);
  if (!found) return;

  std::vector<GlyphInfo>& out = buffer.scratch;
  out.clear();
  for (unsigned i = 0; i < count; i++) {
    const GlyphInfo& cur = buffer.info[i];
    if (!isSaraAm(cur.codepoint)) {
      if (out.size() >= buffer.maxLength) {
        buffer.successful = false;
        return;
      }
      out.push_back(cur);
      continue;
    }
    if (out.size() + 2 > buffer.maxLength) {
      buffer.successful = false;
      return;
    }
    // Both keep SARA AM's properties, except that the NIKHAHIT is a
    // continuing non-spacing mark (combining class 0, so normalization
    // leaves it where it is put here).
    GlyphInfo nikhahit = cur;
    nikhahit.codepoint = cur.codepoint - SARA_AM + NIKHAHIT;
    nikhahit.unicodeProps =
        static_cast<uint16_t>((cur.unicodeProps & ~uprops::GEN_CAT) | gc::NON_SPACING_MARK | uprops::CONTINUATION);
    GlyphInfo saraAa = cur;
    saraAa.codepoint = cur.codepoint - SARA_AM + SARA_AA;
    out.push_back(nikhahit);
    out.push_back(saraAa);

    const size_t end = out.size();
    size_t start = end - 2;
    while (start > 0 && isAboveBaseMark(out[start - 1].codepoint)) start--;
    if (start + 2 < end) {
      const GlyphInfo moved = out[end - 2];
      for (size_t j = end - 2; j > start; j--) out[j] = out[j - 1];
      out[start] = moved;
    }
  }
  buffer.info.swap(out);
}

}  // namespace ot
