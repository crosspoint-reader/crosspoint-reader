#include <gtest/gtest.h>

#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <string>

#include "HalStorage.h"
#include "Memory.h"
#include "ReadingStats.h"

namespace {
constexpr const char* LOG_PATH = "/.crosspoint/reading_sessions.jsonl";
const ReadingStatsDurationFormats ENGLISH_FORMATS{"%us", "%um", "%uh", "%uh %02um"};

int64_t utcEpoch(const int year, const int month, const int day, const int hour, const int minute) {
  struct tm t = {};
  t.tm_year = year - 1900;
  t.tm_mon = month - 1;
  t.tm_mday = day;
  t.tm_hour = hour;
  t.tm_min = minute;
  return static_cast<int64_t>(std::mktime(&t));
}

void addLine(std::string& log, const int64_t start, const unsigned secs, const int tz, const char* title,
             const char* path, const int from = 0, const int to = 0) {
  char line[384];
  std::snprintf(line, sizeof(line),
                "{\"doc\":\"0123456789abcdef0123456789abcdef\",\"start\":%lld,\"secs\":%u,\"tz\":%d,"
                "\"from\":%d,\"to\":%d,\"title\":\"%s\",\"path\":\"%s\"}\n",
                static_cast<long long>(start), secs, tz, from, to, title, path);
  log += line;
}

class ReadingStatsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    setenv("TZ", "UTC", 1);
    tzset();
    Storage.clearFile();
  }
  void TearDown() override { Storage.clearFile(); }
};

TEST_F(ReadingStatsTest, FormatsDurationsWithLocalizedTemplates) {
  char buf[32];
  ReadingStats::formatDuration(0, ENGLISH_FORMATS, buf, sizeof(buf));
  EXPECT_STREQ(buf, "0m");
  ReadingStats::formatDuration(45, ENGLISH_FORMATS, buf, sizeof(buf));
  EXPECT_STREQ(buf, "45s");
  ReadingStats::formatDuration(60, ENGLISH_FORMATS, buf, sizeof(buf));
  EXPECT_STREQ(buf, "1m");
  ReadingStats::formatDuration(3599, ENGLISH_FORMATS, buf, sizeof(buf));
  EXPECT_STREQ(buf, "1h");
  ReadingStats::formatDuration(3780, ENGLISH_FORMATS, buf, sizeof(buf));
  EXPECT_STREQ(buf, "1h 03m");
  ReadingStats::formatDuration(6 * 3600 + 20 * 60, ENGLISH_FORMATS, buf, sizeof(buf));
  EXPECT_STREQ(buf, "6h 20m");

  const ReadingStatsDurationFormats custom{"%u sec", "%u min", "%u hr", "%u hr %02u min"};
  ReadingStats::formatDuration(0, custom, buf, sizeof(buf));
  EXPECT_STREQ(buf, "0 min");
  ReadingStats::formatDuration(45, custom, buf, sizeof(buf));
  EXPECT_STREQ(buf, "45 sec");
  ReadingStats::formatDuration(3780, custom, buf, sizeof(buf));
  EXPECT_STREQ(buf, "1 hr 03 min");
}

TEST_F(ReadingStatsTest, MissingLogIsAnEmptyLoadedHistory) {
  ReadingStats stats;
  ASSERT_TRUE(stats.load(utcEpoch(2026, 12, 24, 12, 0)));
  EXPECT_TRUE(stats.loaded);
  EXPECT_TRUE(stats.hasClock);
  EXPECT_EQ(stats.totalSessions, 0u);
  EXPECT_EQ(stats.totalSeconds, 0u);
  EXPECT_EQ(stats.activeDays, 0u);
  EXPECT_EQ(stats.bookCount, 0);
  EXPECT_EQ(stats.startedBooks, 0u);
  EXPECT_EQ(stats.finishedBooks, 0u);
}

