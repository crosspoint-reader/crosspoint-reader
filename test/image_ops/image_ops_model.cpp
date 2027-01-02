#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>

// Model both S3 loops; this does not execute S3 instructions.
extern "C" void imageOpsOrderedSpanS3Blocks(const uint8_t* input, uint8_t* output, size_t blocks, const void* phaseData,
                                            const uint8_t* constants, int calibratedPhaseX) {
  assert(blocks != 0);
  assert(((reinterpret_cast<uintptr_t>(input) | reinterpret_cast<uintptr_t>(output) |
           reinterpret_cast<uintptr_t>(constants)) &
          15) == 0);
  if (calibratedPhaseX >= 0) {
    assert(calibratedPhaseX < 8);
    assert((reinterpret_cast<uintptr_t>(phaseData) & 7) == 0);
    const auto* thresholds = static_cast<const std::array<int8_t, 8>*>(phaseData);
    for (size_t i = 0; i < blocks * 16; ++i) {
      const auto phase = (calibratedPhaseX + i) & 7;
      const int gray = static_cast<int>(input[i]) - 128;
      output[i] = 3 - (gray < thresholds[0][phase]) - (gray < thresholds[1][phase]) - (gray < thresholds[2][phase]);
    }
    return;
  }
  assert((reinterpret_cast<uintptr_t>(phaseData) & 15) == 0);
  const auto* offsets = static_cast<const int8_t*>(phaseData);
  for (size_t block = 0; block < blocks; ++block) {
    for (size_t wordIndex = 0; wordIndex < 4; ++wordIndex) {
      uint32_t word = 0;
      for (size_t lane = 0; lane < 4; ++lane) {
        const size_t i = wordIndex * 4 + lane;
        int value = static_cast<int>(input[i]) - constants[i] + offsets[i];
        if (value < -128) value = -128;
        if (value > 127) value = 127;
        word |= static_cast<uint32_t>(value + 128) << (lane * 8);
      }
      word >>= 6;
      for (size_t lane = 0; lane < 4; ++lane) {
        output[wordIndex * 4 + lane] = (word >> (lane * 8)) & constants[16 + lane];
      }
    }
    input += 16;
    output += 16;
  }
}
