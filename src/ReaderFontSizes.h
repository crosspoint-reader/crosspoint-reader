#pragma once

#include <SdCardFontRegistry.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <vector>

#include "fontIds.h"

// The built-in fonts draw at exactly these point sizes. Vector fonts have their own range (BoardFontSizes.h).
inline constexpr uint8_t BUILTIN_READER_POINT_SIZES[] = {8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22};

// Selects a built-in size without loading it; returns 0 for other font families.
inline int builtinReaderFontVariant(const int fontId, const float scale) {
  constexpr float MIN = BUILTIN_READER_POINT_SIZES[0];
  constexpr float MAX = BUILTIN_READER_POINT_SIZES[std::size(BUILTIN_READER_POINT_SIZES) - 1];
  for (const bool serif : {false, true}) {
    if ((fontId & ~0xFF) != readerFontId(serif, 0)) continue;
    const int points = fontId & 0xFF;
    if (points < MIN || points > MAX) continue;
    const float target = points * scale;
    // Shrinking rounds down; growing takes the nearest size, the smaller of two equally near.
    const float size = scale < 1.0f ? std::floor(target) : std::ceil(target - 0.5f);
    return readerFontId(serif, static_cast<uint8_t>(std::clamp(size, MIN, MAX)));
  }
  return 0;
}

// Point sizes selectable for the active reader font, ascending: the vector set
// or installed .cpfont sizes for a known SD family, otherwise the built-in set.
// Never returns empty.
std::vector<uint8_t> readerFontPointSizes(const SdCardFontRegistry* registry, const char* sdFamilyName);

// Closest entry in `sizes` (ascending, `count` > 0) to `pt`; ties resolve to the
// smaller size. Takes a raw range rather than a vector because getReaderFontId()
// runs inside the page render loop and must not allocate.
uint8_t snapToNearestPointSize(const uint8_t* sizes, size_t count, uint8_t pt);

inline uint8_t snapToNearestPointSize(const std::vector<uint8_t>& sizes, const uint8_t pt) {
  return sizes.empty() ? pt : snapToNearestPointSize(sizes.data(), sizes.size(), pt);
}
