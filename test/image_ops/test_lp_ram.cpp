#include <esp_memory_utils.h>
#include <freertos/task.h>

#include <cassert>
#include <cstdio>
#include <cstring>
#include <initializer_list>

#include "ImageOps.h"

namespace {

constexpr size_t PIXELS = 200, INPUT_BYTES = PIXELS * 3, OUTPUT_BYTES = 256;
alignas(16) uint8_t source[INPUT_BYTES];

// Converts between normal buffers, then with the input, the output or both in LP RAM.
// The kernel models assert that they never get an LP RAM address. Also checks that the operation
// tests its task's core.
template <typename Convert>
void check(Convert convert) {
  alignas(16) uint8_t expected[OUTPUT_BYTES] = {};
  const size_t checksBefore = coreChecks;
  convert(source, expected);
  assert(coreChecks > checksBefore);
  for (const bool inputInLpRam : {false, true}) {
    for (const bool outputInLpRam : {false, true}) {
      alignas(16) uint8_t normal[OUTPUT_BYTES] = {};
      memcpy(lpRam, source, INPUT_BYTES);
      memset(lpRam + 4096, 0, OUTPUT_BYTES);
      uint8_t* output = outputInLpRam ? lpRam + 4096 : normal;
      convert(inputInLpRam ? lpRam : source, output);
      assert(memcmp(output, expected, OUTPUT_BYTES) == 0);
    }
  }
}

}  // namespace

void testLpRam() {
  for (size_t i = 0; i < INPUT_BYTES; ++i) source[i] = static_cast<uint8_t>(i * 73 + i / 7);
  check([](const uint8_t* in, uint8_t* out) { imageops::rgb24ToGraySpan(in, out, PIXELS); });
  check([](const uint8_t* in, uint8_t* out) { imageops::bgr24ToGraySpan(in, out, PIXELS); });
  check([](const uint8_t* in, uint8_t* out) { imageops::ditherBayer4LevelSpan(in, out, PIXELS, 0, 0); });
  for (const auto depth : {imageops::IndexDepth::Bits1, imageops::IndexDepth::Bits2, imageops::IndexDepth::Bits4}) {
    check([depth](const uint8_t* in, uint8_t* out) { imageops::unpackIndexSpan(in, out, PIXELS, depth, 0); });
  }
  check([](const uint8_t* in, uint8_t* out) {
    const uint8_t* rows[8];
    for (size_t row = 0; row < 8; ++row) rows[row] = in + row * 2;
    imageops::packed2BitTile8x8ToPlanes(rows, out);
  });
  for (size_t i = 0; i < INPUT_BYTES; ++i) source[i] &= 3;
  check([](const uint8_t* in, uint8_t* out) { imageops::levelTile8x8ToPlanes(in, out); });
  puts("PASS: ImageOps buffers in LP RAM");
}
