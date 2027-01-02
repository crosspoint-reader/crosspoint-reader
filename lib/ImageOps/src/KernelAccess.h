#pragma once
#if defined(ARDUINO) || defined(ESP_PLATFORM)
#include <sdkconfig.h>
#endif

#include <cstddef>
#include <cstdint>

#if CONFIG_IDF_TARGET_ESP32S31
#include <esp_memory_utils.h>
#if LOG_LEVEL >= 2
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <cassert>
#endif
#endif

namespace imageops {

// Development builds stop if the calling task is not pinned to the core with the vector unit.
// Call this for every span, also for those that need no kernel, so that a wrong task always shows.
inline void assertVectorCore() {
#if CONFIG_IDF_TARGET_ESP32S31 && LOG_LEVEL >= 2
  assert(xTaskGetCoreID(xTaskGetCurrentTaskHandle()) == 1 && "SIMD on the ESP32-S31 needs a task pinned to core 1");
#endif
}

// Whether the kernels can work on this buffer directly. If not, copy it through an aligned stack buffer.
inline bool kernelCanAccess(const void* buffer, size_t alignment = 16) {
#if CONFIG_IDF_TARGET_ESP32S31
  // Small heap blocks can be in LP RAM, which the vector unit cannot access.
  if (esp_ptr_in_rtc_dram_fast(buffer)) return false;
#endif
  return reinterpret_cast<uintptr_t>(buffer) % alignment == 0;
}

}  // namespace imageops
