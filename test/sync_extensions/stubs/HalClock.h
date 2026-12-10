#pragma once
#include <ctime>

namespace fake {
inline bool rtcAvailable = false;
inline time_t rtcNow = 0;
}  // namespace fake

struct HalClock {
  bool utcNow(time_t& out) const {
    if (!fake::rtcAvailable) return false;
    out = fake::rtcNow;
    return true;
  }
};
inline HalClock halClock;
