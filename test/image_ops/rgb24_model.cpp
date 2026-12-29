#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "vector_memory.h"

namespace Rgb24Model {
size_t pixels = 0;
size_t bgrPixels = 0;
extern const size_t BLOCK_PIXELS;
}  // namespace Rgb24Model

#if CONFIG_IDF_TARGET_ESP32S3
constexpr size_t INPUT_ALIGNMENT = 4, OUTPUT_ALIGNMENT = 4;
const size_t Rgb24Model::BLOCK_PIXELS = 8;
#elif CONFIG_IDF_TARGET_ESP32S31
constexpr size_t INPUT_ALIGNMENT = 16, OUTPUT_ALIGNMENT = 16;
const size_t Rgb24Model::BLOCK_PIXELS = 16;
#endif

// Model the packed word loads/register gather and signed weighted correction.
extern "C" void imageOpsRgb24GrayBlocks(const uint8_t* input, uint8_t* output, size_t blocks, const int16_t* weights) {
  assert(blocks > 0);
  assertVectorMemory(input);
  assertVectorMemory(output);
  assert(reinterpret_cast<uintptr_t>(input) % INPUT_ALIGNMENT == 0);
  assert(reinterpret_cast<uintptr_t>(output) % OUTPUT_ALIGNMENT == 0);
  assert(reinterpret_cast<uintptr_t>(weights) % 16 == 0);
  const size_t pixels = blocks * Rgb24Model::BLOCK_PIXELS;
  const bool bgr = weights[0] == 29;
  if (bgr)
    Rgb24Model::bgrPixels += pixels;
  else
    Rgb24Model::pixels += pixels;
  for (int lane = 0; lane < 8; ++lane) {
    assert(weights[lane] == (bgr ? 29 : 77) && weights[8 + lane] == -106 && weights[16 + lane] == (bgr ? 77 : 29) &&
           weights[24 + lane] == 1);
  }
  for (size_t group = 0; group < pixels / 4; ++group) {
    uint32_t words[3];
    memcpy(words, input + group * 12, sizeof(words));
    const uint32_t lanes[] = {words[0], (words[0] >> 24) | (words[1] << 8), (words[1] >> 16) | (words[2] << 16),
                              words[2] >> 8};
    for (int i = 0; i < 4; ++i) {
      const int first = lanes[i] & 255, g = (lanes[i] >> 8) & 255, last = (lanes[i] >> 16) & 255;
      const int correction = weights[0] * first + weights[8] * g + weights[16] * last;
      const int shifted = correction < 0 ? -((-correction + 255) / 256) : correction / 256;
      output[group * 4 + i] = static_cast<uint8_t>(g + shifted);
    }
  }
}
