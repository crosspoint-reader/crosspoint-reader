#pragma once

#include <cstddef>
#include <cstdint>

// Production builds omit the legacy bitmap loader. Compatibility tests opt in.
#ifndef CROSSPOINT_CPFONT
#define CROSSPOINT_CPFONT 0
#endif

// The download catalog uses ordinary version 3 families. The SDK defines the regional format.
#define INKFONT_VERSION 3

// Sizes offered for an .inkfont.
inline constexpr uint8_t INKFONT_MIN_POINT_SIZE = 8, INKFONT_MAX_POINT_SIZE = 22;

class SdCardFont;

#if CROSSPOINT_CPFONT
#include <map>
using SdCardFontMap = std::map<int, SdCardFont*>;
#else
// Keep the renderer's lookup and removal interface without allocating a map.
struct SdCardFontMap {
  size_t count(int) const { return 0; }
  void erase(int) {}
};
#endif
