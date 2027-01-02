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
  const auto family = static_cast<uint8_t>(static_cast<unsigned>(fontId) >> 8);
  const int points = fontId & 0xFF;
  if (family >= FIN_FAMILY_COUNT || fontId != readerFontId(family, points) || points < MIN || points > MAX) return 0;
  const float target = points * scale;
  // Shrink down, grow to the nearest size with ties going to the smaller one.
  const float size = scale < 1.0f ? std::floor(target) : std::ceil(target - 0.5f);
  return readerFontId(family, static_cast<uint8_t>(std::clamp(size, MIN, MAX)));
}

// Point sizes selectable for the active reader font, ascending: the vector set
// or available sizes for a known SD family, otherwise the built-in set.
// Never returns empty.
std::vector<uint8_t> readerFontPointSizes(const SdCardFontRegistry* registry, const char* sdFamilyName);

// Closest entry in `sizes` (ascending, `count` > 0) to `pt`; ties resolve to the
// smaller size. Takes a raw range rather than a vector because getReaderFontId()
// runs inside the page render loop and must not allocate.
uint8_t snapToNearestPointSize(const uint8_t* sizes, size_t count, uint8_t pt);

inline uint8_t snapToNearestPointSize(const std::vector<uint8_t>& sizes, const uint8_t pt) {
  return sizes.empty() ? pt : snapToNearestPointSize(sizes.data(), sizes.size(), pt);
}
