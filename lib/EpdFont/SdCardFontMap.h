#pragma once

#include <cstdint>
#include <map>

// Sizes offered for a neural family.
inline constexpr uint8_t INKFONT_MIN_POINT_SIZE = 8, INKFONT_MAX_POINT_SIZE = 22;

class SdCardFont;

using SdCardFontMap = std::map<int, SdCardFont*>;
