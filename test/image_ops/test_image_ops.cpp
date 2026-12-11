#include <cassert>
#include <climits>
#include <cstdio>
#include <cstring>
#include <memory>

#include "BlueNoiseReference.h"
#include "ImageOps.h"
#include "OrderedDither.h"

namespace {

constexpr size_t CAPACITY = 864;
alignas(16) uint8_t input[CAPACITY];
alignas(16) uint8_t original[CAPACITY];
alignas(16) uint8_t output[CAPACITY];
alignas(16) uint8_t expected[CAPACITY];
alignas(16) uint8_t inPlace[CAPACITY];

uint8_t reference(uint8_t gray, unsigned x, int y, const imageops::OrderedGrayMap* map) {
  return blueNoiseReference(map ? map->values[gray] : gray, x, y);
}

void check(size_t count, size_t inputOffset, size_t outputOffset, int x, int y,
           const imageops::OrderedGrayMap* map = nullptr) {
  assert(count + inputOffset <= CAPACITY && count + outputOffset <= CAPACITY);
  memcpy(original, input, CAPACITY);
  memset(output, 0xa5, CAPACITY);
  memset(expected, 0xa5, CAPACITY);
  for (size_t i = 0; i < count; ++i) {
    expected[outputOffset + i] = reference(input[inputOffset + i], static_cast<unsigned>(x) + i, y, map);
  }
  imageops::ditherOrdered4LevelSpan(input + inputOffset, output + outputOffset, count, x, y, map);
  assert(memcmp(output, expected, CAPACITY) == 0);
  assert(memcmp(input, original, CAPACITY) == 0);

  memcpy(inPlace, input, CAPACITY);
  imageops::ditherOrdered4LevelSpan(inPlace + inputOffset, inPlace + inputOffset, count, x, y, map);
  for (size_t i = 0; i < CAPACITY; ++i) {
    const uint8_t wanted = i >= inputOffset && i - inputOffset < count
                               ? reference(input[i], static_cast<unsigned>(x) + i - inputOffset, y, map)
                               : input[i];
    assert(inPlace[i] == wanted);
  }
}

void testCalibratedSpans() {
  constexpr uint8_t palettes[][4] = {{0, 85, 170, 255}, {0, 43, 125, 255}, {0, 92, 199, 255}};
  for (const auto& levels : palettes) {
    imageops::OrderedGrayMap map;
    assert(imageops::buildOrderedGrayMap(map, levels));
    for (int gray = 0; gray < 256; ++gray) {
      memset(input, gray, CAPACITY);
      for (int y = 0; y < 8; ++y) {
        for (int x = 0; x < 8; ++x) check(33, 16, 16, x, y, &map);
      }
    }
    for (size_t i = 0; i < CAPACITY; ++i) input[i] = i % 256;
    check(15, 17, 18, INT_MIN, INT_MAX, &map);
    check(800, 16, 16, INT_MAX, INT_MIN, &map);
    check(799, 17, 18, INT_MIN, INT_MAX, &map);
  }
}

}  // namespace

void testTilePlanes();
void testRgb24();
void testIndexed();

int main() {
  testTilePlanes();
  testRgb24();
  testIndexed();
  testCalibratedSpans();
  imageops::ditherOrdered4LevelSpan(nullptr, nullptr, 0, INT_MIN, INT_MAX);
  imageops::ditherOrdered4LevelSpan(input, nullptr, 0, 0, 0);
  imageops::ditherOrdered4LevelSpan(nullptr, output, 0, 0, 0);
  for (int gray = 0; gray < 256; ++gray) {
    memset(input, gray, CAPACITY);
    for (int y = 0; y < 8; ++y) {
      for (int x = 0; x < 8; ++x) {
        assert(imageops::applyOrderedDither4Level(gray, x, y) == blueNoiseReference(gray, x, y));
        check(33, 16, 16, x, y);
      }
    }
  }
  uint32_t random = 0x12345678;
  for (auto& value : input) {
    random ^= random << 13;
    random ^= random >> 17;
    random ^= random << 5;
    value = random >> 24;
  }
  constexpr size_t LARGE[] = {127, 128, 129, 480, 799, 800};
  for (size_t test = 0; test < 82 + sizeof(LARGE) / sizeof(LARGE[0]); ++test) {
    const size_t count = test < 82 ? test : LARGE[test - 82];
    for (size_t in = 16; in < 32; ++in) {
      for (size_t out = 16; out < 32; ++out) check(count, in, out, -static_cast<int>(in), -static_cast<int>(out));
    }
    // Redzones immediately follow every alignment's valid span, including staging.
    for (size_t offset = 0; count && offset < 16; ++offset) {
      std::unique_ptr<uint8_t[]> source(new uint8_t[count + offset]);
      std::unique_ptr<uint8_t[]> destination(new uint8_t[count + offset]);
      memset(source.get(), 0x5a, count + offset);
      memset(destination.get(), 0xa5, count + offset);
      memcpy(source.get() + offset, input, count);
      imageops::ditherOrdered4LevelSpan(source.get() + offset, destination.get() + offset, count, INT_MAX, INT_MIN);
      for (size_t i = 0; i < count; ++i) {
        assert(destination[offset + i] == blueNoiseReference(input[i], unsigned(INT_MAX) + i, INT_MIN));
        assert(source[offset + i] == input[i]);
      }
      for (size_t i = 0; i < offset; ++i) assert(source[i] == 0x5a && destination[i] == 0xa5);
      imageops::ditherOrdered4LevelSpan(source.get() + offset, source.get() + offset, count, INT_MIN, INT_MAX);
      for (size_t i = 0; i < count; ++i) {
        assert(source[offset + i] == blueNoiseReference(input[i], unsigned(INT_MIN) + i, INT_MAX));
      }
      for (size_t i = 0; i < offset; ++i) assert(source[i] == 0x5a);
    }
  }
  check(800, 16, 16, INT_MAX, INT_MIN);
  check(799, 17, 18, INT_MIN, INT_MAX);
  puts(
      "PASS: ImageOps blue-noise luminances/phases/lanes, alignments/tails, guards, exact-size reads, in-place and "
      "extreme "
      "coordinates");
}
