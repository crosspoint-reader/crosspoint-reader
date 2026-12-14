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

// A 1000-byte book: chapters of 600 and 400 bytes; the last one has 5 pages.
TEST(BookEnd, SavedPercentCountsTheSavedPage) {
  EXPECT_EQ(savedBookPercent(0, 600, 1000, 0, 3, false), 20);
  EXPECT_EQ(savedBookPercent(600, 1000, 1000, 3, 5, false), 92);
}

TEST(BookEnd, SavedLastPageStopsAtNinetyNine) {
  // The saved page alone cannot confirm the end: its page total may be an estimate.
  EXPECT_EQ(savedBookPercent(600, 1000, 1000, 4, 5, false), 99);
}

TEST(BookEnd, EndOfBookPositionReadsHundred) {
  // spine == spine count: the text before it is the whole book.
  EXPECT_EQ(savedBookPercent(1000, 1000, 1000, 0, 0, true), 100);
}

TEST(BookEnd, EmptyTrailingChapterIsNotTheEnd) {
  // Cumulative sizes [100, 100]: spine 1 has no text, but only spine 2 (the spine count) is the end.
  EXPECT_EQ(savedBookPercent(100, 100, 100, 0, 1, false), 99);
}

TEST(BookEnd, UnknownSavedPageCountsFromTheChapterStart) {
  EXPECT_EQ(savedBookPercent(600, 1000, 1000, UINT16_MAX, 5, false), 60);
  EXPECT_EQ(savedBookPercent(600, 1000, 1000, 2, 0, false), 60);
}

}  // namespace
