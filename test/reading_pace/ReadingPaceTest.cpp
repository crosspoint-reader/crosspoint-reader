#include <HalStorage.h>  // the stub: provides testRoot()
#include <gtest/gtest.h>

#include <cstdio>
#include <filesystem>

#include "ReadingPace.h"

namespace {

TEST(ReadingPace, NoEstimateBeforeFivePages) {
  ReadingPace pace;
  for (int i = 0; i < 4; i++) pace.addPage(60, 10);
  EXPECT_EQ(pace.secondsForProgress(100.0f), -1);
  pace.addPage(60, 10);
  EXPECT_EQ(pace.secondsForProgress(100.0f), 600);
}

TEST(ReadingPace, EstimatesByTextNotPages) {
  // 60 s per 10 bp of text: a chapter of 25 bp left takes 150 s, however many pages it fills.
  ReadingPace pace;
  for (int i = 0; i < 10; i++) pace.addPage(60, 10);
  EXPECT_EQ(pace.secondsForProgress(25.0f), 150);
  EXPECT_EQ(pace.secondsForProgress(0.5f), 3);
}

TEST(ReadingPace, CapsALongPauseAtThreeTimesTheAverage) {
  ReadingPace pace;
  for (int i = 0; i < 5; i++) pace.addPage(60, 10);
  pace.addPage(1500, 10);  // looked something up for 25 minutes
  // Counted as 180 s: 480 s over 60 bp.
  EXPECT_EQ(pace.secondsForProgress(60.0f), 480);
}

TEST(ReadingPace, EstimatesByCharactersWhenKnown) {
  // 60 s per 300 characters: 450 characters left take 90 s.
  ReadingPace pace;
  for (int i = 0; i < 5; i++) pace.addPage(60, 10, 300);
  EXPECT_EQ(pace.secondsForChars(450), 90);
}

TEST(ReadingPace, CharacterSpeedOnlyFromPagesWithACount) {
  // Pages without a count teach the progress speed but not the character speed.
  ReadingPace pace;
  for (int i = 0; i < 6; i++) pace.addPage(60, 10);
  EXPECT_EQ(pace.secondsForChars(300), -1);
  for (int i = 0; i < 5; i++) pace.addPage(30, 10, 300);
  EXPECT_EQ(pace.secondsForChars(300), 30);
}

TEST(ReadingPace, CharactersIgnoreMarkupHeavyChapters) {
  // Two chapters read at the same speed in characters; the second has twice the bytes per
  // character (ruby markup). Progress would put it at double the time; characters do not.
  ReadingPace pace;
  for (int i = 0; i < 10; i++) pace.addPage(60, 10, 300);
  for (int i = 0; i < 10; i++) pace.addPage(60, 20, 300);
  EXPECT_EQ(pace.secondsForChars(3000), 600);
}

class ReadingPaceFile : public ::testing::Test {
 protected:
  void SetUp() override {
    testRoot() = std::string("sdroot_") + ::testing::UnitTest::GetInstance()->current_test_info()->name();
    std::filesystem::remove_all(testRoot());
    std::filesystem::create_directories(testRoot());
  }
  void TearDown() override { std::filesystem::remove_all(testRoot()); }
};

TEST_F(ReadingPaceFile, SavesAndLoadsBothSpeeds) {
  ReadingPace pace;
  for (int i = 0; i < 5; i++) pace.addPage(60, 10, 300);
  pace.save("/pace.bin");
  ReadingPace loaded;
  loaded.load("/pace.bin");
  EXPECT_EQ(loaded.secondsForProgress(10.0f), 60);
  EXPECT_EQ(loaded.secondsForChars(300), 60);
}

TEST_F(ReadingPaceFile, LoadsTheOldFormatWithoutCharacters) {
  // Version 1: magic, pages, seconds, progress -- 16 bytes.
  const uint32_t values[3] = {5, 300, 50};
  FILE* f = fopen(testRootPath("/pace.bin").c_str(), "wb");
  ASSERT_NE(f, nullptr);
  fwrite("PAC1", 1, 4, f);
  fwrite(values, 4, 3, f);
  fclose(f);
  ReadingPace loaded;
  loaded.load("/pace.bin");
  EXPECT_EQ(loaded.secondsForProgress(10.0f), 60);
  EXPECT_EQ(loaded.secondsForChars(300), -1);
}

}  // namespace
