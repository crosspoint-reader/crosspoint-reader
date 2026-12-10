#pragma once
#include <cstdint>

namespace fake {
inline int64_t now = 1800000000;
inline int64_t systemNow = now;
inline int64_t syncCorrection = 0;
}  // namespace fake
namespace trustedtime {
inline int64_t trustedNow() { return fake::now; }
inline int64_t systemNow() { return fake::systemNow; }
inline int64_t syncCorrection() { return fake::syncCorrection; }
inline bool plausible(const int64_t epoch) { return epoch >= 1735689600 && epoch <= 4102444800; }
inline bool syncedClock(int64_t& now, int64_t& correction) {
  now = fake::systemNow;
  correction = fake::syncCorrection;
  return plausible(now);
}
}  // namespace trustedtime
