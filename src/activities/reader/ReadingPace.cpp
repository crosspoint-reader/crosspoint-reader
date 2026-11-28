#include "ReadingPace.h"

#include <HalStorage.h>
#include <Logging.h>

#include <algorithm>
#include <cstdint>
#include <cstring>

namespace {
constexpr char MAGIC_V1[4] = {'P', 'A', 'C', '1'};
constexpr char MAGIC[4] = {'P', 'A', 'C', '2'};
}  // namespace

void ReadingPace::addPage(uint32_t seconds, const int progressDeltaBp, const int32_t charsDelta) {
  rawSeconds_ += std::min(seconds, MAX_READING_PAGE_SECONDS);
  if (pages_ >= MIN_PAGES) seconds = std::min(seconds, MAX_PAGE_FACTOR * seconds_ / pages_);
  pages_++;
  seconds_ += seconds;
  progressBp_ += static_cast<uint32_t>(std::max(0, progressDeltaBp));
  if (pages_ >= DECAY_AT_PAGES) {
    pages_ /= 2;
    seconds_ /= 2;
    progressBp_ /= 2;
    rawSeconds_ /= 2;
  }
  if (charsDelta < 0) return;
  charPages_++;
  charSeconds_ += seconds;
  chars_ += static_cast<uint32_t>(charsDelta);
  if (charPages_ >= DECAY_AT_PAGES) {
    charPages_ /= 2;
    charSeconds_ /= 2;
    chars_ /= 2;
  }
}

float ReadingPace::correction() const {
  if (rawSeconds_ < CALIBRATE_AFTER_SECONDS || seconds_ == 0) return 1.0f;
  const float ratio = static_cast<float>(rawSeconds_) / static_cast<float>(seconds_);
  return std::clamp(ratio, 1.0f, MAX_CORRECTION_PCT / 100.0f);
}

int ReadingPace::scaled(const float seconds) const {
  return static_cast<int>(std::min(seconds * correction(), static_cast<float>(INT32_MAX / 2)) + 0.5f);
}

int ReadingPace::secondsForPages(const int pages) const {
  if (pages_ < MIN_PAGES || pages < 0) return -1;
  return scaled(static_cast<float>(seconds_) * static_cast<float>(pages) / static_cast<float>(pages_));
}

int ReadingPace::secondsForProgress(const float bp) const {
  if (pages_ < MIN_PAGES || progressBp_ == 0 || bp < 0.0f) return -1;
  return scaled(static_cast<float>(seconds_) * bp / static_cast<float>(progressBp_));
}

int ReadingPace::secondsForChars(const uint32_t chars) const {
  if (charPages_ < MIN_PAGES || chars_ == 0) return -1;
  return scaled(static_cast<float>(charSeconds_) * static_cast<float>(chars) / static_cast<float>(chars_));
}

void ReadingPace::load(const std::string& path) {
  HalFile f;
  if (!Storage.openFileForRead("PACE", path.c_str(), f)) return;
  // Version 1 has no character totals or untrimmed time; they start from nothing.
  uint8_t data[32];
  const int got = f.read(data, sizeof(data));
  const bool v2 = got == static_cast<int>(sizeof(data)) && memcmp(data, MAGIC, sizeof(MAGIC)) == 0;
  const bool v1 = got >= 16 && memcmp(data, MAGIC_V1, sizeof(MAGIC_V1)) == 0;
  if (!v1 && !v2) return;
  memcpy(&pages_, data + 4, 4);
  memcpy(&seconds_, data + 8, 4);
  memcpy(&progressBp_, data + 12, 4);
  if (!v2) {
    rawSeconds_ = seconds_;  // no untrimmed time known: start with no correction
    return;
  }
  memcpy(&charPages_, data + 16, 4);
  memcpy(&charSeconds_, data + 20, 4);
  memcpy(&chars_, data + 24, 4);
  memcpy(&rawSeconds_, data + 28, 4);
}

void ReadingPace::save(const std::string& path) const {
  if (pages_ == 0) return;
  HalFile f;
  if (!Storage.openFileForWrite("PACE", path.c_str(), f)) {
    LOG_ERR("PACE", "Cannot save reading pace");
    return;
  }
  uint8_t data[32];
  memcpy(data, MAGIC, sizeof(MAGIC));
  memcpy(data + 4, &pages_, 4);
  memcpy(data + 8, &seconds_, 4);
  memcpy(data + 12, &progressBp_, 4);
  memcpy(data + 16, &charPages_, 4);
  memcpy(data + 20, &charSeconds_, 4);
  memcpy(data + 24, &chars_, 4);
  memcpy(data + 28, &rawSeconds_, 4);
  f.write(data, sizeof(data));
}
