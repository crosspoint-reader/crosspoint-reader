#include "ReadingStats.h"

#include <ArduinoJson.h>
#include <HalStorage.h>
#include <Logging.h>
#include <Memory.h>
#include <Utf8.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <ctime>

namespace {
constexpr char LOG_PATH[] = "/.crosspoint/reading_sessions.jsonl";
constexpr size_t MAX_LINE = 512;
constexpr int64_t MIN_START = 946684800;   // 2000-01-01
constexpr int64_t MAX_START = 4102444800;  // 2100-01-01
constexpr uint32_t MIN_SECONDS = 10;
constexpr uint32_t MAX_SECONDS = 7 * 86400;
constexpr int64_t MIN_CLOCK = 1577836800;  // 2020-01-01
constexpr int64_t MAX_CLOCK = 4102444800;  // 2100-01-01
constexpr int64_t SECONDS_PER_DAY = 86400;

struct SessionRecord {
  int64_t start = 0;
  int tz = 0;
  uint32_t secs = 0;
  int to = 0;
  const char* title = "";
  const char* path = "";
};

int64_t floorDiv(const int64_t a, const int64_t b) {
  int64_t q = a / b;
  if ((a % b) != 0 && ((a < 0) != (b < 0))) --q;
  return q;
}

int64_t floorMod(const int64_t a, const int64_t b) {
  const int64_t r = a % b;
  return r < 0 ? r + b : r;
}

// Days since 1970-01-01 for a proleptic Gregorian civil date (Howard Hinnant's
// algorithm), so local dates come from localtime_r fields without relying on
// non-standard tm_gmtoff.
int64_t daysFromCivil(int year, const unsigned month, const unsigned day) {
  year -= month <= 2;
  const int era = (year >= 0 ? year : year - 399) / 400;
  const unsigned yoe = static_cast<unsigned>(year - era * 400);
  const unsigned doy = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return static_cast<int64_t>(era) * 146097 + static_cast<int64_t>(doe) - 719468;
}

// Monday = 0 .. Sunday = 6 (1970-01-01 was a Thursday).
int weekdayFromDay(const int64_t day) { return static_cast<int>(floorMod(day + 3, 7)); }

bool readLine(HalFile& file, size_t& offset, char* line, const size_t size) {
  size_t next = offset;
  bool overlong = false;
  while (file.seek(next)) {
    const int got = file.read(line, size - 1);
    if (got <= 0) return false;
    if (const void* newline = memchr(line, '\n', got)) {
      const size_t length = static_cast<const char*>(newline) - line;
      line[overlong ? 0 : length] = '\0';
      offset = next + length + 1;
      return true;
    }
    if (static_cast<size_t>(got) < size - 1) return false;
    overlong = true;
    next += got;
  }
  return false;
}

bool parseLine(JsonDocument& doc, char* line, SessionRecord& out) {
  if (line[0] == '\0') return false;
  doc.clear();
  if (deserializeJson(doc, line) != DeserializationError::Ok) return false;
  out.start = doc["start"] | static_cast<int64_t>(0);
  out.tz = std::clamp(doc["tz"] | 0, -720, 840);
  out.secs = doc["secs"] | static_cast<uint32_t>(0);
  out.to = doc["to"] | 0;
  out.title = doc["title"] | "";
  out.path = doc["path"] | "";
  if (out.start < MIN_START || out.start >= MAX_START) return false;
  if (out.secs < MIN_SECONDS || out.secs > MAX_SECONDS) return false;
  return true;
}

uint32_t hashString(const char* value) {
  uint32_t hash = 2166136261u;
  for (const char* p = value; p && *p; ++p) {
    hash ^= static_cast<uint8_t>(*p);
    hash *= 16777619u;
  }
  return hash;
}

const char* baseName(const char* path) {
  if (!path || !*path) return "";
  const char* slash = strrchr(path, '/');
  return slash ? slash + 1 : path;
}

void copyTitle(char* destination, const size_t size, const char* title, const char* path) {
  if (size == 0) return;
  const char* raw = (title && *title) ? title : baseName(path);
  if (!raw || !*raw) raw = "?";
  std::snprintf(destination, size, "%s", raw);
  const int safe = utf8SafeTruncateBuffer(destination, static_cast<int>(size - 1));
  destination[safe < 0 ? 0 : safe] = '\0';
}

}  // namespace

