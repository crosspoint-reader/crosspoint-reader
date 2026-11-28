#pragma once

#include <cstdint>
#include <string>

// Reading speed for the status bar's time left: the forward pages read in a book, with the seconds
// and the text they covered. Kept per book in its cache, so an estimate is there from the first
// page of the next session. Totals are halved once they grow large, so recent reading weighs more
// than last month's. Both measures hold when the font size or margins change how much fits on a
// page.
//
// Text is measured two ways. Characters (furigana and whitespace not counted) are what the reader
// actually reads; book progress (basis points) is a share of the chapter files' bytes, markup
// included, so a chapter thick with ruby or styling looks longer than it reads. Characters are
// used where the book has them; progress is the fallback.
//
// Long pages are trimmed so one break does not skew the speed, but a slow page is often a real one
// (a lookup, a hard sentence). The time trimmed off is kept: estimates are scaled by untrimmed over
// trimmed time, so the total matches how long this book actually takes to read.
class ReadingPace {
 public:
  // charsDelta < 0: the characters on the page are not known.
  void addPage(uint32_t seconds, int progressDeltaBp, int32_t charsDelta = -1);
  // Estimated seconds for `pages` more pages / `bp` more book progress / `chars` more characters;
  // -1 until enough is known.
  int secondsForPages(int pages) const;
  int secondsForProgress(float bp) const;
  int secondsForChars(uint32_t chars) const;

  void load(const std::string& path);
  void save(const std::string& path) const;

 private:
  static constexpr uint32_t MIN_PAGES = 5;
  static constexpr uint32_t DECAY_AT_PAGES = 400;
  // A page held longer than this many times the average counts as that long: the reader was
  // looking something up or looked away, not reading slower.
  static constexpr uint32_t MAX_PAGE_FACTOR = 3;
  // The correction needs this much reading behind it, and stays within these bounds (percent).
  static constexpr uint32_t CALIBRATE_AFTER_SECONDS = 30 * 60;
  static constexpr uint32_t MAX_CORRECTION_PCT = 250;
  // Untrimmed time still stops here per page: up to 10 min is lookups and thinking, beyond is a break.
  static constexpr uint32_t MAX_READING_PAGE_SECONDS = 10 * 60;

  float correction() const;
  int scaled(float seconds) const;

  uint32_t pages_ = 0;
  uint32_t seconds_ = 0;
  uint32_t progressBp_ = 0;
  // The pages whose characters were known, kept apart so each speed has its own sample.
  uint32_t charPages_ = 0;
  uint32_t charSeconds_ = 0;
  uint32_t chars_ = 0;
  // Page time before trimming, for the same pages as seconds_.
  uint32_t rawSeconds_ = 0;
};
