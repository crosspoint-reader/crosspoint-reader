#pragma once

#include <cstddef>
#include <cstdint>

constexpr uint32_t MALLOC_CAP_SPIRAM = 2;
constexpr uint32_t MALLOC_CAP_INTERNAL = 4;
constexpr uint32_t MALLOC_CAP_8BIT = 8;
inline size_t heapChecks = 0;
inline size_t heap_caps_get_free_size(uint32_t) { return 1024 * 1024; }
inline size_t heap_caps_get_largest_free_block(uint32_t) {
  ++heapChecks;
  return 1024 * 1024;
}