void ReadingStats::formatDuration(const uint32_t seconds, char* out, const size_t outSize) {
  if (!out || outSize == 0) return;
  if (seconds == 0) {
    std::snprintf(out, outSize, "0m");
    return;
  }
  if (seconds < 60) {
    std::snprintf(out, outSize, "%us", static_cast<unsigned>(seconds));
    return;
  }
  // Round to the nearest minute so 59m40s rounds up to 1h, matching how people
  // read their totals. Keep whole hours as "1h" instead of "1h 0m".
  const uint32_t minutes = (seconds + 30) / 60;
  if (minutes < 60) {
    std::snprintf(out, outSize, "%um", static_cast<unsigned>(minutes));
    return;
  }
  const uint32_t hours = minutes / 60;
  const uint32_t rest = minutes % 60;
  if (rest == 0) {
    std::snprintf(out, outSize, "%uh", static_cast<unsigned>(hours));
  } else {
    std::snprintf(out, outSize, "%uh %02um", static_cast<unsigned>(hours), static_cast<unsigned>(rest));
  }
}

bool ReadingStats::load() { return load(static_cast<int64_t>(time(nullptr))); }

bool ReadingStats::load(const int64_t wallClock) {
  *this = ReadingStats{};
  int64_t todayDay = 0;
  if (wallClock >= MIN_CLOCK && wallClock < MAX_CLOCK) {
    const time_t clock = static_cast<time_t>(wallClock);
    struct tm local = {};
    localtime_r(&clock, &local);
    todayDay = daysFromCivil(local.tm_year + 1900, static_cast<unsigned>(local.tm_mon + 1),
                             static_cast<unsigned>(local.tm_mday));
    hasClock = true;
  }
  if (!Storage.exists(LOG_PATH)) {
    loaded = true;
    return true;
  }

  HalFile file = Storage.open(LOG_PATH);
  if (!file) {
    LOG_ERR("RSTAT", "Failed to open reading session log");
    loaded = true;
    return false;
  }

  const auto line = makeUniqueNoThrow<char[]>(MAX_LINE + 1);
  if (!line) {
    LOG_ERR("RSTAT", "OOM reading session log (%zu bytes)", MAX_LINE + 1);
    file.close();
    loaded = true;
    return false;
  }

  JsonDocument doc;

  int64_t firstDay = 0;
  int64_t lastDay = 0;
  bool anyDay = false;
  size_t offset = 0;

  while (readLine(file, offset, line.get(), MAX_LINE + 1)) {
    SessionRecord session;
    if (!parseLine(doc, line.get(), session)) continue;
    const int64_t localEpoch = session.start + static_cast<int64_t>(session.tz) * 60;
    const int64_t day = floorDiv(localEpoch, SECONDS_PER_DAY);
    if (!anyDay) {
      firstDay = lastDay = day;
      anyDay = true;
    } else if (day < firstDay) {
      firstDay = day;
    } else if (day > lastDay) {
      lastDay = day;
    }

    totalSeconds += session.secs;
    totalSessions++;

    // Time-of-day histogram: split sessions that cross an hour boundary so
    // early-morning reading lands in both hours proportionally.
    int64_t cursor = localEpoch;
    const int64_t endEpoch = localEpoch + session.secs;
    int guard = 0;
    while (cursor < endEpoch && guard++ < 200) {
      const int hour = static_cast<int>(floorMod(cursor, SECONDS_PER_DAY) / 3600);
      const int64_t nextHour = cursor - floorMod(cursor, 3600) + 3600;
      const int64_t chunkEnd = std::min(endEpoch, nextHour);
      const uint32_t chunk = static_cast<uint32_t>(chunkEnd - cursor);
      if (hour >= 0 && hour < 24) hourlySeconds[hour] += chunk;
      cursor = chunkEnd;
    }

    const char* identity = (session.path && *session.path) ? session.path : session.title;
    const uint32_t key = hashString(identity);
    ReadingStatsBook* book = nullptr;
    for (int i = 0; i < bookCount; ++i) {
      if (books[i].key == key) {
        book = &books[i];
        break;
      }
    }
    if (!book) {
      if (bookCount < MAX_BOOKS) {
        book = &books[bookCount++];
        book->key = key;
      } else {
        // Keep the most recently read books when the list is full: replace
        // the least recently read slot only if this session is newer.
        int oldest = 0;
        for (int i = 1; i < bookCount; ++i) {
          if (books[i].lastStart < books[oldest].lastStart) oldest = i;
        }
        if (session.start > books[oldest].lastStart) {
          book = &books[oldest];
          *book = ReadingStatsBook{};
          book->key = key;
        }
      }
    }
    if (book) {
      book->seconds += session.secs;
      if (book->sessions < UINT16_MAX) book->sessions++;
      if (session.start > book->lastStart) book->lastStart = session.start;
      const int progress = std::clamp(session.to, 0, 10000);
      if (progress > book->maxProgressBp) book->maxProgressBp = static_cast<uint16_t>(progress);
      if (progress >= 10000) book->finished = true;
      copyTitle(book->title, sizeof(book->title), session.title, session.path);
    }
  }
  file.close();

  if (!anyDay) {
    loaded = true;
    return true;
  }

  const int64_t referenceDay = hasClock ? todayDay : lastDay;
  const int64_t weekStart = referenceDay - weekdayFromDay(referenceDay);
  // Reference day controls the highlighted weekday even without a clock (latest reading day).
  todayWeekIndex = static_cast<int8_t>(referenceDay - weekStart);

  // Second pass: active-day set, streaks and current-week chart. A bit per day
  // between the first and last recorded session keeps this tiny even for years
  // of history.
  const int64_t span = lastDay - firstDay + 1;
  const bool canTrackDays = span > 0 && span <= 40000;  // ~110 years, 5 KB of bits
  const size_t words = canTrackDays ? static_cast<size_t>((span + 63) / 64) : 0;
  std::unique_ptr<uint64_t[]> activeBits;
  if (canTrackDays) activeBits = makeUniqueNoThrow<uint64_t[]>(words);
  if (activeBits) {
    std::memset(activeBits.get(), 0, words * sizeof(uint64_t));
  } else if (canTrackDays) {
    LOG_ERR("RSTAT", "OOM reading day map (%zu bytes)", words * sizeof(uint64_t));
  }

  file = Storage.open(LOG_PATH);
  if (!file) {
    LOG_ERR("RSTAT", "Failed to reopen reading session log");
    loaded = true;
    return false;
  }
  offset = 0;
  while (readLine(file, offset, line.get(), MAX_LINE + 1)) {
    SessionRecord session;
    if (!parseLine(doc, line.get(), session)) continue;
    const int64_t localEpoch = session.start + static_cast<int64_t>(session.tz) * 60;
    const int64_t day = floorDiv(localEpoch, SECONDS_PER_DAY);
    if (day >= weekStart && day < weekStart + 7) {
      weekSeconds[day - weekStart] += session.secs;
    }
    if (hasClock && day == todayDay) todaySeconds += session.secs;
    if (activeBits) {
      const size_t index = static_cast<size_t>(day - firstDay);
      activeBits[index >> 6] |= (uint64_t{1} << (index & 63));
    }
  }
  file.close();

  if (!activeBits) {
    std::sort(books, books + bookCount,
              [](const ReadingStatsBook& a, const ReadingStatsBook& b) { return a.lastStart > b.lastStart; });
    loaded = true;
    return true;
  }

  auto isActive = [&](const int64_t day) {
    if (day < firstDay || day > lastDay) return false;
    const size_t index = static_cast<size_t>(day - firstDay);
    return (activeBits[index >> 6] & (uint64_t{1} << (index & 63))) != 0;
  };

  uint32_t run = 0;
  for (int64_t day = firstDay; day <= lastDay; ++day) {
    if (isActive(day)) {
      activeDays++;
      run++;
      if (run > longestStreak) longestStreak = run;
    } else {
      run = 0;
    }
  }

  // A streak survives today until it is missed: if today has no session yet,
  // count back from yesterday so the card does not drop to zero each morning.
  int64_t streakDay = hasClock ? todayDay : lastDay;
  if (hasClock && !isActive(streakDay)) --streakDay;
  while (isActive(streakDay)) {
    currentStreak++;
    --streakDay;
  }

  std::sort(books, books + bookCount,
            [](const ReadingStatsBook& a, const ReadingStatsBook& b) { return a.lastStart > b.lastStart; });
  loaded = true;
  return true;
}
