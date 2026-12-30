#pragma once
#include <ctime>

namespace fake {
inline time_t chipNow = 0;  // 0: no clock chip
}
class HalClock {
 public:
  bool localTime(std::tm&) const { return false; }
  bool utcNow(time_t& out) const {
    if (fake::chipNow == 0) return false;
    out = fake::chipNow;
    return true;
  }
};
inline HalClock halClock;
