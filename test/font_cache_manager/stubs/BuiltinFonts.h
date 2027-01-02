#pragma once

#include "EpdFontFamily.h"

namespace builtinFonts {
inline int pagesBegun = 0, pagesReserved = 0, pagesEntered = 0, pagesLeft = 0, cachesFreed = 0;

inline void beginPage() { ++pagesBegun; }
inline void endPage() { ++cachesFreed; }
inline void releaseLetters() {}
inline void enterPage() { ++pagesEntered; }
inline uint16_t planned = 0;
struct PageEstimate {
  uint16_t count = 0;
  void add(const EpdFontData*, uint32_t) { ++count; }
  void prepare() const { planned = count; }
};
inline void leavePage() { ++pagesLeft; }
}  // namespace builtinFonts
