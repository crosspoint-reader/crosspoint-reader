#pragma once

#include <BuiltinFonts.h>
#include <HalMemory.h>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <utility>

// Page masks for both installed and resident families. The caller owns the
// record format. Memory grows a chunk at a time and failure only loses a hit.
class DrawnLetters {
 public:
  ~DrawnLetters() { clear(); }

  void clear() {
    entries_.reset();
    capacity_ = count_ = used_ = 0;
    nextPage();
    while (chunkCount_) free(chunks_[--chunkCount_]);
  }

  const uint8_t* find(const uint32_t key) const {
    const auto* entry = lookup(key);
    return entry ? chunks_[entry->at / UNITS] + entry->at % UNITS * UNIT : nullptr;
  }

  uint8_t* reserve(const uint32_t key, const unsigned bytes) {
    if (!key || !bytes || bytes > CHUNK) return nullptr;
    const bool needChunk = !chunkCount_ || CHUNK - used_ < bytes;
    if (needChunk && chunkCount_ >= chunkLimit()) return nullptr;
    if (count_ >= capacity_ / 4 * 3 && !grow()) return nullptr;
    if (needChunk) {
      if (!(chunks_[chunkCount_] = static_cast<uint8_t*>(allocate(CHUNK)))) return nullptr;
      ++chunkCount_;
      used_ = 0;
    }
    auto& entry = entries_[place(entries_.get(), capacity_, key)];
    entry.key = key;
    entry.at = (chunkCount_ - 1) * UNITS + used_ / UNIT;
    ++count_;
    warm_ = true;
    auto* dest = chunks_[chunkCount_ - 1] + used_;
    used_ += (bytes + UNIT - 1) / UNIT * UNIT;
    return dest;
  }

  // Whether this much more fits without taking memory that the page needs for other things.
  bool hasRoom(const unsigned bytes) const {
    const unsigned tail = chunkCount_ ? CHUNK - used_ : 0;
    const unsigned extra = bytes > tail ? bytes - tail : 0;
    if (extra > (chunkLimit() - chunkCount_) * CHUNK) return false;
    return large() || memoryLeft((extra + CHUNK - 1) / CHUNK * CHUNK);
  }

  void nextPage() { warm_ = false; }
  void hit() { warm_ = true; }
  bool warmed() const { return warm_ && hasRoom(0); }

  // Decide once, before storing any style. Keep a mostly cached page
  // even if its remaining letters will have to be drawn on demand.
  void prepare(unsigned hits, unsigned misses, unsigned bytes) {
    if (misses > hits && !hasRoom(bytes)) clear();
  }

 private:
  struct Entry {
    uint32_t key;
    uint16_t at;
  };

  const Entry* lookup(const uint32_t key) const {
    if (!count_) return nullptr;
    const auto& e = entries_[place(entries_.get(), capacity_, key)];
    return e.key ? &e : nullptr;
  }

  static constexpr unsigned CHUNK = 4096, UNIT = 4, UNITS = CHUNK / UNIT, CHUNKS = 32;
  static_assert(CHUNKS * UNITS <= (1u << 15));
  static constexpr unsigned COMFORTABLE = 28 * 1024;  // Enough for most pages of Han
  struct Free {
    void operator()(void* p) const { free(p); }
  };

  static unsigned chunkLimit() { return large() ? CHUNKS : COMFORTABLE / CHUNK; }
  static bool large() { return HalMemory::getPsramHeap().totalBytes > 0; }
  bool memoryLeft(const size_t bytes) const {
    const auto heap = HalMemory::getInternalHeap();
    return heap.freeBytes >= bytes + builtinFonts::PAGE_CACHE_RESERVE &&
           heap.largestBlockBytes >= std::max<size_t>(CHUNK, bytes) + 16 * 1024;
  }
  void* allocate(const size_t bytes) const {
    if (large()) return HalMemory::allocatePsram(bytes).release();
    return memoryLeft(bytes) ? malloc(bytes) : nullptr;
  }
  static unsigned place(const Entry* entries, const unsigned capacity, const uint32_t key) {
    unsigned i = (key * 2654435761u >> 16) & (capacity - 1);
    while (entries[i].key && entries[i].key != key) i = (i + 1) & (capacity - 1);
    return i;
  }
  bool grow() {
    const unsigned capacity = capacity_ ? capacity_ * 2 : 128;
    std::unique_ptr<Entry[], Free> entries(static_cast<Entry*>(allocate(capacity * sizeof(Entry))));
    if (!entries) return false;
    memset(entries.get(), 0, capacity * sizeof(Entry));
    for (unsigned i = 0; i < capacity_; ++i) {
      if (const auto& e = entries_[i]; e.key) entries[place(entries.get(), capacity, e.key)] = e;
    }
    entries_ = std::move(entries);
    capacity_ = capacity;
    return true;
  }

  std::unique_ptr<Entry[], Free> entries_;
  uint8_t* chunks_[CHUNKS];
  bool warm_ = false;
  unsigned capacity_ = 0, chunkCount_ = 0, used_ = 0, count_ = 0;
};
