#pragma once

#include <array>
#include <cstdint>

#include "ImageOpsConfig.h"

namespace imageops {

inline constexpr auto BLUE_NOISE_OFFSETS = [] {
  constexpr uint8_t ranks[8][8] = {
      {17, 63, 1, 26, 7, 49, 30, 41},  {10, 29, 55, 43, 37, 12, 20, 58}, {51, 40, 19, 5, 60, 32, 45, 4},
      {33, 15, 36, 50, 23, 6, 57, 24}, {59, 3, 52, 14, 34, 44, 31, 11},  {22, 42, 25, 62, 0, 53, 18, 47},
      {54, 8, 38, 13, 28, 39, 9, 35},  {27, 48, 21, 46, 56, 16, 61, 2},
  };
  std::array<std::array<int8_t, 8>, 8> offsets{};
  // Group four ranks per offset to preserve the Bayer range and step (-40 to +35 by 5).
  for (int y = 0; y < 8; ++y) {
    for (int x = 0; x < 8; ++x) offsets[y][x] = (ranks[y][x] / 4 - 8) * 5;
  }
  return offsets;
}();

inline uint8_t quantizeDitheredGray(int gray) {
  if (gray < 0) gray = 0;
  if (gray > 255) gray = 255;
  return static_cast<uint8_t>(gray >> 6);
}

struct OrderedGrayMap {
  std::array<uint8_t, 256> values;
#if USE_SIMD_S3_PIE
  // [tile row][output level minus one][tile column], biased for signed comparisons.
  alignas(8) std::array<std::array<std::array<int8_t, 8>, 3>, 8> thresholds;
  static_assert(sizeof(thresholds[0]) == 3 * 8, "S3 loads three consecutive 8-byte threshold vectors");
#endif
};

// Invert the mean brightness over the tile. Return false for an invalid panel palette.
[[nodiscard]] bool buildOrderedGrayMap(OrderedGrayMap& map, const uint8_t levels[4]);

// Apply ordered dithering at an absolute logical pixel coordinate.
inline uint8_t applyOrderedDither4Level(uint8_t gray, int x, int y, const OrderedGrayMap* grayMap = nullptr) {
  const uint8_t mappedGray = grayMap ? grayMap->values[gray] : gray;
  return quantizeDitheredGray(mappedGray + BLUE_NOISE_OFFSETS[y & 7][x & 7]);
}

}  // namespace imageops
