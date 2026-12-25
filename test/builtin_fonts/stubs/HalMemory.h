#pragma once
#include <cstddef>

namespace HalMemory {
struct Heap {
  size_t freeBytes = 200000, largestBlockBytes = 100000;
};
inline Heap internalHeap;
inline Heap getInternalHeap() { return internalHeap; }
}  // namespace HalMemory
