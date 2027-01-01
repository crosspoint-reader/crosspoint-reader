#pragma once

#include <cstddef>

struct HalMemory {
  struct Heap {
    size_t freeBytes;
    size_t largestBlockBytes;
  };
  static inline Heap available{200 * 1024, 200 * 1024};
  static Heap getDefaultHeap() { return available; }
};
