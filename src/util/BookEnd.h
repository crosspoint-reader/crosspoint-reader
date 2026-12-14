#pragma once

#include <cstdint>

// Whether a position is the book's last page: the last page of the last chapter, once that
// chapter's layout is final (a partial layout's page total is still an estimate).
inline bool isLastPageOfBook(const int spine, const int spineCount, const int page, const int totalPages,
                             const bool chapterComplete) {
  return chapterComplete && spineCount > 0 && spine == spineCount - 1 && totalPages > 0 && page >= totalPages - 1;
}

// The whole-percent figure for a book position measured at the end of its page, as the reader's
// status bar shows it. Rounding must not report a book finished before its end: only a position
// confirmed as the end reads 100%.
inline int bookPercentAtPageEnd(const float bookFraction, const bool atEnd) {
  if (atEnd) return 100;
  const int percent = static_cast<int>(bookFraction * 100.0f + 0.5f);
  return percent < 0 ? 0 : percent > 99 ? 99 : percent;
}

// Home's percent for a saved page. before, through and bookSize are the text sizes before the
// saved chapter, through it and of the whole book. Only the end-of-book position (spine == spine
// count, where the text before it is the whole book) reads 100%.
inline int savedBookPercent(const uint32_t before, const uint32_t through, const uint32_t bookSize, const int page,
                            const int totalPages) {
  if (bookSize == 0) return 0;
  float fraction = totalPages > 0 && page != UINT16_MAX ? float(page + 1) / float(totalPages) : 0.0f;
  fraction = fraction < 0.0f ? 0.0f : fraction > 1.0f ? 1.0f : fraction;
  const float progress = (float(before) + fraction * float(through - before)) / float(bookSize);
  return bookPercentAtPageEnd(progress, before == bookSize);
}
