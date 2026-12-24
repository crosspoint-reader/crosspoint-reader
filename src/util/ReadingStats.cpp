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
constexpr int64_t MAX_DAY_SPAN = 40000;  // > the full 2000..2100 date range

struct SessionRecord {
  int64_t start = 0;
  int tz = 0;
  uint32_t secs = 0;
  int to = 0;
  const char* title = "";
  const char* path = "";
};

enum class LineStatus : uint8_t { Ok, Eof, Error };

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

int64_t localDayForEpoch(const int64_t wallClock, bool& valid) {
  if (wallClock < MIN_CLOCK || wallClock >= MAX_CLOCK) {
    valid = false;
    return 0;
  }
  const time_t clock = static_cast<time_t>(wallClock);
  struct tm local = {};
  localtime_r(&clock, &local);
  valid = true;
  return daysFromCivil(local.tm_year + 1900, static_cast<unsigned>(local.tm_mon + 1),
                       static_cast<unsigned>(local.tm_mday));
}

void resetStats(ReadingStats& stats) {
  stats.totalSeconds = 0;
  stats.totalSessions = 0;
  stats.activeDays = 0;
  stats.currentStreak = 0;
  stats.longestStreak = 0;
  stats.todaySeconds = 0;
  stats.startedBooks = 0;
  stats.finishedBooks = 0;
  for (uint32_t& day : stats.weekSeconds) day = 0;
  for (uint32_t& hour : stats.hourlySeconds) hour = 0;
  for (ReadingStatsBook& book : stats.books) book = ReadingStatsBook{};
  stats.bookCount = 0;
  stats.loaded = false;
  stats.hasClock = false;
  stats.todayWeekIndex = -1;
}

// Distinguishes normal EOF from a short/seek/read failure, so a transient
// storage error aborts the load instead of silently truncating the history.
LineStatus readLine(HalFile& file, size_t& offset, char* line, const size_t size) {
  size_t next = offset;
  bool overlong = false;
  while (true) {
    const size_t fileSize = file.size();
    if (next >= fileSize) return LineStatus::Eof;
    if (!file.seek(next)) return LineStatus::Error;
    const int got = file.read(line, size - 1);
    if (got <= 0) return LineStatus::Error;
    if (const void* newline = memchr(line, '\n', got)) {
      const size_t length = static_cast<const char*>(newline) - line;
      line[overlong ? 0 : length] = '\0';
      offset = next + length + 1;
      return LineStatus::Ok;
    }
    if (static_cast<size_t>(got) < size - 1) {
      // A short read without a newline is only EOF when it reached the file
      // end (an unfinished final line is ignored, as in the sync uploader).
      return next + static_cast<size_t>(got) >= fileSize ? LineStatus::Eof : LineStatus::Error;
    }
    overlong = true;
    next += static_cast<size_t>(got);
  }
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

const char* bookIdentity(const SessionRecord& session) {
  return (session.path && *session.path) ? session.path : session.title;
}
}  // namespace

void ReadingStats::formatDuration(const uint32_t seconds, const ReadingStatsDurationFormats& formats, char* out,
                                  const size_t outSize) {
  if (!out || outSize == 0) return;
  if (!formats.seconds || !formats.minutes || !formats.hours || !formats.hoursMinutes) {
    out[0] = '\0';
    return;
  }
  if (seconds == 0) {
    std::snprintf(out, outSize, formats.minutes, 0u);
    return;
  }
  if (seconds < 60) {
    std::snprintf(out, outSize, formats.seconds, static_cast<unsigned>(seconds));
    return;
  }
  // Round to the nearest minute so 59m40s rounds up to 1h, matching how people
  // read their totals. Keep whole hours as "1h" instead of "1h 0m".
  const uint32_t minutes = (seconds + 30) / 60;
  if (minutes < 60) {
    std::snprintf(out, outSize, formats.minutes, static_cast<unsigned>(minutes));
    return;
  }
  const uint32_t hours = minutes / 60;
  const uint32_t rest = minutes % 60;
  if (rest == 0) {
    std::snprintf(out, outSize, formats.hours, static_cast<unsigned>(hours));
  } else {
    std::snprintf(out, outSize, formats.hoursMinutes, static_cast<unsigned>(hours), static_cast<unsigned>(rest));
  }
}

