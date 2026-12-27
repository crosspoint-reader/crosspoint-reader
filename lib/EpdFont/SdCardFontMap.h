#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <utility>

// Whether the firmware still reads .cpfont files (glyphs drawn in advance, one file per size).
#ifndef CROSSPOINT_CPFONT
#define CROSSPOINT_CPFONT 1
#endif

// Version of the .inkfont format, the last byte of its signature. Also in scripts/cpfont_version.py.
#define INKFONT_VERSION 3

// Sizes offered for an .inkfont.
inline constexpr uint8_t INKFONT_MIN_POINT_SIZE = 8, INKFONT_MAX_POINT_SIZE = 22;

class SdCardFont;

#if CROSSPOINT_CPFONT
using SdCardFontMap = std::map<int, SdCardFont*>;
#else
// Always empty, so the compiler drops the code for .cpfont fonts.
struct SdCardFontMap {
  using Entry = std::pair<const int, SdCardFont*>;
  Entry* begin() const { return nullptr; }
  Entry* end() const { return nullptr; }
  Entry* find(int) const { return nullptr; }
  size_t count(int) const { return 0; }
  void erase(int) {}
};
#endif
