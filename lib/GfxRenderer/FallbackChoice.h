#pragma once
#include <EpdFontFamily.h>
#include <Utf8.h>

// Whether a menu string is drawn with the installed font instead of the built-in one. A string is
// never split between them, so each keeps one typeface.
inline bool useFallbackFont(const EpdFontFamily& primary, const EpdFontFamily& fallback, const char* text,
                            const EpdFontFamily::Style style) {
  bool preferred = false, incomplete = false;
  const auto* cursor = reinterpret_cast<const uint8_t*>(text);
  while (const uint32_t cp = utf8NextCodepoint(&cursor)) {
    if (cp < 0x80) continue;  // The built-in fonts have ASCII
    if (!primary.hasCodepoint(cp, style)) {
      // The string would have holes. Not worth it for characters that both lack. An installed font
      // without ASCII is used too: it may be the only one with the script of the title.
      if (fallback.hasCodepoint(cp, style)) return true;
    } else if (!fallback.hasCodepoint(cp, style)) {
      incomplete = true;
    } else if (utf8IsCjkBreakable(cp)) {
      // The built-in fonts have only common Han, so titles in a list would differ in typeface.
      // An installed font that covers the whole string draws its Chinese, Japanese and Korean.
      preferred = true;
    }
  }
  if (!preferred || incomplete) return false;
  for (cursor = reinterpret_cast<const uint8_t*>(text); *cursor; ++cursor) {
    if (*cursor >= ' ' && *cursor < 0x7F && !fallback.hasCodepoint(*cursor, style)) return false;
  }
  return true;
}
