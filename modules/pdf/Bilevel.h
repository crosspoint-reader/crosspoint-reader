#pragma once

#include "Stream.h"

namespace pdf {

// One bit a pixel, 1 is black, rows padded to bytes.
struct Bitmap {
  int width = 0;
  int height = 0;
  int stride = 0;
  uint8_t* data = nullptr;

  const uint8_t* row(int y) const { return data + static_cast<size_t>(y) * stride; }
  uint8_t* row(int y) { return data + static_cast<size_t>(y) * stride; }
  int pixel(int x, int y) const {
    return x < 0 || y < 0 || x >= width || y >= height ? 0 : row(y)[x >> 3] >> (7 - (x & 7)) & 1;
  }
};

// Fails the call when the size is not plausible for the device.
Bitmap createBitmap(int width, int height);
void releaseBitmap(Bitmap& bitmap);

// Both fill a bitmap from createBitmap(); damaged data leaves the rest white.
void decodeFax(Stream* data, const FaxOptions& options, Bitmap& out);
// Returns false for a feature that is not supported.
bool decodeJbig2(const uint8_t* globals, size_t globalBytes, const uint8_t* data, size_t bytes, Bitmap& out);

}  // namespace pdf
