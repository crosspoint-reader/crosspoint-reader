#pragma once

#include "EpdFontFamily.h"

namespace builtinFonts {
inline const EpdFontData* builtin = nullptr;  // The font treated as a built-in one
inline int pagesBegun = 0, pagesReserved = 0, pagesEntered = 0, pagesLeft = 0, cachesFreed = 0;

inline bool isBuiltin(const EpdFontData* data) { return data && data == builtin; }
inline void beginPage() { ++pagesBegun; }
inline void endPage() { ++cachesFreed; }
inline void releaseLetters() {}
inline void enterPage() { ++pagesEntered; }
inline void leavePage() { ++pagesLeft; }
inline void (*onReserve)(const char*) = nullptr;
inline void reservePage(const EpdFontData*, const char* text) {
  ++pagesReserved;
  if (onReserve) onReserve(text);
}
}  // namespace builtinFonts