struct ReadingStatsLoader::Impl {
  struct Candidate {
    uint32_t key = 0;
    int64_t lastStart = 0;
  };

  ReadingStats* out = nullptr;
  HalFile file;
  std::unique_ptr<char[]> line;
  JsonDocument doc;
  bool hasClock = false;
  int64_t todayDay = 0;

  bool firstPass = true;
  size_t offset = 0;
  int64_t firstDay = 0;
  int64_t lastDay = 0;
  bool anyDay = false;
  Candidate candidates[ReadingStats::MAX_BOOKS] = {};
  int candidateCount = 0;

  int64_t weekStart = 0;
  std::unique_ptr<uint64_t[]> activeBits;
  size_t activeWords = 0;
  std::unique_ptr<uint32_t[]> allKeys;
  std::unique_ptr<uint64_t[]> finishedBits;
  size_t allCapacity = 0;
  size_t allCount = 0;
  uint32_t allFinished = 0;

  ~Impl() {
    if (file) file.close();
  }

  void closeFile() {
    if (file) file.close();
  }

  void addBookCandidate(const uint32_t key, const int64_t start) {
    for (int i = 0; i < candidateCount; ++i) {
      if (candidates[i].key == key) {
        if (start > candidates[i].lastStart) candidates[i].lastStart = start;
        return;
      }
    }
    if (candidateCount < ReadingStats::MAX_BOOKS) {
      candidates[candidateCount++] = Candidate{key, start};
      return;
    }
    // Keep the 16 most recently read books. Their full history is aggregated
    // in the second pass once the final retained keys are known.
    int oldest = 0;
    for (int i = 1; i < candidateCount; ++i) {
      if (candidates[i].lastStart < candidates[oldest].lastStart) oldest = i;
    }
    if (start > candidates[oldest].lastStart) {
      candidates[oldest] = Candidate{key, start};
    }
  }

  bool firstPassSession(const SessionRecord& session, const int64_t localEpoch, const int64_t day) {
    if (!anyDay) {
      firstDay = lastDay = day;
      anyDay = true;
    } else if (day < firstDay) {
      firstDay = day;
    } else if (day > lastDay) {
      lastDay = day;
    }

    out->totalSeconds += session.secs;
    out->totalSessions++;

    // Time-of-day histogram: split sessions that cross an hour boundary.
    int64_t cursor = localEpoch;
    const int64_t endEpoch = localEpoch + session.secs;
    int guard = 0;
    while (cursor < endEpoch && guard++ < 200) {
      const int hour = static_cast<int>(floorMod(cursor, SECONDS_PER_DAY) / 3600);
      const int64_t nextHour = cursor - floorMod(cursor, 3600) + 3600;
      const int64_t chunkEnd = std::min(endEpoch, nextHour);
      const uint32_t chunk = static_cast<uint32_t>(chunkEnd - cursor);
      if (hour >= 0 && hour < 24) out->hourlySeconds[hour] += chunk;
      cursor = chunkEnd;
    }

    const uint32_t key = hashString(bookIdentity(session));
    addBookCandidate(key, session.start);
    return true;
  }

