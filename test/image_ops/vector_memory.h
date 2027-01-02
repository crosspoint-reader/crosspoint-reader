#pragma once
#include <cassert>

#if CONFIG_IDF_TARGET_ESP32S31
#include <esp_memory_utils.h>
#endif

// Fails if a kernel gets memory that the chip's vector unit cannot access.
inline void assertVectorMemory([[maybe_unused]] const void* pointer) {
#if CONFIG_IDF_TARGET_ESP32S31
  assert(!esp_ptr_in_rtc_dram_fast(pointer));
#endif
}
