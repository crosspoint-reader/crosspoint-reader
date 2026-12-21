#pragma once

#include <cstdint>

#include "Utf8.h"

// Hebrew and Arabic text whose marks (niqqud, cantillation, harakat) the
// shaper places from the font's anchors. Text without marks never shapes.
namespace rtlmarks {

constexpr uint32_t CGJ = 0x034F;  // steers mark order in Hebrew Bible texts

// Letters that show a font draws the script.
constexpr uint32_t HEBREW_PROBE = 0x05D0;
constexpr uint32_t ARABIC_PROBE = 0x0627;

constexpr bool isArabicMark(const uint32_t cp) {
  return (cp >= 0x0610 && cp <= 0x061A) || (cp >= 0x064B && cp <= 0x065F) || cp == 0x0670 ||
         (cp >= 0x06D6 && cp <= 0x06DC) || (cp >= 0x06DF && cp <= 0x06E4) || cp == 0x06E7 || cp == 0x06E8 ||
         (cp >= 0x06EA && cp <= 0x06ED);
}

inline bool isMark(const uint32_t cp) { return isHebrewMark(cp) || isArabicMark(cp) || cp == CGJ; }

// Codepoints of a Hebrew run: the block and its presentation forms.
constexpr bool isHebrew(const uint32_t cp) {
  return (cp >= 0x0591 && cp <= 0x05F4) || (cp >= 0xFB1D && cp <= 0xFB4F);
}

// Codepoints of an Arabic run: letters, their presentation forms and marks.
// Digits and punctuation stay out: they do not run right to left.
constexpr bool isArabic(const uint32_t cp) {
  return isArabicMark(cp) || (cp >= 0x0620 && cp <= 0x064A) || (cp >= 0x066E && cp <= 0x06D3) || cp == 0x06D5 ||
         (cp >= 0x06E5 && cp <= 0x06E6) || (cp >= 0x06EE && cp <= 0x06EF) || (cp >= 0x06FA && cp <= 0x06FF) ||
         (cp >= 0xFB50 && cp <= 0xFDFB) || (cp >= 0xFE70 && cp <= 0xFEFC);
}

// Whether the UTF-8 sequence at `p` is a Hebrew or Arabic mark.
inline bool startsMark(const unsigned char* p) {
  if (p[0] < 0xD6 || p[0] > 0xDB) return false;
  const uint32_t cp = ((p[0] & 0x1Fu) << 6) | (p[1] & 0x3Fu);
  return isHebrewMark(cp) || isArabicMark(cp);
}

}  // namespace rtlmarks
