#pragma once

#include <FreeInkType.h>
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
  struct Entry {
    uint32_t key;
    uint8_t width, height;
    int16_t left, top;
    uint16_t at;  // PACKED, chunk, then the offset in UNITs
  };
  static constexpr unsigned PACKED = 0x8000;

  ~DrawnLetters() { clear(); }

  void clear() {
    entries_.reset();
    capacity_ = count_ = used_ = 0;
    while (chunkCount_) free(chunks_[--chunkCount_]);
  }

  const Entry* find(const uint32_t key) const {
    if (!count_) return nullptr;
    const auto& e = entries_[place(entries_.get(), capacity_, key)];
    return e.key ? &e : nullptr;
  }
  // The letter as it was drawn. `canvas` holds it when it was packed.
  const uint8_t* pixels(const Entry& e, uint8_t* canvas) const {
    const unsigned at = e.at & ~PACKED;
    const uint8_t* in = chunks_[at / UNITS] + at % UNITS * UNIT;
    if (!(e.at & PACKED)) return in;
    const unsigned size = (e.width * e.height + 3) / 4;
    for (unsigned i = 0; i < size; i += 8) {
      const unsigned mask = *in++;
      for (unsigned bit = 0; bit < 8 && i + bit < size; ++bit) canvas[i + bit] = mask >> bit & 1 ? *in++ : 0;
    }
    return canvas;
  }
  // Leaves out blank bytes. Returns the new size, or 0 if that saves little.
  static unsigned pack(const uint8_t* in, const unsigned size, uint8_t* out) {
    const unsigned limit = size - size / 8;
    unsigned used = 0;
    for (unsigned i = 0; i < size; i += 8) {
      if (used + 9 > limit) return 0;
      unsigned mask = 0;
      const unsigned at = used++;
      for (unsigned bit = 0; bit < 8 && i + bit < size; ++bit) {
        if (!in[i + bit]) continue;
        mask |= 1u << bit;
        out[used++] = in[i + bit];
      }
      out[at] = static_cast<uint8_t>(mask);
    }
    return used;
  }

  // Keeps one more letter. False when enough memory is in use already.
  bool add(const uint32_t key, const freeink::inktype::Metrics& box, const uint8_t* pixels, const unsigned bytes,
           const bool packed) {
    if (bytes > CHUNK || (count_ >= capacity_ / 4 * 3 && !grow())) return false;
    if (!chunkCount_ || CHUNK - used_ < bytes) {
      if (chunkCount_ == CHUNKS || !(chunks_[chunkCount_] = static_cast<uint8_t*>(allocate(CHUNK)))) return false;
      ++chunkCount_;
      used_ = 0;
    }
    entries_[place(entries_.get(), capacity_, key)] = {
        key,
        static_cast<uint8_t>(box.width),
        static_cast<uint8_t>(box.height),
        static_cast<int16_t>(box.left),
        static_cast<int16_t>(box.top),
        static_cast<uint16_t>((packed ? PACKED : 0) | ((chunkCount_ - 1) * UNITS + used_ / UNIT))};
    ++count_;
    memcpy(chunks_[chunkCount_ - 1] + used_, pixels, bytes);
    used_ += (bytes + UNIT - 1) / UNIT * UNIT;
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
  static inline size_t borrowed = 0;  // Memory in use that is freed when the letters are drawn

 private:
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
