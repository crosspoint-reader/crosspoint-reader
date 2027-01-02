#include "EpdFont.h"

#include <Utf8.h>

#include <algorithm>

#include "BookPunctuation.h"
#include "ShapingTokens.h"

void EpdFont::getTextBounds(const char* string, const int startX, const int startY, int* minX, int* minY, int* maxX,
                            int* maxY, const EpdFont* fallback, const bool omitMissing) const {
  *minX = startX;
  *minY = startY;
  *maxX = startX;
  *maxY = startY;

  if (*string == '\0') {
    return;
  }

  int lastBaseX = startX;
  int lastBaseLeft = 0;
  int lastBaseWidth = 0;
  int lastBaseTop = 0;
  int32_t prevAdvanceFP = 0;  // 12.4 fixed-point: prev glyph's advance + next kern for snap
  uint32_t cp;
  uint32_t prevCp = 0;
  shaping::PendingGlyph shaped;
  bookPunctuation::Decoder decoder(data);
  while ((cp = decoder.next(string))) {
    if (shaped.consume(cp)) continue;
    // Fonts have a box for the combining grapheme joiner, but drawText never draws it.
    if (cp == 0x034F) continue;
    const bool isShaped = shaping::isGlyphToken(cp);
    const bool isCombining = !isShaped && (utf8IsCombiningMark(cp) || isHebrewMark(cp));

    if (!isCombining && !isShaped && (!fallback || hasCodepoint(cp))) {
      cp = applyLigatures(cp, string);
    }

    EpdGlyph solidFallback;
    const EpdFont* face = fontForCodepoint(cp, fallback, omitMissing);
    if (fallback && !face) continue;
    const EpdGlyph* glyph = face->getGlyphMetrics(cp, solidFallback);
    if (!glyph) {
      // Keep cursor movement stable when a base glyph is missing, but don't attach subsequent
      // combining marks to stale base metrics.
      if (!isCombining) {
        lastBaseX += fp4::toPixel(prevAdvanceFP);  // flush pending advance before resetting
        // A missing shaped glyph still moves the pen by its shaped advance, as in drawText.
        if (isShaped) lastBaseX += fp4::toPixel(shaped.advanceOr(0));
        prevCp = 0;
        prevAdvanceFP = 0;
        lastBaseLeft = 0;
        lastBaseWidth = 0;
        lastBaseTop = 0;
      }
      shaped.reset();
      continue;
    }

    const combiningMark::Anchor anchor = combiningMark::anchorFor(cp);
    const int raiseBy = isCombining ? combiningMark::raiseAboveBase(anchor, glyph->top, glyph->height, lastBaseTop) : 0;

    if (!isCombining && prevCp != 0) {
      const auto kernFP =
          isShaped || shaping::isGlyphToken(prevCp) || face != fontForCodepoint(prevCp, fallback, omitMissing)
              ? 0
              : face->getKerning(prevCp, cp);  // 4.4 kern
      lastBaseX += fp4::toPixel(prevAdvanceFP + kernFP);
    }

    const int glyphBaseX = isCombining ? combiningMark::anchorOver(anchor, lastBaseX, lastBaseLeft, lastBaseWidth,
                                                                   glyph->left, glyph->width)
                                       : lastBaseX + shaped.dx;
    const int glyphBaseY = startY - raiseBy + shaped.dy;

    *minX = std::min(*minX, glyphBaseX + glyph->left);
    *maxX = std::max(*maxX, glyphBaseX + glyph->left + glyph->width);
    *minY = std::min(*minY, glyphBaseY + glyph->top - glyph->height);
    *maxY = std::max(*maxY, glyphBaseY + glyph->top);

    if (!isCombining) {
      lastBaseLeft = glyph->left;
      lastBaseWidth = glyph->width;
      lastBaseTop = glyph->top;
      prevAdvanceFP = shaped.advanceOr(glyph->advanceX);  // 12.4 fixed-point
      prevCp = cp;
    }
    shaped.reset();
  }
}

