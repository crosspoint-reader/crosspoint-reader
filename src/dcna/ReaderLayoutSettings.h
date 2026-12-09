#pragma once

#include <algorithm>
#include <cstdint>

namespace dcna {

constexpr uint8_t MARGIN_MIN = 0;
constexpr uint8_t MARGIN_MAX = 80;
constexpr uint8_t MARGIN_STEP = 2;
constexpr uint8_t LINE_PCT_MIN = 100;
constexpr uint8_t LINE_PCT_MAX = 200;
constexpr uint8_t LINE_PCT_STEP = 5;
constexpr uint8_t LINE_PCT_DEFAULT = 120;

struct MigratedReaderLayout {
  uint8_t marginH = 0;
  uint8_t marginV = 0;
  uint8_t linePercent = LINE_PCT_DEFAULT;
  bool migrated = false;
};

constexpr uint8_t clampMargin(const int px) {
  if (px <= MARGIN_MIN) return MARGIN_MIN;
  if (px >= MARGIN_MAX) return MARGIN_MAX;
  return static_cast<uint8_t>((px / MARGIN_STEP) * MARGIN_STEP);
}

constexpr uint8_t clampLinePercent(const int pct) {
  if (pct <= LINE_PCT_MIN) return LINE_PCT_MIN;
  if (pct >= LINE_PCT_MAX) return LINE_PCT_MAX;
  const int offset = pct - LINE_PCT_MIN;
  const int rounded = ((offset + LINE_PCT_STEP / 2) / LINE_PCT_STEP) * LINE_PCT_STEP;
  return static_cast<uint8_t>(std::min<int>(LINE_PCT_MAX, LINE_PCT_MIN + rounded));
}

constexpr uint8_t linePercentFromLegacyIndex(const uint8_t idx) {
  constexpr uint8_t LEGACY_PERCENTS[] = {100, 110, 120, 130, 145, 160, 175};
  return idx < sizeof(LEGACY_PERCENTS) ? LEGACY_PERCENTS[idx] : LINE_PCT_DEFAULT;
}

// Nearest upstream LINE_COMPRESSION index (0..6) for downgrade compatibility.
constexpr uint8_t legacyIndexFromLinePercent(const uint8_t pct) {
  constexpr uint8_t LEGACY_PERCENTS[] = {100, 110, 120, 130, 145, 160, 175};
  uint8_t bestIdx = 2;
  int bestDiff = 1000;
  for (uint8_t i = 0; i < sizeof(LEGACY_PERCENTS); ++i) {
    const int diff = pct >= LEGACY_PERCENTS[i] ? (pct - LEGACY_PERCENTS[i]) : (LEGACY_PERCENTS[i] - pct);
    if (diff < bestDiff) {
      bestDiff = diff;
      bestIdx = i;
    }
  }
  return bestIdx;
}

// Clamps a DCNA margin into upstream's 5..40 px range for downgrade compatibility.
constexpr uint8_t legacyMarginFromPx(const uint8_t px) {
  if (px <= 5) return 5;
  if (px >= 40) return 40;
  return static_cast<uint8_t>(((px + 2) / 5) * 5);
}

constexpr float lineCompressionFromPercent(const uint8_t pct) {
  return static_cast<float>(clampLinePercent(pct)) / 100.0f;
}

constexpr MigratedReaderLayout migrateLegacyReaderLayout(const bool hasMarginH, const int savedMarginH,
                                                         const bool hasMarginV, const int savedMarginV,
                                                         const bool hasLinePercent, const int savedLinePercent,
                                                         const uint8_t legacyMargin, const uint8_t legacyLineSpacing) {
  MigratedReaderLayout out;
  out.marginH = hasMarginH ? clampMargin(savedMarginH) : clampMargin(legacyMargin);
  out.marginV = hasMarginV ? clampMargin(savedMarginV) : clampMargin(legacyMargin);
  out.linePercent = hasLinePercent ? clampLinePercent(savedLinePercent) : linePercentFromLegacyIndex(legacyLineSpacing);
  out.migrated = !hasMarginH || !hasMarginV || !hasLinePercent;
  return out;
}

}  // namespace dcna
