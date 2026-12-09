#include "LineGuide.h"

#if CUSTOM_DCNA_FEATURES || defined(DCNA_HOST_TEST)

#include <algorithm>
#include <cstring>
#include <limits>

namespace lineguide {

namespace {

Config g_config{};

int16_t clampToI16(const int v) {
  return static_cast<int16_t>(
      std::clamp<int>(v, std::numeric_limits<int16_t>::min(), std::numeric_limits<int16_t>::max()));
}

}  // namespace

void setConfig(const Config& c) { g_config = c; }

const Config& config() { return g_config; }

Span computeSpanFromBounds(const int minLeftX, const int maxRightX, const int baselineY, const int descent,
                           const int gapBelow, const int8_t offsetPx) {
  if (maxRightX <= minLeftX) return {};
  const int absDescent = descent < 0 ? -descent : descent;
  const int clampedOffset = std::clamp<int>(offsetPx, OFFSET_MIN, OFFSET_MAX);
  const int maxBelow = gapBelow > 0 ? std::max(gapBelow / 2, gapBelow - 3) : 0;
  // Relative to baseline: 0 sits right under a/b/c (cutting g/p/y), absDescent sits
  // right under g/p/y, and positive values move into the interline gap safely above the next line.
  const int relY = std::clamp(absDescent + clampedOffset, 0, absDescent + maxBelow);
  Span span;
  span.x0 = clampToI16(minLeftX);
  span.x1 = clampToI16(maxRightX);
  span.y = clampToI16(baselineY + relY);
  span.valid = true;
  return span;
}

Span computeSpan(const int firstX, const int lastX, const int lastW, const int baselineY, const int descent,
                 const int gapBelow, const int8_t offsetPx) {
  if (lastW <= 0) return {};
  return computeSpanFromBounds(firstX, lastX + lastW, baselineY, descent, gapBelow, offsetPx);
}

void packMarks2bpp(const Span& s, const Mode m, const int fontPx, const uint8_t ink2bpp, const int chunkX0,
                   const int chunkW, uint8_t* const out2bpp, const bool sparseLight) {
  if (chunkW <= 0 || out2bpp == nullptr) return;
  const size_t bytes = static_cast<size_t>((chunkW + 3) / 4);
  std::memset(out2bpp, 0, bytes);
  if (!s.valid || m == Mode::Off || s.x1 <= s.x0) return;

  int markW = 0;
  int step = 0;
  if (m == Mode::Dots) {
    markW = fontPx >= 28 ? 2 : 1;
    step = sparseLight ? 6 : 4;
  } else if (m == Mode::Dashes) {
    markW = sparseLight ? 2 : 3;
    step = 6;
  } else {
    return;
  }

  const uint8_t val = static_cast<uint8_t>(ink2bpp & 0x03u);
  if (val == 0) return;

  const int chunkX1 = chunkX0 + chunkW;
  const int visStart = std::max<int>(s.x0, chunkX0);
  const int visEnd = std::min<int>(s.x1, chunkX1);
  if (visStart >= visEnd) return;

  // Jump directly to the first mark whose right edge can reach visStart.
  int firstK = 0;
  if (visStart > s.x0) {
    firstK = (visStart - s.x0) / step;
    if (firstK > 0 && s.x0 + (firstK - 1) * step + markW > visStart) {
      --firstK;
    }
  }

  for (int x = s.x0 + firstK * step; x < visEnd; x += step) {
    const int p0 = std::max(x, visStart);
    const int p1 = std::min(x + markW, visEnd);
    for (int px = p0; px < p1; ++px) {
      const int rel = px - chunkX0;
      out2bpp[rel >> 2] |= static_cast<uint8_t>(val << (6 - (rel & 3) * 2));
    }
  }
}

}  // namespace lineguide

#endif
