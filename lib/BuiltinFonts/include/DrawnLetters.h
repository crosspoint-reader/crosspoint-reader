#pragma once

#include <HalMemory.h>

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <utility>

// Drawn letters of all outline fonts. At reading sizes they are smaller than their outlines, and a
// page draws each of them several times.
class DrawnLetters {
 public:
  ~DrawnLetters() { clear(); }

  void clear() {
    entries_.reset();
    capacity_ = count_ = used_ = 0;
    while (chunkCount_) free(chunks_[--chunkCount_]);
  }

  const uint8_t* find(const uint32_t key) const {
    if (!count_) return nullptr;
    const auto& e = entries_[place(entries_.get(), capacity_, key)];
    return e.key ? chunks_[e.at / UNITS] + e.at % UNITS * UNIT : nullptr;
  }

  // Reserve one letter. Card fonts put the measured bounds before their pixels.
  uint8_t* reserve(const uint32_t key, const unsigned bytes) {
    if (!bytes || bytes > CHUNK || (count_ >= capacity_ / 4 * 3 && !grow())) return nullptr;
    if (!chunkCount_ || CHUNK - used_ < bytes) {
      if (chunkCount_ == CHUNKS || !(chunks_[chunkCount_] = static_cast<uint8_t*>(allocate(CHUNK)))) return nullptr;
      ++chunkCount_;
      used_ = 0;
    }
    entries_[place(entries_.get(), capacity_, key)] = {key,
                                                       static_cast<uint16_t>((chunkCount_ - 1) * UNITS + used_ / UNIT)};
    ++count_;
    auto* dest = chunks_[chunkCount_ - 1] + used_;
    used_ += (bytes + UNIT - 1) / UNIT * UNIT;
    return dest;
  }
  bool add(const uint32_t key, const uint8_t* pixels, const unsigned bytes) {
    auto* dest = reserve(key, bytes);
    if (!dest) return false;
    memcpy(dest, pixels, bytes);
    return true;
  }

  // Whether this much more fits without taking memory that the page needs for other things.
  bool hasRoom(const unsigned bytes) const {
    return large() ? chunkCount_ * CHUNK + bytes < CHUNKS * CHUNK
                   : chunkCount_ * CHUNK + bytes < COMFORTABLE && memoryLeft(bytes + CHUNK);
  }

  // A new page may replace the letters of earlier ones if there is no room for both.
  void nextPage() {
    if (!++now_) now_ = 1;
  }
  bool addedOnThisPage() const { return page_ == now_; }
  void addingNow() { page_ = now_; }
  void forgetPage() { page_ = 0; }
  static inline size_t borrowed = 0;  // Temporary raster released before the display pass

 private:
  struct Entry {
    uint32_t key;
    uint16_t at;  // Chunk, then the offset in UNITs
  };
  static constexpr unsigned CHUNK = 4096, UNIT = 4, UNITS = CHUNK / UNIT, CHUNKS = 32;
  static constexpr unsigned COMFORTABLE = 28 * 1024;  // Enough for most pages of Han
  // For the gray planes and whatever else runs.
  static constexpr size_t RESERVE = 40 * 1024;
  struct Free {
    void operator()(void* p) const { free(p); }
  };

  static bool large() { return HalMemory::getPsramHeap().totalBytes > 0; }
  static bool memoryLeft(const size_t bytes) {
    const auto heap = HalMemory::getInternalHeap();
    return heap.freeBytes + borrowed >= bytes + RESERVE && heap.largestBlockBytes >= CHUNK + 16 * 1024;
  }
  static void* allocate(const size_t bytes) {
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
  uint8_t now_ = 1, page_ = 0;  // Page number, and that of the last page that added letters
  unsigned capacity_ = 0, chunkCount_ = 0, used_ = 0, count_ = 0;
};

extern DrawnLetters drawnLetters;
