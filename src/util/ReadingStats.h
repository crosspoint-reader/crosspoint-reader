#pragma once

#include <stddef.h>
#include <stdint.h>

// Aggregated reading statistics derived from the offline session log
// (`/.crosspoint/reading_sessions.jsonl`). Everything here is computed on
// demand from data already recorded by the reader; nothing is uploaded or
// persisted separately.
struct ReadingStatsBook {
  char title[96] = {};
  uint32_t key = 0;  // FNV-1a hash of the book path
  uint32_t seconds = 0;
  int64_t lastStart = 0;  // UTC epoch of the last session
  uint16_t sessions = 0;
  uint16_t maxProgressBp = 0;  // furthest `to` progress seen, in basis points
  bool finished = false;       // a session reached 100% (`to >= 10000`)
};

struct ReadingStats {
  static constexpr int MAX_BOOKS = 16;

  uint32_t totalSeconds = 0;
  uint32_t totalSessions = 0;
  uint32_t activeDays = 0;
  uint32_t currentStreak = 0;
  uint32_t longestStreak = 0;
  uint32_t todaySeconds = 0;
  uint32_t weekSeconds[7] = {};     // Monday..Sunday of the reference week
  uint32_t hourlySeconds[24] = {};  // local time-of-day distribution

  ReadingStatsBook books[MAX_BOOKS] = {};
  uint8_t bookCount = 0;

  bool loaded = false;
  bool hasClock = false;       // device clock is plausible; today/streak use it
  int8_t todayWeekIndex = -1;  // 0..6 in weekSeconds for today, or the latest reading day

  // Re-reads the session log and recomputes every aggregate. Missing log file
  // is a valid empty history; returns false only when the log exists but
  // cannot be opened.
  bool load();
  // Same, with an explicit wall-clock epoch so callers (and tests) can pin
  // "today". Pass 0 to simulate a device without a usable clock.
  bool load(int64_t nowEpoch);

  // Compact duration for cards and lists: "45s", "12m", "6h 20m".
  static void formatDuration(uint32_t seconds, char* out, size_t outSize);
};
