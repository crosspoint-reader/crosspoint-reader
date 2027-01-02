#pragma once

#include <FreeInkNeural.h>

#include <cstdint>

// Section caches identify each family independently of its selected size.
inline constexpr int READER_FONT_BASE = 0x464E0000;
constexpr int readerFontId(const uint8_t family, const uint8_t pointSize) {
  return READER_FONT_BASE | (int(family) << 8) | pointSize;
}
inline constexpr int NOTOSANS_12_FONT_ID = readerFontId(FIN_NOTO_SANS, 12);
inline constexpr int NOTOSANS_14_FONT_ID = readerFontId(FIN_NOTO_SANS, 14);
inline constexpr int NOTOSANS_16_FONT_ID = readerFontId(FIN_NOTO_SANS, 16);
inline constexpr int NOTOSANS_18_FONT_ID = readerFontId(FIN_NOTO_SANS, 18);
inline constexpr int UI_10_FONT_ID = 1322569422;
inline constexpr int UI_12_FONT_ID = 1831230762;
inline constexpr int SMALL_FONT_ID = -1769521860;
