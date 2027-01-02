#include <gtest/gtest.h>

#include "util/ReadingMark.h"

TEST(ReadingMarkTest, ThePlaceTheBookOpensAtIsNotDue) {
  ReadingMark chapter;
  EXPECT_FALSE(chapter.due(ReadingMark::EVERY_CHAPTER, 4, 3, 2000));
  ReadingMark percent;
  EXPECT_FALSE(percent.due(5, 4, 3, 2000));
}

TEST(ReadingMarkTest, AChapterIsDueOnceFromItsSecondPage) {
  ReadingMark mark;
  mark.due(ReadingMark::EVERY_CHAPTER, 4, 3, 2000);
  EXPECT_FALSE(mark.due(ReadingMark::EVERY_CHAPTER, 4, 4, 2100));
  EXPECT_FALSE(mark.due(ReadingMark::EVERY_CHAPTER, 5, 0, 2200));
  EXPECT_TRUE(mark.due(ReadingMark::EVERY_CHAPTER, 5, 1, 2300));
  EXPECT_FALSE(mark.due(ReadingMark::EVERY_CHAPTER, 5, 2, 2400));
  EXPECT_TRUE(mark.due(ReadingMark::EVERY_CHAPTER, 8, 1, 6000));
}

TEST(ReadingMarkTest, GoingBackAndCatchingUpIsNotDue) {
  ReadingMark mark;
  mark.due(ReadingMark::EVERY_CHAPTER, 4, 3, 2000);
  EXPECT_TRUE(mark.due(ReadingMark::EVERY_CHAPTER, 5, 1, 2300));
  EXPECT_FALSE(mark.due(ReadingMark::EVERY_CHAPTER, 2, 1, 900));
  EXPECT_FALSE(mark.due(ReadingMark::EVERY_CHAPTER, 5, 2, 2400));
  EXPECT_TRUE(mark.due(ReadingMark::EVERY_CHAPTER, 6, 1, 3000));
}

TEST(ReadingMarkTest, PercentagePointsAreCountedFromTheStartOfTheBook) {
  ReadingMark mark;
  mark.due(5, 4, 3, 1290);
  EXPECT_FALSE(mark.due(5, 4, 4, 1499));
  EXPECT_TRUE(mark.due(5, 4, 5, 1500));
  EXPECT_FALSE(mark.due(5, 5, 0, 1990));
  EXPECT_TRUE(mark.due(5, 6, 0, 4000));  // several at once are one
  EXPECT_FALSE(mark.due(5, 6, 1, 4001));
}
