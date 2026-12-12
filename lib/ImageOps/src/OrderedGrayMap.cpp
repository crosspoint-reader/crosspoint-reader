#include "OrderedDither.h"

#if USE_SIMD_S3_PIE
#include <algorithm>
#endif

namespace imageops {

bool buildOrderedGrayMap(OrderedGrayMap& map, const uint8_t levels[4]) {
  if (levels[0] != 0 || levels[3] != 255 || levels[0] >= levels[1] || levels[1] >= levels[2] ||
      levels[2] >= levels[3]) {
    return false;
  }
  constexpr int TILE_PIXELS = 64;
  int darkerInput = 0;
  int darkerSum = TILE_PIXELS * levels[0];
  int target = 0;
  // Tile brightness never decreases, so one sweep assigns each target to its nearest attainable mean.
  for (int input = 1; input < 256; ++input) {
    int brighterSum = 0;
    for (const auto& row : BLUE_NOISE_OFFSETS) {
      for (const auto offset : row) brighterSum += levels[quantizeDitheredGray(input + offset)];
    }
    if (brighterSum == darkerSum) continue;

    // At the midpoint between two attainable means, prefer the darker one.
    const int midpoint = (darkerSum + brighterSum) / (2 * TILE_PIXELS);
    for (; target <= midpoint; ++target) map.values[target] = darkerInput;
    darkerInput = input;
    darkerSum = brighterSum;
  }
  for (; target < 256; ++target) map.values[target] = darkerInput;

#if USE_SIMD_S3_PIE
  // For each level boundary, find the first original gray whose remapped value crosses it.
  for (int y = 0; y < 8; ++y) {
    for (int level = 1; level < 4; ++level) {
      for (int x = 0; x < 8; ++x) {
        const int offset = BLUE_NOISE_OFFSETS[y][x];
        const auto first = std::partition_point(map.values.begin(), map.values.end(), [offset, level](uint8_t gray) {
          return quantizeDitheredGray(gray + offset) < level;
        });
        // White reaches level 3 at every phase, so the boundary is always in [0, 255].
        map.thresholds[y][level - 1][x] = static_cast<int8_t>((first - map.values.begin()) - 128);
      }
    }
  }
#endif
  return true;
}

}  // namespace imageops