  ReadingStatsLoader::Status prepareSecondPass() {
    if (!anyDay) {
      out->loaded = true;
      return ReadingStatsLoader::Status::Done;
    }
    const int64_t referenceDay = hasClock ? todayDay : lastDay;
    weekStart = referenceDay - weekdayFromDay(referenceDay);
    out->todayWeekIndex = static_cast<int8_t>(referenceDay - weekStart);

    const int64_t span = lastDay - firstDay + 1;
    if (span <= 0 || span > MAX_DAY_SPAN) {
      LOG_ERR("RSTAT", "Reading history day span out of range");
      return ReadingStatsLoader::Status::Failed;
    }
    activeWords = static_cast<size_t>((span + 63) / 64);
    activeBits = makeUniqueNoThrow<uint64_t[]>(activeWords);
    if (!activeBits) {
      LOG_ERR("RSTAT", "OOM reading day map (%zu bytes)", activeWords * sizeof(uint64_t));
      return ReadingStatsLoader::Status::Failed;
    }
    std::memset(activeBits.get(), 0, activeWords * sizeof(uint64_t));

    allCapacity = static_cast<size_t>(out->totalSessions);
    const uint64_t keysBytes = static_cast<uint64_t>(allCapacity) * sizeof(uint32_t);
    const uint64_t bitWords = (static_cast<uint64_t>(allCapacity) + 63) / 64;
    const uint64_t bitsBytes = bitWords * sizeof(uint64_t);
    if (allCapacity == 0 || keysBytes + bitsBytes > static_cast<uint64_t>(SIZE_MAX)) {
      LOG_ERR("RSTAT", "Reading history too large to index");
      return ReadingStatsLoader::Status::Failed;
    }
    allKeys = makeUniqueNoThrow<uint32_t[]>(allCapacity);
    finishedBits = makeUniqueNoThrow<uint64_t[]>(static_cast<size_t>(bitWords));
    if (!allKeys || !finishedBits) {
      LOG_ERR("RSTAT", "OOM reading book index (%llu bytes)", static_cast<unsigned long long>(keysBytes + bitsBytes));
      return ReadingStatsLoader::Status::Failed;
    }
    std::memset(finishedBits.get(), 0, static_cast<size_t>(bitsBytes));
    allCount = 0;
    allFinished = 0;

    out->bookCount = static_cast<uint8_t>(candidateCount);
    for (int i = 0; i < candidateCount; ++i) out->books[i].key = candidates[i].key;

    HalFile reopened = Storage.open(LOG_PATH);
    if (!reopened) {
      LOG_ERR("RSTAT", "Failed to reopen reading session log");
      return ReadingStatsLoader::Status::Failed;
    }
    file = std::move(reopened);
    offset = 0;
    firstPass = false;
    return ReadingStatsLoader::Status::Loading;
  }

  bool secondPassSession(const SessionRecord& session, const int64_t day) {
    // The file must match the range sized in the first pass; otherwise do not
    // publish aggregates built from two different snapshots.
    if (day < firstDay || day > lastDay) {
      LOG_ERR("RSTAT", "Reading history changed while statistics loaded");
      return false;
    }
    if (day >= weekStart && day < weekStart + 7) {
      out->weekSeconds[day - weekStart] += session.secs;
    }
    if (hasClock && day == todayDay) out->todaySeconds += session.secs;
    const size_t dayIndex = static_cast<size_t>(day - firstDay);
    activeBits[dayIndex >> 6] |= (uint64_t{1} << (dayIndex & 63));

    const uint32_t key = hashString(bookIdentity(session));
    for (int i = 0; i < candidateCount; ++i) {
      if (candidates[i].key != key) continue;
      ReadingStatsBook& book = out->books[i];
      book.seconds += session.secs;
      if (book.sessions < UINT16_MAX) book.sessions++;
      if (session.start > book.lastStart) book.lastStart = session.start;
      const int progress = std::clamp(session.to, 0, 10000);
      if (progress > book.maxProgressBp) book.maxProgressBp = static_cast<uint16_t>(progress);
      if (progress >= 10000) book.finished = true;
      copyTitle(book.title, sizeof(book.title), session.title, session.path);
      break;
    }

    size_t allIndex = allCount;
    for (size_t i = 0; i < allCount; ++i) {
      if (allKeys[i] == key) {
        allIndex = i;
        break;
      }
    }
    if (allIndex == allCount) {
      if (allCount >= allCapacity) {
        LOG_ERR("RSTAT", "Reading book index exceeded session capacity");
        return false;
      }
      allKeys[allCount++] = key;
    }
    if (session.to >= 10000) {
      const uint64_t mask = uint64_t{1} << (allIndex & 63);
      uint64_t& word = finishedBits[allIndex >> 6];
      if ((word & mask) == 0) {
        word |= mask;
        allFinished++;
      }
    }
    return true;
  }