TEST_F(ReadingStatsTest, AggregatesTotalsStreaksChartsAndBooks) {
  std::string log;
  // Thursday 2026-12-24.
  addLine(log, utcEpoch(2026, 12, 24, 9, 30), 1500, 0, "Alpha", "/books/a.epub", 1000, 2500);
  addLine(log, utcEpoch(2026, 12, 23, 23, 30), 1200, 0, "Alpha", "/books/a.epub", 2500, 6000);
  addLine(log, utcEpoch(2026, 12, 23, 23, 50), 1200, 0, "Beta", "/books/b.epub", 9000, 10000);
  addLine(log, utcEpoch(2026, 12, 21, 8, 0), 600, 0, "Beta", "/books/b.epub", 0, 10000);
  addLine(log, utcEpoch(2026, 12, 20, 12, 0), 60, 0, "", "/dir/Gamma.epub", 0, 500);
  // Ignored records: too short, invalid start, corrupt JSON.
  addLine(log, utcEpoch(2026, 12, 24, 10, 0), 5, 0, "TooShort", "/books/x.epub");
  addLine(log, 0, 120, 0, "NoStart", "/books/y.epub");
  log += "{corrupt\n";
  Storage.setFile(LOG_PATH, log);

  ReadingStats stats;
  ASSERT_TRUE(stats.load(utcEpoch(2026, 12, 24, 12, 0)));
  EXPECT_TRUE(stats.loaded);
  EXPECT_TRUE(stats.hasClock);
  EXPECT_EQ(stats.totalSeconds, 4560u);
  EXPECT_EQ(stats.totalSessions, 5u);
  EXPECT_EQ(stats.todaySeconds, 1500u);
  EXPECT_EQ(stats.activeDays, 4u);
  EXPECT_EQ(stats.currentStreak, 2u);
  EXPECT_EQ(stats.longestStreak, 2u);
  EXPECT_EQ(stats.todayWeekIndex, 3);
  EXPECT_EQ(stats.startedBooks, 3u);
  EXPECT_EQ(stats.finishedBooks, 1u);

  const uint32_t expectedWeek[7] = {600, 0, 2400, 1500, 0, 0, 0};
  for (int i = 0; i < 7; ++i) EXPECT_EQ(stats.weekSeconds[i], expectedWeek[i]) << i;

  // Session 3 crosses midnight (23:50 + 1200s): 600s in hour 23 and 600s in hour 0.
  EXPECT_EQ(stats.hourlySeconds[0], 600u);
  EXPECT_EQ(stats.hourlySeconds[8], 600u);
  EXPECT_EQ(stats.hourlySeconds[9], 1500u);
  EXPECT_EQ(stats.hourlySeconds[12], 60u);
  EXPECT_EQ(stats.hourlySeconds[23], 1800u);

  ASSERT_EQ(stats.bookCount, 3);
  EXPECT_STREQ(stats.books[0].title, "Alpha");
  EXPECT_EQ(stats.books[0].seconds, 2700u);
  EXPECT_EQ(stats.books[0].sessions, 2u);
  EXPECT_EQ(stats.books[0].maxProgressBp, 6000u);
  EXPECT_FALSE(stats.books[0].finished);
  EXPECT_STREQ(stats.books[1].title, "Beta");
  EXPECT_EQ(stats.books[1].seconds, 1800u);
  EXPECT_EQ(stats.books[1].sessions, 2u);
  EXPECT_TRUE(stats.books[1].finished);
  EXPECT_STREQ(stats.books[2].title, "Gamma.epub");
  EXPECT_EQ(stats.books[2].seconds, 60u);
  EXPECT_EQ(stats.books[2].maxProgressBp, 500u);
  EXPECT_FALSE(stats.books[2].finished);
}

TEST_F(ReadingStatsTest, UsesStoredTimezoneOffsetForLocalDayAndHour) {
  std::string log;
  // UTC 23:30 on the 23rd is 00:30 on the 24th at UTC+01:00.
  addLine(log, utcEpoch(2026, 12, 23, 23, 30), 300, 60, "Night", "/books/night.epub");
  Storage.setFile(LOG_PATH, log);

  ReadingStats stats;
  ASSERT_TRUE(stats.load(utcEpoch(2026, 12, 24, 12, 0)));
  EXPECT_EQ(stats.todaySeconds, 300u);
  EXPECT_EQ(stats.activeDays, 1u);
  EXPECT_EQ(stats.todayWeekIndex, 3);
  EXPECT_EQ(stats.weekSeconds[3], 300u);
  EXPECT_EQ(stats.hourlySeconds[0], 300u);
}

