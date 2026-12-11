#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>

// Read-ahead window over a file's pixel rows: one file read serves many
// rows, so the per-row FS-call overhead stops dominating small-BMP draws.
// The reader callback copies into window memory:
//   int read(uint8_t* dst, size_t want)  ->  bytes produced, possibly short
// (0 at end of data). Rows served are the exact bytes an unbuffered read
// would return. The window follows the file position implicitly, so the
// owner must invalidate() after any seek or file change.
class RowWindow {
 public:
  RowWindow() = default;
  ~RowWindow() { delete[] buffer_; }
  RowWindow(const RowWindow&) = delete;
  RowWindow& operator=(const RowWindow&) = delete;

  // Grows the window to at least cap bytes, dropping buffered bytes; a window
  // already that large is kept. False leaves the window unchanged, too small
  // for cap, so the caller can fall back.
  bool allocate(const size_t cap) {
    if (cap <= cap_) return true;
    auto* const grown = new (std::nothrow) uint8_t[cap];
    if (!grown) return false;
    delete[] buffer_;
    buffer_ = grown;
    cap_ = cap;
    invalidate();
    return true;
  }
  size_t capacity() const { return cap_; }

  // The file moved (seek, reopen); the buffered bytes no longer match it.
  void invalidate() { len_ = pos_ = 0; }

  // Serves one row of rowBytes. False when fewer than rowBytes bytes
  // remain after a refill (end of data).
  template <typename Reader>
  bool serveRow(uint8_t* rowBuffer, const size_t rowBytes, Reader&& read) {
    if (pos_ + rowBytes > len_) {
      // Refill. Keep the fetched-but-unconsumed tail at the window head:
      // the file already moved past those bytes, so a plain read would
      // skip them and shift every later row whenever the cap is not a
      // whole number of rows.
      const size_t leftover = len_ - pos_;
      if (pos_ > 0 && leftover > 0) memmove(buffer_, buffer_ + pos_, leftover);
      pos_ = 0;
      len_ = leftover;
      const size_t want = cap_ - leftover;
      if (want > 0) {
        const int got = read(buffer_ + leftover, want);
        if (got > 0) len_ += static_cast<size_t>(got);
      }
      if (len_ < rowBytes) return false;
    }
    memcpy(rowBuffer, buffer_ + pos_, rowBytes);
    pos_ += rowBytes;
    return true;
  }

 private:
  uint8_t* buffer_ = nullptr;
  size_t cap_ = 0;
  size_t len_ = 0;
  size_t pos_ = 0;
};
