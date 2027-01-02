#pragma once

#include <HalClock.h>
#include <TrustedTime.h>

#include <cstdint>
#include <ctime>

namespace wallClock {

inline bool chipEpoch(int64_t& out) {
  constexpr int64_t MIN_CHIP_EPOCH = 1735689600;  // 2025-01-01
  constexpr int64_t MAX_CHIP_EPOCH = 4102444800;  // 2100-01-01
  time_t chip = 0;
  if (!halClock.utcNow(chip) || chip < MIN_CHIP_EPOCH || chip >= MAX_CHIP_EPOCH) return false;
  out = static_cast<int64_t>(chip);
  return true;
}

// Prefer the RTC because the trusted clock can stay ahead after a correction.
// Returns UTC seconds, or zero if neither clock is set. fromChip reports whether the RTC supplied the time.
inline int64_t now(bool* fromChip = nullptr) {
  int64_t chip = 0;
  const bool useChip = chipEpoch(chip);
  if (fromChip) *fromChip = useChip;
  return useChip ? chip : trustedtime::trustedNow();
}

}  // namespace wallClock
