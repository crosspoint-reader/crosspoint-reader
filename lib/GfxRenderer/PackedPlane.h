#pragma once

#include <cstdint>
#include <cstdlib>
#include <cstring>

// A black and white page kept in a few kilobytes: only the bytes that differ from the row above are
// stored. A page of text takes about a third of its 48 KB. Written from top to bottom, read back in full.
class PackedPlane {
 public:
  static constexpr size_t CHUNK = 2048, MAX_CHUNKS = 14;

  PackedPlane() = default;
  PackedPlane(const PackedPlane&) = delete;
  PackedPlane& operator=(const PackedPlane&) = delete;
  ~PackedPlane() { clear(); }

  void clear() {
    while (chunkCount_) free(chunks_[--chunkCount_]);
    length_ = 0;
  }
  // Bytes of the page added so far.
  size_t length() const { return length_; }
  size_t memory() const { return chunkCount_ * CHUNK; }

  // Adds whole rows, a multiple of GROUP bytes, and changes them. False when it takes too much memory; the plane is
  // then empty. mayGrow(CHUNK) is asked before each allocation.
  template <typename MayGrow>
  bool add(uint8_t* bytes, const size_t count, const size_t rowBytes, MayGrow&& mayGrow) {
    if (rowBytes > sizeof(above_) || rowBytes % 4 || count % rowBytes || count % GROUP) return false;
    if (!length_) memset(above_, 0xFF, sizeof(above_));
    uint8_t last[sizeof(above_)];
    memcpy(last, bytes + count - rowBytes, rowBytes);
    for (size_t i = count; i-- > rowBytes;) bytes[i] ^= bytes[i - rowBytes];
    for (size_t i = 0; i < rowBytes; ++i) bytes[i] ^= above_[i];
    memcpy(above_, last, rowBytes);
    for (size_t i = 0; i < count; i += GROUP) {
      if (!chunkCount_ || CHUNK - used_ < WORST) {
        if (chunkCount_ == MAX_CHUNKS || !mayGrow(CHUNK) ||
            !(chunks_[chunkCount_] = static_cast<uint8_t*>(malloc(CHUNK)))) {
          clear();
          return false;
        }
        ++chunkCount_;
        used_ = 0;
      }
      uint8_t* out = chunks_[chunkCount_ - 1] + used_;
      uint8_t* const cells = out++;
      *cells = 0;
      for (unsigned cell = 0; cell < 8; ++cell) {
        const uint8_t* in = bytes + i + 8 * cell;
        uint32_t words[2];
        memcpy(words, in, 8);
        if (!(words[0] | words[1])) continue;
        *cells |= 1u << cell;
        uint8_t* const mask = out++;
        *mask = 0;
        for (unsigned bit = 0; bit < 8; ++bit) {
          if (!in[bit]) continue;
          *mask |= 1u << bit;
          *out++ = in[bit];
        }
      }
      used_ = out - chunks_[chunkCount_ - 1];
    }
    length_ += count;
    return true;
  }

  // Writes all length() bytes. out is aligned to 4.
  void unpack(uint8_t* out, const size_t rowBytes) const {
    auto* const words = reinterpret_cast<uint32_t*>(out);
    memset(out, 0, length_);
    const uint8_t* const end = out + length_;
    for (size_t chunk = 0; chunk < chunkCount_ && out < end; ++chunk) {
      const uint8_t* in = chunks_[chunk];
      const uint8_t* const last = in + CHUNK - WORST;
      while (in <= last && out < end) {
        const unsigned cells = *in++;
        for (unsigned cell = 0; cells >> cell; ++cell) {
          if (!(cells >> cell & 1)) continue;
          uint8_t* at = out + 8 * cell;
          for (unsigned mask = *in++; mask; mask >>= 1, ++at) {
            if (mask & 1) *at = *in++;
          }
        }
        out += GROUP;
      }
    }
    const size_t row = rowBytes / 4;
    for (size_t i = 0; i < row; ++i) words[i] = ~words[i];
    for (size_t i = row; i < length_ / 4; ++i) words[i] ^= words[i - row];
  }

  static constexpr size_t GROUP = 64;

 private:
  static constexpr size_t WORST = 1 + 8 * 9;
  uint8_t* chunks_[MAX_CHUNKS] = {};
  uint8_t above_[132] = {};
  size_t chunkCount_ = 0, used_ = 0, length_ = 0;
};
