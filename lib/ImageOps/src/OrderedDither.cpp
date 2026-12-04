#include "ImageOpsConfig.h"

#if CROSSPOINT_ACCELERATED_IMAGES
#include <array>
#include <cstring>

#include "ImageOps.h"
#include "OrderedDither.h"

#if USE_SIMD_S3_PIE
#ifndef USE_FLASH_PHASE_TABLE
// Spend 1024 bytes of flash to avoid building an offset vector per SIMD span.
#define USE_FLASH_PHASE_TABLE 1
#endif

namespace {

#if USE_FLASH_PHASE_TABLE
struct alignas(16) PhaseVector {
  int8_t offsets[16];
};

constexpr auto PHASE_VECTORS = [] {
  std::array<std::array<PhaseVector, 8>, 8> vectors{};
  for (unsigned y = 0; y < 8; ++y) {
    for (unsigned x = 0; x < 8; ++x) {
      for (unsigned lane = 0; lane < 16; ++lane) {
        vectors[y][x].offsets[lane] = imageops::BLUE_NOISE_OFFSETS[y][(x + lane) & 7];
      }
    }
  }
  return vectors;
}();
#endif

alignas(16) constexpr uint8_t CONSTANTS[32] = {128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128,
                                               128, 128, 128, 128, 128, 3,   3,   3,   3,   3,   3,
                                               3,   3,   3,   3,   3,   3,   3,   3,   3,   3};

}  // namespace

extern "C" void imageOpsOrderedSpanS3Blocks(const uint8_t* input, uint8_t* output, size_t blocks, const int8_t* offsets,
                                            const uint8_t* constants);
#endif

namespace imageops {
namespace {

void scalarSpan(const uint8_t* input, uint8_t* output, size_t count, int x, int y) {
  const auto& row = BLUE_NOISE_OFFSETS[static_cast<unsigned>(y) & 7];
  const unsigned phase = static_cast<unsigned>(x) & 7;
  for (size_t i = 0; i < count; ++i) {
    output[i] = quantizeDitheredGray(input[i] + row[(phase + i) & 7]);
  }
}

}  // namespace

void ditherOrdered4LevelSpan(const uint8_t* input, uint8_t* output, size_t count, int x, int y) {
  if (count == 0) return;
#if USE_SIMD_S3_PIE
  const size_t vectorCount = count & ~size_t{15};
  if (vectorCount == 0) {
    scalarSpan(input, output, count, x, y);
    return;
  }
  const unsigned phaseX = static_cast<unsigned>(x) & 7;
  const unsigned phaseY = static_cast<unsigned>(y) & 7;
#if USE_FLASH_PHASE_TABLE
  const auto* offsets = PHASE_VECTORS[phaseY][phaseX].offsets;
#else
  const auto& row = BLUE_NOISE_OFFSETS[phaseY];
  alignas(16) int8_t offsets[16];
  for (unsigned i = 0; i < 8; ++i) offsets[i + 8] = offsets[i] = row[(phaseX + i) & 7];
#endif
  if (((reinterpret_cast<uintptr_t>(input) | reinterpret_cast<uintptr_t>(output)) & 15) == 0) {
    imageOpsOrderedSpanS3Blocks(input, output, vectorCount / 16, offsets, CONSTANTS);
  } else {
    // PIE vector addresses round down; stage only bytes within the valid span.
    alignas(16) uint8_t inputBlock[64];
    alignas(16) uint8_t outputBlock[64];
    for (size_t i = 0; i < vectorCount;) {
      const size_t bytes = vectorCount - i < sizeof(inputBlock) ? vectorCount - i : sizeof(inputBlock);
      memcpy(inputBlock, input + i, bytes);
      imageOpsOrderedSpanS3Blocks(inputBlock, outputBlock, bytes / 16, offsets, CONSTANTS);
      memcpy(output + i, outputBlock, bytes);
      i += bytes;
    }
  }
  // The vector prefix is a multiple of the eight-pixel period.
  scalarSpan(input + vectorCount, output + vectorCount, count - vectorCount, x, y);
#else
  scalarSpan(input, output, count, x, y);
#endif
}

}  // namespace imageops
#endif
