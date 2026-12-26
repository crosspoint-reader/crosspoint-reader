#pragma once

#include <cstddef>
#include <cstdint>

namespace JpegTestClock {
inline uint32_t nowMs = 0;
inline uint32_t stepPerReadMs = 0;
inline int vTaskDelayCalls = 0;

inline void reset(uint32_t startMs = 0, uint32_t stepMs = 0) {
  nowMs = startMs;
  stepPerReadMs = stepMs;
  vTaskDelayCalls = 0;
}
}  // namespace JpegTestClock

struct TestESP {
  size_t freeHeap = 400000;
  size_t getFreeHeap() const { return freeHeap; }
};
inline TestESP ESP;

inline uint32_t millis() {
  const uint32_t current = JpegTestClock::nowMs;
  JpegTestClock::nowMs += JpegTestClock::stepPerReadMs;
  return current;
}
