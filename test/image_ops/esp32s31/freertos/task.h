#pragma once
#include <cstddef>

// Host stand-in for the FreeRTOS header: the test runs on core 1. Counts how often it is asked.
inline size_t coreChecks = 0;

inline void* xTaskGetCurrentTaskHandle() { return nullptr; }
inline int xTaskGetCoreID(void*) {
  ++coreChecks;
  return 1;
}
