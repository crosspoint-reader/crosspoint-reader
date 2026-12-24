#pragma once

#include <stddef.h>
#include <stdint.h>

#include <memory>

// Aggregated reading statistics derived from the offline session log
// (`/.crosspoint/reading_sessions.jsonl`). The log is never modified or
// uploaded by this feature.
struct ReadingStatsBook {
  char title[96] = {};
  uint32_t key = 0;  // FNV-1a hash of the book path
  uint32_t seconds = 0;
  int64_t lastStart = 0;  // UTC epoch of the last session
  uint16_t sessions = 0;
  uint16_t maxProgressBp = 0;  // furthest `to` progress seen, in basis points
  bool finished = false;       // a session reached 100% (`to >= 10000`)
};

// Localized duration templates supplied by the UI layer. Each string is a
// printf format taking one or two unsigned values.
struct ReadingStatsDurationFormats {
  const char* seconds = nullptr;
  const char* minutes = nullptr;
  const char* hours = nullptr;
  const char* hoursMinutes = nullptr;
};

struct ReadingStats {
  static constexpr int MAX_BOOKS = 16;

  uint32_t totalSeconds = 0;
  uint32_t totalSessions = 0;
  uint32_t activeDays = 0;
  uint32_t currentStreak = 0;
  uint32_t longestStreak = 0;
  uint32_t todaySeconds = 0;
  uint32_t startedBooks = 0;        // distinct books across the whole history
  uint32_t finishedBooks = 0;       // distinct books with at least one 100% session
  uint32_t weekSeconds[7] = {};     // Monday..Sunday of the reference week
  uint32_t hourlySeconds[24] = {};  // local time-of-day distribution

  // Only the MAX_BOOKS most recently read books are retained for the list,
  // but their aggregates cover their complete history in the log.
  ReadingStatsBook books[MAX_BOOKS] = {};
  uint8_t bookCount = 0;

  bool loaded = false;
  bool hasClock = false;       // reference clock is plausible; today/streak use it
  int8_t todayWeekIndex = -1;  // 0..6 in weekSeconds for today, or the latest reading day

  // Convenience synchronous load with an explicit wall-clock epoch so callers
  // (and tests) can pin "today". Pass 0 to simulate a device without a usable
  // clock. Missing log file is a valid empty history; returns false when the
  // log exists but cannot be read or its aggregates cannot be allocated.
  bool load(int64_t nowEpoch);

  // Compact duration using UI-supplied localized templates.
  static void formatDuration(uint32_t seconds, const ReadingStatsDurationFormats& formats, char* out, size_t outSize);
};

// Incremental loader for the session log. The activity steps it from the main
// loop so large histories never block Back handling or sleep transitions.
class ReadingStatsLoader {
 public:
  enum class Status : uint8_t { Loading, Done, Failed };

  ReadingStatsLoader();
  ~ReadingStatsLoader();
  ReadingStatsLoader(const ReadingStatsLoader&) = delete;
  ReadingStatsLoader& operator=(const ReadingStatsLoader&) = delete;

  // Resets `out` and opens the log. Returns Loading when work remains, Done
  // for a missing/empty log, or Failed on an allocation or storage error.
  Status begin(ReadingStats& out, int64_t nowEpoch);
  // Processes at most maxLines log lines of the current pass (0 = unlimited).
  Status step(size_t maxLines = 8);
  // Stops an in-progress load and releases its file and buffers.
  void cancel();
  bool active() const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
  Status status_ = Status::Failed;
};
