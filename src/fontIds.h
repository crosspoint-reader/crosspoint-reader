#pragma once

#include <noto/Config.h>

#include <cstdint>

// Tells builds with different built-in fonts apart: a layout saved by one has the wrong widths in another.
inline constexpr int BUILTIN_FONT_SET =
    (FREEINK_NOTO_SERIF ? 0 : 1) + (FREEINK_NOTO_INDIC ? 0 : 2) + (FREEINK_NOTO_CJK ? 0 : 4);

// IDs of the built-in fonts in GfxRenderer. They are saved in section caches, so changing one needs a
// new SECTION_FILE_VERSION. The last byte of a reader font's ID is its point size.
inline constexpr int READER_SANS_ID = 0x46520000 + (BUILTIN_FONT_SET << 8);
inline constexpr int READER_SERIF_ID = 0x46530000 + (BUILTIN_FONT_SET << 8);
constexpr int readerFontId(const bool serif, const uint8_t pointSize) {
  return (serif ? READER_SERIF_ID : READER_SANS_ID) + pointSize;
}

inline constexpr int NOTOSANS_12_FONT_ID = readerFontId(false, 12);
inline constexpr int NOTOSANS_14_FONT_ID = readerFontId(false, 14);
inline constexpr int NOTOSANS_16_FONT_ID = readerFontId(false, 16);
inline constexpr int NOTOSANS_18_FONT_ID = readerFontId(false, 18);
inline constexpr int UI_10_FONT_ID = 1322569422;
inline constexpr int UI_12_FONT_ID = 1831230762;
inline constexpr int SMALL_FONT_ID = -1769521860;
