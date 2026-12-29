#pragma once
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>

namespace HalMemory {
struct Heap {
  size_t freeBytes = 200000, largestBlockBytes = 100000, totalBytes = 0;
};
inline Heap internalHeap;
inline Heap getInternalHeap() { return internalHeap; }
inline Heap psramHeap;
inline Heap getPsramHeap() { return psramHeap; }
struct Free {
  void operator()(uint8_t* p) const { std::free(p); }
};
using PsramBuffer = std::unique_ptr<uint8_t[], Free>;
inline PsramBuffer allocatePsram(size_t bytes) {
  if (bytes > psramHeap.freeBytes) return {};
  return PsramBuffer(static_cast<uint8_t*>(std::malloc(bytes)));
}

}  // namespace HalMemory
