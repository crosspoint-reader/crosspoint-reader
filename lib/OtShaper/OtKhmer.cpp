#include "OtShaperInternal.h"

// The Khmer shaper: syllable segmentation, then one reordering pass before
// the basic features. A port of HarfBuzz's hb-ot-shaper-khmer.cc and
// hb-ot-shaper-khmer-machine.rl.

namespace ot {

namespace {

constexpr uint8_t NO_REPHA = 0xFF;  // Khmer has no repha to keep before a dotted circle

// reorder_consonant_syllable(): post-base masks, a Coeng Ro moved to the
// front for 'pref', and the left part of a vowel moved to the front.
void reorderConsonantSyllable(const Plan& plan, Buffer& buffer, const unsigned start, const unsigned end) {
  auto& info = buffer.info;
  const uint32_t* masks = plan.indicMasks;
  const uint32_t postBase = masks[Plan::BLWF] | masks[Plan::ABVF] | masks[Plan::PSTF];
  for (unsigned i = start + 1; i < end; i++) info[i].mask |= postBase;

  unsigned coengs = 0;
  for (unsigned i = start + 1; i < end; i++) {
    if (info[i].category == kcat::H && coengs <= 2 && i + 1 < end) {
      coengs++;
      if (info[i + 1].category == kcat::Ra) {
        info[i].mask |= masks[Plan::PREF];
        info[i + 1].mask |= masks[Plan::PREF];
        // The Coeng Ro moves to the start of the syllable.
        buffer.moveGlyph(i, start);
        buffer.moveGlyph(i + 1, start + 1);
        // What follows takes 'cfar', so fonts can tell Coeng Ro + Coeng X
        // from Coeng X + Coeng Ro.
        if (plan.khmerCfarMask) {
          for (unsigned j = i + 2; j < end; j++) info[j].mask |= plan.khmerCfarMask;
        }
        coengs = 2;  // done
      }
    } else if (info[i].category == kcat::VPre) {
      buffer.moveGlyph(i, start);
    }
  }
}

}  // namespace

void khmerSetupMasks(Buffer& buffer) {
  for (GlyphInfo& g : buffer.info) g.category = charData(g.codepoint).indicCategory;
}

void khmerSetupSyllables(Buffer& buffer) {
  using namespace machines;
  const unsigned len = buffer.len();
  unsigned serial = 1;
  unsigned p = 0;
  while (p < len) {
    uint8_t type = ksyl::NON_KHMER;
    unsigned length = scanSyllable(
        KHMER_CLASSES, KHMER_CLASS_COUNT, KHMER_TRANSITIONS, KHMER_ACCEPT, len - p,
        [&](const unsigned i) { return buffer.info[p + i].category; }, &type);
    if (length == 0) length = 1;
    if (type == ksyl::BROKEN) buffer.hasBrokenSyllable = true;
    for (unsigned i = p; i < p + length; i++) buffer.info[i].syllable = static_cast<uint8_t>((serial << 4) | type);
    serial = serial == 15 ? 1 : serial + 1;
    p += length;
  }
}

void khmerReorder(const Face& face, const Plan& plan, Buffer& buffer) {
  insertDottedCircles(face, buffer, ksyl::BROKEN, kcat::DOTTEDCIRCLE, NO_REPHA, false, 0);
  if (!buffer.successful) return;
  forEachSyllable(buffer, [&](const unsigned start, const unsigned end) {
    const uint8_t type = buffer.info[start].syllableType();
    // A broken cluster already has its dotted circle.
    if (type == ksyl::CONSONANT || type == ksyl::BROKEN) reorderConsonantSyllable(plan, buffer, start, end);
  });
}

}  // namespace ot
