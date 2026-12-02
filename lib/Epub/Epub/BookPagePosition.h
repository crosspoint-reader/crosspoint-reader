#pragma once
#include <algorithm>
#include <cstdint>

// A spine item whose page count is not known yet for the current layout.
constexpr uint16_t BOOK_PAGES_UNKNOWN = 0xFFFF;

// Page number within the whole book, as shown in the status bar.
struct BookPagePosition {
  int page = 0;  // 1-based
  int total = 0;
  bool exact = false;  // false while a page count is still estimated
};

// Page counts and HTML sizes of the spine items other than the current one.
struct BookPageTotals {
  uint64_t knownPages = 0;  // items with a count
  uint64_t knownBytes = 0;
  uint64_t unknownBytes = 0;      // items without a count
  uint64_t knownPagesBefore = 0;  // the same, for items before the current one
  uint64_t unknownBytesBefore = 0;
  bool othersKnown = false;  // no other item is missing a count
};

// n * num / den, rounded to nearest; 0 when den is 0. Pages stay below 2^28 (at most 4096 spine items with
// uint16_t page counts) and HTML bytes below 2^32, so n * num fits in 64 bits.
inline uint64_t scaleRounded(const uint64_t n, const uint64_t num, const uint64_t den) {
  return den > 0 ? (n * num + den / 2) / den : 0;
}

// Locate a page in the whole book. The current spine item has spineBytes of HTML and
// spinePages pages, which may be an estimate while it is still building. Items without
// a count are estimated from their HTML size and the pages per byte of the items with one.
inline BookPagePosition estimateBookPage(const BookPageTotals& others, const uint64_t spineBytes, const int pageInSpine,
                                         const int spinePages, const bool spineExact) {
  const uint64_t samplePages = others.knownPages + static_cast<uint64_t>(std::max(0, spinePages));
  const uint64_t sampleBytes = others.knownBytes + spineBytes;
  const uint64_t pagesBefore =
      others.knownPagesBefore + scaleRounded(others.unknownBytesBefore, samplePages, sampleBytes);
  const uint64_t total = samplePages + scaleRounded(others.unknownBytes, samplePages, sampleBytes);

  BookPagePosition position;
  position.page = static_cast<int>(pagesBefore) + std::max(0, pageInSpine) + 1;
  position.total = std::max(static_cast<int>(total), position.page);
  position.exact = others.othersKnown && spineExact;
  return position;
}