void EpdFont::getTextDimensions(const char* string, int* w, int* h, const EpdFont* fallback,
                                const bool omitMissing) const {
  int minX = 0, minY = 0, maxX = 0, maxY = 0;

  getTextBounds(string, 0, 0, &minX, &minY, &maxX, &maxY, fallback, omitMissing);

  *w = maxX - minX;
  *h = maxY - minY;
}

// Split form: the search touches only the codepoint array. See EpdFontData::kernLeftCodepoints.
static uint8_t lookupKernClassSplit(const uint16_t* codepoints, const uint8_t* classIds, const uint16_t count,
                                    const uint32_t cp) {
  if (!codepoints || count == 0 || cp > 0xFFFF) {
    return 0;
  }
  const auto target = static_cast<uint16_t>(cp);
  const uint16_t* end = codepoints + count;
  const auto it = std::lower_bound(codepoints, end, target);
  return (it != end && *it == target) ? classIds[it - codepoints] : 0;
}

static uint8_t lookupKernClass(const EpdKernClassEntry* entries, const uint16_t count, const uint32_t cp) {
  if (!entries || count == 0 || cp > 0xFFFF) {
    return 0;
  }

  const auto target = static_cast<uint16_t>(cp);
  const auto* end = entries + count;

  // lower_bound: exact-key lookup. Finds the first entry with codepoint >= target,
  // then the equality check confirms an exact match exists.
  const auto it = std::lower_bound(
      entries, end, target, [](const EpdKernClassEntry& entry, uint16_t value) { return entry.codepoint < value; });

  if (it != end && it->codepoint == target) {
    return it->classId;
  }

  return 0;
}

int8_t EpdFont::getKerning(uint32_t leftCp, uint32_t rightCp) const {
  if (utf8IsCjkBreakable(leftCp) || utf8IsCjkBreakable(rightCp)) {
    return 0;
  }
  if (data->kernHandler) {
    const auto adjustment = data->kernHandler(data->glyphMissCtx, leftCp, rightCp);
    if (adjustment) return *adjustment;
  }
  if (!data->kernMatrix && !data->kernRowOffsets) {
    return 0;
  }
  if (!data->kernLeftClasses && !data->kernLeftCodepoints) {
    return 0;
  }
  leftCp = bookPunctuation::source(leftCp);
  rightCp = bookPunctuation::source(rightCp);
  // Built-in fonts carry the split arrays, SD-card fonts the packed ones; never both.
  const bool split = data->kernLeftCodepoints != nullptr;
  const uint8_t lc =
      split ? lookupKernClassSplit(data->kernLeftCodepoints, data->kernLeftClassIds, data->kernLeftEntryCount, leftCp)
            : lookupKernClass(data->kernLeftClasses, data->kernLeftEntryCount, leftCp);
  if (lc == 0) return 0;
  const uint8_t rc = split ? lookupKernClassSplit(data->kernRightCodepoints, data->kernRightClassIds,
                                                  data->kernRightEntryCount, rightCp)
                           : lookupKernClass(data->kernRightClasses, data->kernRightEntryCount, rightCp);
  if (rc == 0) return 0;

  // Sparse (built-in fonts): scan the row. Linear rather than binary — rows hold ~15 entries on
  // average, short enough that the scan measured faster (worst-case mix +11% over dense against
  // +19% for std::lower_bound), and it should widen on hardware that reads these arrays through
  // a flash cache, since the scan walks forwards through a cache line.
  if (data->kernRowOffsets) {
    const uint16_t begin = data->kernRowOffsets[lc - 1];
    const uint16_t end = data->kernRowOffsets[lc];
    const auto target = static_cast<uint8_t>(rc - 1);
    const uint8_t* cols = data->kernSparseCols;
    for (uint16_t i = begin; i < end; i++) {
      if (cols[i] == target) {
        const int8_t value = data->kernSparseValues[i];
        return data->kernMatrix ? data->kernMatrix[static_cast<uint8_t>(value)] : value;
      }
      if (cols[i] > target) break;  // sorted ascending, so past the target means absent
    }
    return 0;
  }

  // Dense (SD-card fonts, mapped straight out of the .cpfont).
  return data->kernMatrix[(lc - 1) * data->kernRightClassCount + (rc - 1)];
}

