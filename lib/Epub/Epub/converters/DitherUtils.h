#pragma once

#include <stdint.h>

// 4x4 Bayer matrix for ordered dithering
inline const uint8_t bayer4x4[4][4] = {
    {0, 8, 2, 10},
    {12, 4, 14, 6},
    {3, 11, 1, 9},
    {15, 7, 13, 5},
};

// See RenderConfig::whitenPaper. 1088/1024 approximates 255/240 without a divide.
inline uint8_t whitenPaper(uint8_t gray) {
  if (gray >= 240) return 255;
  return static_cast<uint8_t>((gray * 1088) >> 10);
}

// Tone adjustments applied before the Bayer screen; see RenderConfig::lightenBy and
// RenderConfig::whitenPaper.
inline uint8_t toneGray(uint8_t gray, bool whiten, uint8_t lightenBy) {
  if (whiten) gray = whitenPaper(gray);
  if (lightenBy == 0) return gray;
  const int lifted = gray + lightenBy;
  return lifted > 255 ? 255 : static_cast<uint8_t>(lifted);
}

// Apply Bayer dithering and quantize to 4 levels (0-3)
// Stateless - works correctly with any pixel processing order
inline uint8_t applyBayerDither4Level(uint8_t gray, int x, int y) {
  int bayer = bayer4x4[y & 3][x & 3];
  int dither = (bayer - 8) * 5;  // Scale to +/-40 (half of quantization step 85)

  int adjusted = gray + dither;
  if (adjusted < 0) adjusted = 0;
  if (adjusted > 255) adjusted = 255;

  if (adjusted < 64) return 0;
  if (adjusted < 128) return 1;
  if (adjusted < 192) return 2;
  return 3;
}