TEST_F(ReadingStatsTest, KeepsStreakAliveWhenTodayHasNoSessionYet) {
  std::string log;
  addLine(log, utcEpoch(2026, 12, 22, 10, 0), 60, 0, "Book", "/books/a.epub");
  addLine(log, utcEpoch(2026, 12, 23, 10, 0), 60, 0, "Book", "/books/a.epub");
  Storage.setFile(LOG_PATH, log);

  ReadingStats stats;
  ASSERT_TRUE(stats.load(utcEpoch(2026, 12, 24, 12, 0)));
  EXPECT_EQ(stats.todaySeconds, 0u);
  EXPECT_EQ(stats.activeDays, 2u);
  EXPECT_EQ(stats.currentStreak, 2u);
  EXPECT_EQ(stats.longestStreak, 2u);
  EXPECT_EQ(stats.todayWeekIndex, 3);
  EXPECT_EQ(stats.weekSeconds[1], 60u);
  EXPECT_EQ(stats.weekSeconds[2], 60u);
  EXPECT_EQ(stats.weekSeconds[3], 0u);
}

TEST_F(ReadingStatsTest, WithoutClockUsesLatestDayAndDoesNotInventToday) {
  std::string log;
  addLine(log, utcEpoch(2026, 12, 22, 10, 0), 60, 0, "Book", "/books/a.epub");
  addLine(log, utcEpoch(2026, 12, 23, 10, 0), 120, 0, "Book", "/books/a.epub");
  Storage.setFile(LOG_PATH, log);

  ReadingStats stats;
  ASSERT_TRUE(stats.load(0));
  EXPECT_FALSE(stats.hasClock);
  EXPECT_EQ(stats.todaySeconds, 0u);
  EXPECT_EQ(stats.currentStreak, 2u);
  EXPECT_EQ(stats.todayWeekIndex, 2);  // Latest reading day: Wednesday.
  EXPECT_EQ(stats.weekSeconds[0], 0u);
  EXPECT_EQ(stats.weekSeconds[1], 60u);
  EXPECT_EQ(stats.weekSeconds[2], 120u);
}

TEST_F(ReadingStatsTest, KeepsTheSixteenMostRecentlyReadBooks) {
  std::string log;
  const int64_t base = utcEpoch(2026, 12, 1, 12, 0);
  for (int i = 0; i < 18; ++i) {
    char title[24];
    char path[48];
    std::snprintf(title, sizeof(title), "Book %02d", i);
    std::snprintf(path, sizeof(path), "/books/book-%02d.epub", i);
    addLine(log, base + i * 3600, 60, 0, title, path, 0, 100 * i);
  }
  Storage.setFile(LOG_PATH, log);

  ReadingStats stats;
  ASSERT_TRUE(stats.load(base + 20 * 3600));
  ASSERT_EQ(stats.bookCount, 16);
  EXPECT_EQ(stats.startedBooks, 18u);
  EXPECT_EQ(stats.finishedBooks, 0u);
  EXPECT_STREQ(stats.books[0].title, "Book 17");
  EXPECT_STREQ(stats.books[15].title, "Book 02");
}

TEST_F(ReadingStatsTest, RevisitedBookKeepsItsFullHistoryAfterEviction) {
  std::string log;
  const int64_t base = utcEpoch(2026, 12, 1, 12, 0);
  addLine(log, base, 600, 0, "Returning", "/books/returning.epub", 0, 10000);
  for (int i = 0; i < 16; ++i) {
    char title[24];
    char path[48];
    std::snprintf(title, sizeof(title), "Other %02d", i);
    std::snprintf(path, sizeof(path), "/books/other-%02d.epub", i);
    addLine(log, base + (i + 1) * 3600, 60, 0, title, path);
  }
  addLine(log, base + 20 * 3600, 300, 0, "Returning", "/books/returning.epub", 10000, 10000);
  Storage.setFile(LOG_PATH, log);

  ReadingStats stats;
  ASSERT_TRUE(stats.load(base + 22 * 3600));
  ASSERT_EQ(stats.bookCount, 16);
  EXPECT_EQ(stats.startedBooks, 17u);
  EXPECT_EQ(stats.finishedBooks, 1u);
  EXPECT_STREQ(stats.books[0].title, "Returning");
  EXPECT_EQ(stats.books[0].seconds, 900u);
  EXPECT_EQ(stats.books[0].sessions, 2u);
  EXPECT_EQ(stats.books[0].maxProgressBp, 10000u);
  EXPECT_TRUE(stats.books[0].finished);
}

