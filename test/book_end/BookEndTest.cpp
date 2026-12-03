#include <gtest/gtest.h>

#include "BookEnd.h"

namespace {

// A three-chapter book whose last chapter has 4 pages (0..3).
constexpr int SPINES = 3;
constexpr int LAST = SPINES - 1;

TEST(BookEnd, LastPageOfLastChapterIsTheEnd) { EXPECT_TRUE(isLastPageOfBook(LAST, SPINES, 3, 4, true)); }

TEST(BookEnd, EarlierPagesAreNot) {
  EXPECT_FALSE(isLastPageOfBook(LAST, SPINES, 2, 4, true));
  EXPECT_FALSE(isLastPageOfBook(LAST, SPINES, 0, 4, true));
}

TEST(BookEnd, LastPageOfAnEarlierChapterIsNot) { EXPECT_FALSE(isLastPageOfBook(LAST - 1, SPINES, 3, 4, true)); }

TEST(BookEnd, PartialLayoutIsNotTrusted) {
  // While a chapter is still being laid out its total is an estimate that can trail the reader.
  EXPECT_FALSE(isLastPageOfBook(LAST, SPINES, 3, 4, false));
}

TEST(BookEnd, OnePageLastChapterIsTheEndOnArrival) { EXPECT_TRUE(isLastPageOfBook(LAST, SPINES, 0, 1, true)); }

TEST(BookEnd, PageRunningPastTheTotalStillCounts) { EXPECT_TRUE(isLastPageOfBook(LAST, SPINES, 5, 4, true)); }

TEST(BookEnd, UnknownTotalsAreNot) {
  EXPECT_FALSE(isLastPageOfBook(LAST, SPINES, 0, 0, true));
  EXPECT_FALSE(isLastPageOfBook(0, 0, 0, 1, true));
  EXPECT_FALSE(isLastPageOfBook(LAST, SPINES, -1, 4, true));
}

TEST(BookEnd, PercentAtPageEndRounds) {
  EXPECT_EQ(bookPercentAtPageEnd(0.0f, false), 0);
  EXPECT_EQ(bookPercentAtPageEnd(0.594f, false), 59);
  EXPECT_EQ(bookPercentAtPageEnd(0.686f, false), 69);
}

TEST(BookEnd, PercentReachesHundredOnlyAtTheEnd) {
  // An unconfirmed last page (layout still running) or a long book's near-end must not read 100%.
  EXPECT_EQ(bookPercentAtPageEnd(1.0f, false), 99);
  EXPECT_EQ(bookPercentAtPageEnd(0.997f, false), 99);
  EXPECT_EQ(bookPercentAtPageEnd(1.0f, true), 100);
}

TEST(BookEnd, PercentClampsOutOfRangeFractions) { EXPECT_EQ(bookPercentAtPageEnd(-0.2f, false), 0); }

// A long book walked page by page, the way the reader and Home compute it: Epub::calculateProgress()
// (cumulative chapter sizes) at the end of each page, then bookPercentAtPageEnd() with the last-page
// rule. 120 chapters of uneven length, 3000 pages.
TEST(BookEnd, LongBookReachesHundredOnlyOnItsLastPage) {
  constexpr int CHAPTERS = 120;
  int pages[CHAPTERS];
  float size[CHAPTERS];
  float bookSize = 0;
  for (int c = 0; c < CHAPTERS; c++) {
    pages[c] = 10 + (c * 7) % 31;  // 10..40 pages
    size[c] = static_cast<float>(pages[c]) * (1800.0f + static_cast<float>((c * 13) % 400));
    bookSize += size[c];
  }
  int totalPages = 0;
  for (int c = 0; c < CHAPTERS; c++) totalPages += pages[c];
  ASSERT_GT(totalPages, 2500);

  int seen = 0, previous = 0, hundreds = 0;
  float before = 0;
  for (int c = 0; c < CHAPTERS; c++) {
    for (int p = 0; p < pages[c]; p++, seen++) {
      const float progress = (before + static_cast<float>(p + 1) / static_cast<float>(pages[c]) * size[c]) / bookSize;
      const int percent = bookPercentAtPageEnd(progress, isLastPageOfBook(c, CHAPTERS, p, pages[c], true));
      EXPECT_GE(percent, previous) << "page " << seen;
      previous = percent;
      if (percent == 100) hundreds++;
      if (seen >= totalPages - 20 && seen < totalPages - 1) EXPECT_EQ(percent, 99) << "page " << seen;
    }
    before += size[c];
  }
  EXPECT_EQ(previous, 100);  // the last page
  EXPECT_EQ(hundreds, 1);    // and only the last page
}

}  // namespace
