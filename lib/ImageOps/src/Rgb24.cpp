#include "ImageOpsConfig.h"

#if CROSSPOINT_ACCELERATED_IMAGES
#include <cstring>

#include "ImageOps.h"

#if IMAGE_OPS_USE_SIMD
#include "KernelAccess.h"

extern "C" void imageOpsRgb24GrayBlocks(const uint8_t* input, uint8_t* output, size_t blocks, const int16_t* weights);

namespace {
// Green's weight is 150 - 256: the signed kernel adds green itself afterwards. Its low byte
// is 150 again, so a kernel with unsigned bytes can use the same table.
alignas(16) constexpr int16_t RGB_WEIGHTS[] = {77,   77,   77,   77,   77,   77, 77, 77, -106, -106, -106,
                                               -106, -106, -106, -106, -106, 29, 29, 29, 29,   29,   29,
                                               29,   29,   1,    1,    1,    1,  1,  1,  1,    1};
alignas(16) constexpr int16_t BGR_WEIGHTS[] = {29,   29,   29,   29,   29,   29, 29, 29, -106, -106, -106,
                                               -106, -106, -106, -106, -106, 77, 77, 77, 77,   77,   77,
                                               77,   77,   1,    1,    1,    1,  1,  1,  1,    1};

// What the chip's kernel needs: buffer alignment in bytes and pixels per block.
#if CONFIG_IDF_TARGET_ESP32S3
constexpr size_t INPUT_ALIGNMENT = 4, OUTPUT_ALIGNMENT = 4, BLOCK_PIXELS = 8;
#elif CONFIG_IDF_TARGET_ESP32S31
constexpr size_t INPUT_ALIGNMENT = 16, OUTPUT_ALIGNMENT = 16, BLOCK_PIXELS = 16;
#endif

// count is a positive multiple of BLOCK_PIXELS. Copies only the side the kernels cannot use in place.
void convertBlocks(const uint8_t* input, uint8_t* output, size_t count, const int16_t* weights) {
  constexpr size_t CHUNK_PIXELS = 64;
  const bool inputReady = imageops::kernelCanAccess(input, INPUT_ALIGNMENT);
  const bool outputReady = imageops::kernelCanAccess(output, OUTPUT_ALIGNMENT);
  if (inputReady && outputReady) {
    imageOpsRgb24GrayBlocks(input, output, count / BLOCK_PIXELS, weights);
    return;
  }
  alignas(16) uint8_t packed[CHUNK_PIXELS * 3];
  alignas(16) uint8_t gray[CHUNK_PIXELS];
  for (size_t x = 0; x < count;) {
    const size_t pixels = count - x < CHUNK_PIXELS ? count - x : CHUNK_PIXELS;
    const uint8_t* source = input + x * 3;
    if (!inputReady) source = static_cast<const uint8_t*>(memcpy(packed, source, pixels * 3));
    uint8_t* target = outputReady ? output + x : gray;
    imageOpsRgb24GrayBlocks(source, target, pixels / BLOCK_PIXELS, weights);
    if (!outputReady) memcpy(output + x, gray, pixels);
    x += pixels;
  }
}
}  // namespace
#endif

namespace imageops {

void rgb24ToGraySpan(const uint8_t* input, uint8_t* output, size_t count) {
  if (count == 0) return;
#if IMAGE_OPS_USE_SIMD
  assertVectorCore();
  const size_t vectorCount = count & ~(BLOCK_PIXELS - 1);
  if (vectorCount) convertBlocks(input, output, vectorCount, RGB_WEIGHTS);
  input += vectorCount * 3;
  output += vectorCount;
  count -= vectorCount;
#endif
  for (size_t x = 0; x < count; ++x) {
    output[x] = static_cast<uint8_t>((77u * input[x * 3] + 150u * input[x * 3 + 1] + 29u * input[x * 3 + 2]) >> 8);
  }
}

void bgr24ToGraySpan(const uint8_t* input, uint8_t* output, size_t count) {
  if (count == 0) return;
#if IMAGE_OPS_USE_SIMD
  assertVectorCore();
  const size_t vectorCount = count & ~(BLOCK_PIXELS - 1);
  if (vectorCount) convertBlocks(input, output, vectorCount, BGR_WEIGHTS);
  input += vectorCount * 3;
  output += vectorCount;
  count -= vectorCount;
#endif
  for (size_t x = 0; x < count; ++x) {
    output[x] = static_cast<uint8_t>((29u * input[x * 3] + 150u * input[x * 3 + 1] + 77u * input[x * 3 + 2]) >> 8);
  }
}

}  // namespace imageops
#endif