// Arabic contextual joining (including Lam-Alef) is resolved earlier by
// do_shape() in MiniBidi, which emits presentation forms in visual order.
// Font GSUB ligatures must not run a second pass over that output: a shaped
// Alef+Lam ("…ال…") is FEDF+FE8E, which the font's Lam-Alef pairs would
// wrongly re-collapse into FEFB/FEFC — transposing the letters (e.g. کسالت →
// کسلات). Latin ligatures (ff/fi/fl) key off ASCII and are unaffected.
static inline bool isArabicPresentationForm(const uint32_t cp) {
  return (cp >= 0xFB50 && cp <= 0xFDFF) || (cp >= 0xFE70 && cp <= 0xFEFF);
}

uint32_t EpdFont::getLigature(const uint32_t leftCp, const uint32_t rightCp) const {
  const auto* pairs = data->ligaturePairs;
  const auto count = data->ligaturePairCount;
  if (!pairs || count == 0 || leftCp > 0xFFFF || rightCp > 0xFFFF) {
    return 0;
  }
  if (isArabicPresentationForm(leftCp) || isArabicPresentationForm(rightCp)) {
    return 0;
  }

  const uint32_t key = (leftCp << 16) | rightCp;
  const auto* end = pairs + count;

  // lower_bound: exact-key lookup. Finds the first entry with pair >= key,
  // then the equality check confirms an exact match exists.
  const auto it =
      std::lower_bound(pairs, end, key, [](const EpdLigaturePair& pair, uint32_t value) { return pair.pair < value; });

  if (it != end && it->pair == key) {
    return it->ligatureCp;
  }

  return 0;
}

uint32_t EpdFont::applyLigatures(uint32_t cp, const char*& text) const {
  if (!data->ligaturePairs || data->ligaturePairCount == 0) {
    return cp;
  }
  while (true) {
    const auto saved = reinterpret_cast<const uint8_t*>(text);
    const uint32_t nextCp = utf8NextCodepoint(reinterpret_cast<const uint8_t**>(&text));
    if (nextCp == 0) break;
    const uint32_t lig = getLigature(cp, nextCp);
    if (lig == 0) {
      text = reinterpret_cast<const char*>(saved);
      break;
    }
    cp = lig;
  }
  return cp;
}

const EpdFont* EpdFont::fontForCodepoint(const uint32_t cp, const EpdFont* fallback, const bool omitMissing) const {
  if (!fallback || hasCodepoint(cp)) return this;
  if (fallback != this && fallback->hasCodepoint(cp)) return fallback;
  // Neither has it: a solid block is still synthesized from this font's metrics.
  if (syntheticGlyph::isSolid(cp)) return this;
  if (omitMissing) return nullptr;
  if (cp == 0x02BB && (hasCodepoint(0x2018) || fallback->hasCodepoint(0x2018))) {
    return hasCodepoint(0x2018) ? this : fallback;
  }
  return fallback->hasCodepoint(REPLACEMENT_GLYPH) ? fallback : this;
}

// First interval that starts after cp. Shaped text is mostly glyph tokens, which in the built-in
// fonts are the third interval from the end.
static const EpdUnicodeInterval* findInterval(const EpdFontData* data, const EpdUnicodeInterval* intervals,
                                              const EpdUnicodeInterval* end, const uint32_t cp) {
  if (cp >= 0xF0000u && data->metricsHandler && end - intervals >= 3 && cp >= end[-3].first && cp <= end[-3].last) {
    return end - 2;
  }
  return std::upper_bound(intervals, end, cp,
                          [](uint32_t value, const EpdUnicodeInterval& interval) { return value < interval.first; });
}

