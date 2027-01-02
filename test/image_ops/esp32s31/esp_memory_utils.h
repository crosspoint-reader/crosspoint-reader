#pragma once
#include <cstddef>
#include <cstdint>

// Host stand-in for the ESP-IDF header: one test buffer plays LP RAM.
alignas(16) inline uint8_t lpRam[8192];

inline bool esp_ptr_in_rtc_dram_fast(const void* pointer) {
  const auto address = reinterpret_cast<uintptr_t>(pointer), start = reinterpret_cast<uintptr_t>(lpRam);
  return address >= start && address < start + sizeof(lpRam);
}
