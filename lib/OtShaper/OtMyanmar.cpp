#include "OtShaperInternal.h"
#include "OtSort.h"

// The Myanmar shaper: syllable segmentation, then one reordering pass before
// the basic features. A port of HarfBuzz's hb-ot-shaper-myanmar.cc and
// hb-ot-shaper-myanmar-machine.rl.

namespace ot {

namespace {

constexpr uint8_t NO_REPHA = 0xFF;  // the kinzi is found by reordering, not kept before the circle

constexpr uint64_t CONSONANT_FLAGS =
    flag(mcat::C) | flag(mcat::CS) | flag(mcat::Ra) | flag(mcat::IV) | flag(mcat::GB) | flag(mcat::DOTTEDCIRCLE);

bool isConsonant(const GlyphInfo& info) {
  if (info.ligated()) return false;  // if it ligated, all bets are off
  return (CONSONANT_FLAGS >> info.category) & 1;
}

// initial_reordering_consonant_syllable(): each glyph's visual position,
// then a stable sort by it.
void reorderConsonantSyllable(Buffer& buffer, const unsigned start, const unsigned end) {
  auto& info = buffer.info;

  // The base: the first consonant after a kinzi (Ra, Asat, Halant).
  const bool hasKinzi = start + 3 <= end && info[start].category == mcat::Ra && info[start + 1].category == mcat::As &&
                        info[start + 2].category == mcat::H;
  const unsigned limit = start + (hasKinzi ? 3 : 0);
  unsigned base = hasKinzi ? start : limit;
  for (unsigned i = limit; i < end; i++) {
    if (isConsonant(info[i])) {
      base = i;
      break;
    }
  }

  unsigned i = start;
  for (; i < limit; i++) info[i].position = ipos::AFTER_MAIN;
  for (; i < base; i++) info[i].position = ipos::PRE_C;
  if (i < end) info[i++].position = ipos::BASE_C;
  uint8_t pos = ipos::AFTER_MAIN;
  for (; i < end; i++) {
    const uint8_t c = info[i].category;
    if (c == mcat::MedialRa) {  // pre-base medial Ra
      info[i].position = ipos::PRE_C;
    } else if (c == mcat::VPre) {  // left matra
      info[i].position = ipos::PRE_M;
    } else if (c == mcat::VS) {
      info[i].position = info[i - 1].position;
    } else if (pos == ipos::AFTER_MAIN && c == mcat::VBlw) {
      pos = ipos::BELOW_C;
      info[i].position = pos;
    } else if (pos == ipos::BELOW_C && c == mcat::A) {
      info[i].position = ipos::BEFORE_SUB;
    } else if (pos == ipos::BELOW_C && c == mcat::VBlw) {
      info[i].position = pos;
    } else if (pos == ipos::BELOW_C) {
      pos = ipos::AFTER_SUB;
      info[i].position = pos;
    } else {
      info[i].position = pos;
    }
  }
  stableSort(info.data() + start, info.data() + end,
             [](const GlyphInfo& a, const GlyphInfo& b) { return a.position < b.position; });

  // Several left matras keep their logical order: reverse the run, then
  // each matra back with the variation selectors that follow it.
  unsigned first = end;
  unsigned last = end;
  for (unsigned j = start; j < end; j++) {
    if (info[j].position != ipos::PRE_M) continue;
    if (first == end) first = j;
    last = j;
  }
  if (first < last) {
    buffer.reverseRange(first, last + 1);
    unsigned from = first;
    for (unsigned j = first; j <= last; j++) {
      if (info[j].category == mcat::VPre) {
        buffer.reverseRange(from, j + 1);
        from = j + 1;
      }
    }
  }
}

}  // namespace

void myanmarSetupMasks(Buffer& buffer) {
  for (GlyphInfo& g : buffer.info) g.category = charData(g.codepoint).indicCategory;
}

void myanmarSetupSyllables(Buffer& buffer) {
  using namespace machines;
  const unsigned len = buffer.len();
  unsigned serial = 1;
  unsigned p = 0;
  while (p < len) {
    uint8_t type = msyl::NON_MYANMAR;
    unsigned length = scanSyllable(
        MYANMAR_CLASSES, MYANMAR_CLASS_COUNT, MYANMAR_TRANSITIONS, MYANMAR_ACCEPT, len - p,
        [&](const unsigned i) { return buffer.info[p + i].category; }, &type);
    if (length == 0) length = 1;
    if (type == msyl::BROKEN) buffer.hasBrokenSyllable = true;
    for (unsigned i = p; i < p + length; i++) buffer.info[i].syllable = static_cast<uint8_t>((serial << 4) | type);
    serial = serial == 15 ? 1 : serial + 1;
    p += length;
  }
}

void myanmarReorder(const Face& face, Buffer& buffer) {
  insertDottedCircles(face, buffer, msyl::BROKEN, mcat::DOTTEDCIRCLE, NO_REPHA, false, 0);
  if (!buffer.successful) return;
  forEachSyllable(buffer, [&](const unsigned start, const unsigned end) {
    const uint8_t type = buffer.info[start].syllableType();
    // A broken cluster already has its dotted circle.
    if (type == msyl::CONSONANT || type == msyl::BROKEN) reorderConsonantSyllable(buffer, start, end);
  });
}

}  // namespace ot
