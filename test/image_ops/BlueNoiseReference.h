#pragma once

#include <algorithm>
#include <cstdint>

inline uint8_t blueNoiseReference(int gray, unsigned x, unsigned y) {
  constexpr int ranks[8][8] = {
      {17, 63, 1, 26, 7, 49, 30, 41},  {10, 38, 55, 44, 23, 12, 17, 58}, {51, 40, 19, 5, 60, 32, 45, 4},
      {33, 15, 36, 50, 23, 6, 57, 24}, {59, 3, 52, 14, 34, 44, 31, 11},  {22, 42, 25, 62, 0, 53, 18, 47},
      {54, 8, 38, 13, 28, 39, 9, 35},  {27, 48, 21, 46, 56, 16, 61, 2},
  };
  const int adjusted = gray + 5 * (ranks[y % 8][x % 8] / 4) - 40;
  return std::clamp(adjusted, 0, 255) / 64;
}