const EpdGlyph* EpdFont::getGlyph(const uint32_t requested, EpdGlyph& scratch, uint32_t* index) const {
  // Look up the same drawing but keep the word context for the metrics handler.
  const uint32_t cp = bookPunctuation::source(requested);
  const int count = data->intervalCount;
  if (count == 0 && !data->glyphMissHandler) return nullptr;

  if (count > 0) {
    const EpdUnicodeInterval* intervals = data->intervals;
    const auto* end = intervals + count;

    // upper_bound: range lookup. Finds the first interval with first > cp, so the
    // interval just before it is the last one with first <= cp. That's the only
    // candidate that could contain cp. Then we verify cp <= candidate.last.
    const auto it = findInterval(data, intervals, end, cp);

    if (it != intervals) {
      const auto& interval = *(it - 1);
      if (cp <= interval.last) {
        const uint32_t i = interval.offset + (cp - interval.first);
        if (index) *index = i;
        return &data->glyphAt(requested, i, scratch);
      }
    }
  }

  // Codepoint not in interval table — try on-demand loading (SD card fonts).
  if (data->glyphMissHandler) {
    const EpdGlyph* loaded = data->glyphMissHandler(data->glyphMissCtx, cp);
    if (loaded) {
      if (index) *index = 0;  // SD/TTF use the returned cache address.
      return loaded;
    }
  }

  // The turned comma uses the matching quotation-mark shape when absent.
  if (cp == 0x02BB && hasCodepoint(0x2018)) return getGlyph(0x2018, scratch, index);

  if (cp != REPLACEMENT_GLYPH) {
    return getGlyph(REPLACEMENT_GLYPH, scratch, index);
  }
  return nullptr;
}

bool EpdFont::hasCodepoint(const uint32_t requested) const {
  const uint32_t cp = bookPunctuation::source(requested);
  const int count = data->intervalCount;
  if (count > 0) {
    const EpdUnicodeInterval* intervals = data->intervals;
    const auto* end = intervals + count;
    const auto it = findInterval(data, intervals, end, cp);
    if (it != intervals && cp <= (it - 1)->last) {
      return !data->drawnHandler || data->drawnHandler((it - 1)->offset + cp - (it - 1)->first);
    }
  }

  // Interval table miss. SD card fonts only keep the current page's glyphs in
  // their interval table — ask their full RAM-resident coverage index instead.
  if (data->coverageHandler) {
    return data->coverageHandler(data->glyphMissCtx, cp);
  }
  return false;
}

const EpdGlyph* EpdFont::getGlyphMetrics(const uint32_t cp, EpdGlyph& scratch, uint32_t* index) const {
  if (!syntheticGlyph::isSolid(cp) || hasCodepoint(cp)) return getGlyph(cp, scratch, index);

  // Match the current font's em width and ascender without allocating a bitmap.
  const EpdGlyph* emGlyph = hasCodepoint('M') ? getGlyph('M', scratch) : nullptr;
  const int ascender = data->ascender > 0 ? data->ascender : 8;
  const uint16_t advance = emGlyph && emGlyph->advanceX > 0
                               ? emGlyph->advanceX
                               : static_cast<uint16_t>(fp4::fromPixel(std::max(1, (ascender * 3 + 3) / 4)));
  const int advancePx = std::max(1, fp4::toPixel(advance));
  const bool square = cp == syntheticGlyph::BLACK_SQUARE;
  const int height = std::clamp(square ? (ascender * 2 + 2) / 3 : ascender, 1, 255);
  const int width = std::min(255, square ? std::min(height, advancePx) : advancePx);
  const int left = square ? std::max(0, (advancePx - width) / 2) : 0;
  const int top = square ? height + std::max(0, (ascender - height) / 2) : height;
  if (index) *index = GlyphBitmapSource::SOLID;
  scratch = {static_cast<uint8_t>(width),
             static_cast<uint8_t>(height),
             advance,
             static_cast<int16_t>(left),
             static_cast<int16_t>(top),
             0,
             0};
  return &scratch;
}

int32_t EpdFont::getAdvance(const uint32_t cp) const {
  if (data->advanceHandler) {
    const uint16_t advance = data->advanceHandler(data->glyphMissCtx, cp);
    if (advance != 0xFFFF) return advance;
  }
  EpdGlyph scratch;
  const EpdGlyph* glyph = getGlyphMetrics(cp, scratch);
  return glyph ? glyph->advanceX : -1;
}