TEST_F(ReadingStatsTest, AllHistoryCountsIncludeEvictedFinishedBooks) {
  std::string log;
  const int64_t base = utcEpoch(2026, 12, 1, 12, 0);
  addLine(log, base, 60, 0, "OldFinished", "/books/old.epub", 0, 10000);
  for (int i = 0; i < 16; ++i) {
    char title[24];
    char path[48];
    std::snprintf(title, sizeof(title), "Recent %02d", i);
    std::snprintf(path, sizeof(path), "/books/recent-%02d.epub", i);
    addLine(log, base + (i + 1) * 3600, 60, 0, title, path);
  }
  Storage.setFile(LOG_PATH, log);

  ReadingStats stats;
  ASSERT_TRUE(stats.load(base + 20 * 3600));
  ASSERT_EQ(stats.bookCount, 16);
  EXPECT_EQ(stats.startedBooks, 17u);
  EXPECT_EQ(stats.finishedBooks, 1u);
  EXPECT_STREQ(stats.books[0].title, "Recent 15");
}

TEST_F(ReadingStatsTest, ReadFailureInEitherPassFailsLoad) {
  std::string log;
  addLine(log, utcEpoch(2026, 12, 24, 9, 30), 60, 0, "Book", "/books/a.epub");
  addLine(log, utcEpoch(2026, 12, 23, 9, 30), 60, 0, "Book", "/books/a.epub");
  Storage.setFile(LOG_PATH, log);
  const size_t firstLineEnd = log.find('\n') + 1;

  Storage.setReadFailure(1, firstLineEnd);
  ReadingStats firstPassStats;
  EXPECT_FALSE(firstPassStats.load(utcEpoch(2026, 12, 24, 12, 0)));
  EXPECT_FALSE(firstPassStats.loaded);

  Storage.clearFile();
  Storage.setFile(LOG_PATH, log);
  Storage.setReadFailure(2, firstLineEnd);
  ReadingStats secondPassStats;
  EXPECT_FALSE(secondPassStats.load(utcEpoch(2026, 12, 24, 12, 0)));
  EXPECT_FALSE(secondPassStats.loaded);
}

TEST_F(ReadingStatsTest, LoaderCanBeSteppedIncrementally) {
  std::string log;
  addLine(log, utcEpoch(2026, 12, 24, 9, 30), 600, 0, "Book", "/books/a.epub");
  addLine(log, utcEpoch(2026, 12, 23, 9, 30), 300, 0, "Book", "/books/a.epub");
  Storage.setFile(LOG_PATH, log);

  ReadingStats stats;
  ReadingStatsLoader loader;
  auto status = loader.begin(stats, utcEpoch(2026, 12, 24, 12, 0));
  ASSERT_EQ(status, ReadingStatsLoader::Status::Loading);
  EXPECT_TRUE(loader.active());
  int steps = 0;
  while (status == ReadingStatsLoader::Status::Loading && steps < 100) {
    status = loader.step(1);
    ++steps;
  }
  EXPECT_EQ(status, ReadingStatsLoader::Status::Done);
  EXPECT_GT(steps, 1);
  EXPECT_FALSE(loader.active());
  EXPECT_TRUE(stats.loaded);
  EXPECT_EQ(stats.totalSeconds, 900u);
  EXPECT_EQ(stats.todaySeconds, 600u);
  EXPECT_EQ(stats.startedBooks, 1u);

  ReadingStats cancelledStats;
  auto begun = loader.begin(cancelledStats, utcEpoch(2026, 12, 24, 12, 0));
  ASSERT_EQ(begun, ReadingStatsLoader::Status::Loading);
  loader.cancel();
  EXPECT_FALSE(loader.active());
}
}  // namespace
