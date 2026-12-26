#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

// A small stand-in for ESP-IDF's multi_heap: first fit over a block table kept
// outside the pool, so the tests can see what is in the arena. It allocates
// nothing itself, as it runs inside operator new.
struct TestMultiHeap {
  static constexpr int MAX_BLOCKS = 64;
  struct Block {
    size_t offset;
    size_t size;
    bool used;
  };
  uint8_t* start = nullptr;
  size_t size = 0;
  Block blocks[MAX_BLOCKS] = {};
  int count = 0;
  size_t minimumFree = 0;

  size_t used() const {
    size_t n = 0;
    for (int i = 0; i < count; i++)
      if (blocks[i].used) n += blocks[i].size;
    return n;
  }
  int find(const void* p) const {
    for (int i = 0; i < count; i++)
      if (blocks[i].used && start + blocks[i].offset == p) return i;
    return -1;
  }
};
using multi_heap_handle_t = TestMultiHeap*;

struct multi_heap_info_t {
  size_t total_free_bytes;
  size_t minimum_free_bytes;
  size_t allocated_blocks;
};

// The registered pool, for the tests.
inline TestMultiHeap testHeap;
inline uintptr_t testRegisteredAddress = 0;
inline size_t testRegisteredSize = 0;

inline multi_heap_handle_t multi_heap_register(void* start, const size_t size) {
  testRegisteredAddress = reinterpret_cast<uintptr_t>(start);
  testRegisteredSize = size;
  testHeap = TestMultiHeap{};
  testHeap.start = static_cast<uint8_t*>(start);
  testHeap.size = size;
  testHeap.minimumFree = size;
  return &testHeap;
}

inline void* multi_heap_malloc(const multi_heap_handle_t heap, const size_t want) {
  const size_t bytes = (want + 3) & ~size_t{3};
  size_t end = 0;
  for (int i = 0; i < heap->count; i++) {
    TestMultiHeap::Block& b = heap->blocks[i];
    if (!b.used && b.size >= bytes) {
      b.used = true;
      b.size = bytes;
      if (heap->size - heap->used() < heap->minimumFree) heap->minimumFree = heap->size - heap->used();
      return heap->start + b.offset;
    }
    if (b.offset + b.size > end) end = b.offset + b.size;
  }
  if (heap->count == TestMultiHeap::MAX_BLOCKS || end + bytes > heap->size) return nullptr;
  heap->blocks[heap->count++] = {end, bytes, true};
  if (heap->size - heap->used() < heap->minimumFree) heap->minimumFree = heap->size - heap->used();
  return heap->start + end;
}

inline void multi_heap_free(const multi_heap_handle_t heap, void* p) {
  const int i = heap->find(p);
  if (i >= 0) heap->blocks[i].used = false;
}

inline size_t multi_heap_get_allocated_size(const multi_heap_handle_t heap, void* p) {
  const int i = heap->find(p);
  return i >= 0 ? heap->blocks[i].size : 0;
}

inline void* multi_heap_realloc(const multi_heap_handle_t heap, void* p, const size_t size) {
  if (size == 0) {
    multi_heap_free(heap, p);
    return nullptr;
  }
  const size_t old = multi_heap_get_allocated_size(heap, p);
  if (size <= old) return p;
  void* grown = multi_heap_malloc(heap, size);
  if (!grown) return nullptr;  // p is left as it was
  memcpy(grown, p, old);
  multi_heap_free(heap, p);
  return grown;
}

inline void multi_heap_get_info(const multi_heap_handle_t heap, multi_heap_info_t* info) {
  size_t blocks = 0;
  for (int i = 0; i < heap->count; i++)
    if (heap->blocks[i].used) ++blocks;
  info->total_free_bytes = heap->size - heap->used();
  info->minimum_free_bytes = heap->minimumFree;
  info->allocated_blocks = blocks;
}