  ReadingStatsLoader::Status finish() {
    for (int i = 0; i < candidateCount; ++i) {
      if (out->books[i].sessions == 0) {
        LOG_ERR("RSTAT", "Reading history changed while statistics loaded");
        return ReadingStatsLoader::Status::Failed;
      }
    }
    auto isActive = [&](const int64_t day) {
      if (day < firstDay || day > lastDay) return false;
      const size_t index = static_cast<size_t>(day - firstDay);
      return (activeBits[index >> 6] & (uint64_t{1} << (index & 63))) != 0;
    };
    uint32_t run = 0;
    for (int64_t day = firstDay; day <= lastDay; ++day) {
      if (isActive(day)) {
        out->activeDays++;
        run++;
        if (run > out->longestStreak) out->longestStreak = run;
      } else {
        run = 0;
      }
    }
    // A streak survives today until it is missed: if today has no session yet,
    // count back from yesterday so the card does not drop to zero each morning.
    int64_t streakDay = hasClock ? todayDay : lastDay;
    if (hasClock && !isActive(streakDay)) --streakDay;
    while (isActive(streakDay)) {
      out->currentStreak++;
      --streakDay;
    }

    out->startedBooks = static_cast<uint32_t>(allCount);
    out->finishedBooks = allFinished;
    std::sort(out->books, out->books + out->bookCount,
              [](const ReadingStatsBook& a, const ReadingStatsBook& b) { return a.lastStart > b.lastStart; });
    out->loaded = true;
    return ReadingStatsLoader::Status::Done;
  }

  ReadingStatsLoader::Status step(const size_t maxLines) {
    size_t processed = 0;
    while (maxLines == 0 || processed < maxLines) {
      const LineStatus lineStatus = readLine(file, offset, line.get(), MAX_LINE + 1);
      if (lineStatus == LineStatus::Error) {
        LOG_ERR("RSTAT", "Failed to read reading session log");
        closeFile();
        return ReadingStatsLoader::Status::Failed;
      }
      if (lineStatus == LineStatus::Eof) {
        closeFile();
        return firstPass ? prepareSecondPass() : finish();
      }
      processed++;
      SessionRecord session;
      if (!parseLine(doc, line.get(), session)) continue;
      const int64_t localEpoch = session.start + static_cast<int64_t>(session.tz) * 60;
      const int64_t day = floorDiv(localEpoch, SECONDS_PER_DAY);
      const bool ok = firstPass ? firstPassSession(session, localEpoch, day) : secondPassSession(session, day);
      if (!ok) {
        closeFile();
        return ReadingStatsLoader::Status::Failed;
      }
    }
    return ReadingStatsLoader::Status::Loading;
  }
};

ReadingStatsLoader::ReadingStatsLoader() = default;
ReadingStatsLoader::~ReadingStatsLoader() { cancel(); }

void ReadingStatsLoader::cancel() {
  impl_.reset();
  status_ = Status::Failed;
}

bool ReadingStatsLoader::active() const { return impl_ != nullptr; }

ReadingStatsLoader::Status ReadingStatsLoader::begin(ReadingStats& out, const int64_t nowEpoch) {
  cancel();
  resetStats(out);
  bool clockValid = false;
  const int64_t todayDay = localDayForEpoch(nowEpoch, clockValid);
  out.hasClock = clockValid;
  if (!Storage.exists(LOG_PATH)) {
    out.loaded = true;
    status_ = Status::Done;
    return status_;
  }

  auto impl = makeUniqueNoThrow<Impl>();
  if (!impl) {
    LOG_ERR("RSTAT", "OOM reading statistics loader (%zu bytes)", sizeof(Impl));
    status_ = Status::Failed;
    return status_;
  }
  impl->out = &out;
  impl->hasClock = clockValid;
  impl->todayDay = todayDay;
  impl->line = makeUniqueNoThrow<char[]>(MAX_LINE + 1);
  if (!impl->line) {
    LOG_ERR("RSTAT", "OOM reading session log (%zu bytes)", MAX_LINE + 1);
    status_ = Status::Failed;
    return status_;
  }
  HalFile opened = Storage.open(LOG_PATH);
  if (!opened) {
    LOG_ERR("RSTAT", "Failed to open reading session log");
    status_ = Status::Failed;
    return status_;
  }
  impl->file = std::move(opened);
  impl_ = std::move(impl);
  status_ = Status::Loading;
  return status_;
}

ReadingStatsLoader::Status ReadingStatsLoader::step(const size_t maxLines) {
  if (!impl_) return status_;
  const Status next = impl_->step(maxLines);
  if (next != Status::Loading) {
    impl_.reset();
    status_ = next;
  }
  return status_;
}

bool ReadingStats::load(const int64_t nowEpoch) {
  ReadingStatsLoader loader;
  ReadingStatsLoader::Status status = loader.begin(*this, nowEpoch);
  while (status == ReadingStatsLoader::Status::Loading) status = loader.step(0);
  return status == ReadingStatsLoader::Status::Done;
}
