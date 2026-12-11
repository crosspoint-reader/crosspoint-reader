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

extern "C" void imageOpsOrderedSpanS3Blocks(const uint8_t* input, uint8_t* output, size_t blocks, const void* phaseData,
                                            const uint8_t* constants, int calibratedPhaseX);
#endif

namespace imageops {
namespace {

void scalarSpan(const uint8_t* input, uint8_t* output, size_t count, int x, int y, const OrderedGrayMap* grayMap) {
  const auto& row = BLUE_NOISE_OFFSETS[static_cast<unsigned>(y) & 7];
  const unsigned phase = static_cast<unsigned>(x) & 7;
  for (size_t i = 0; i < count; ++i) {
    const uint8_t gray = grayMap ? grayMap->values[input[i]] : input[i];
    output[i] = quantizeDitheredGray(gray + row[(phase + i) & 7]);
  }
}

}  // namespace

void ditherOrdered4LevelSpan(const uint8_t* input, uint8_t* output, size_t count, int x, int y,
                             const OrderedGrayMap* grayMap) {
  if (count == 0) return;
#if USE_SIMD_S3_PIE
  const size_t vectorCount = count & ~size_t{15};
  if (vectorCount == 0) {
    scalarSpan(input, output, count, x, y, grayMap);
    return;
  }
  const unsigned phaseX = static_cast<unsigned>(x) & 7;
  const unsigned phaseY = static_cast<unsigned>(y) & 7;
#if USE_FLASH_PHASE_TABLE
  const void* phaseData = PHASE_VECTORS[phaseY][phaseX].offsets;
#else
  alignas(16) int8_t offsets[16];
  if (!grayMap) {
    const auto& row = BLUE_NOISE_OFFSETS[phaseY];
    for (unsigned i = 0; i < 8; ++i) offsets[i + 8] = offsets[i] = row[(phaseX + i) & 7];
  }
  const void* phaseData = offsets;
#endif
  if (grayMap) phaseData = grayMap->thresholds[phaseY].data();
  const int calibratedPhaseX = grayMap ? static_cast<int>(phaseX) : -1;
  if (((reinterpret_cast<uintptr_t>(input) | reinterpret_cast<uintptr_t>(output)) & 15) == 0) {
    imageOpsOrderedSpanS3Blocks(input, output, vectorCount / 16, phaseData, CONSTANTS, calibratedPhaseX);
  } else {
    // PIE vector addresses round down; stage only bytes within the valid span.
    alignas(16) uint8_t inputBlock[64];
    alignas(16) uint8_t outputBlock[64];
    for (size_t i = 0; i < vectorCount;) {
      const size_t bytes = vectorCount - i < sizeof(inputBlock) ? vectorCount - i : sizeof(inputBlock);
      memcpy(inputBlock, input + i, bytes);
      imageOpsOrderedSpanS3Blocks(inputBlock, outputBlock, bytes / 16, phaseData, CONSTANTS, calibratedPhaseX);
      memcpy(output + i, outputBlock, bytes);
      i += bytes;
    }
  }
  // The vector prefix is a multiple of the eight-pixel period.
  scalarSpan(input + vectorCount, output + vectorCount, count - vectorCount, x, y, grayMap);
#else
  scalarSpan(input, output, count, x, y, grayMap);
#endif
}

}  // namespace imageops
#endif
