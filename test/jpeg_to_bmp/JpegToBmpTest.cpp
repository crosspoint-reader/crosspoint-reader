#include <Arduino.h>
#include <HalDisplay.h>
#include <HalStorage.h>
#include <JpegToBmpConverter.h>
#include <Print.h>
#include <gtest/gtest.h>

#include <cstdint>
#include <limits>
#include <vector>

#include "ScalingJpeg.h"

namespace {

// 64x64 SOF2 progressive grayscale JPEG: top half black (0), bottom half white (255).
// Includes a COM padding marker because JPEGDEC rejects files shorter than 256 bytes.
constexpr uint8_t PROG_64X64_GRAY_JPEG[] = {
    0xff, 0xd8, 0xff, 0xfe, 0x00, 0x86, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0xff, 0xdb, 0x00, 0x43, 0x00, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08,
    0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08,
    0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08,
    0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0x08, 0xff, 0xc2,
    0x00, 0x0b, 0x08, 0x00, 0x40, 0x00, 0x40, 0x01, 0x01, 0x11, 0x00, 0xff, 0xc4, 0x00, 0x15, 0x00, 0x01, 0x01, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x08, 0xff, 0xda, 0x00, 0x08,
    0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x9f, 0xc0, 0x00, 0x00, 0x00, 0x5f, 0xe0, 0x00, 0x00, 0x00, 0x3f, 0xff, 0xd9,
};

class ByteOutput final : public Print {
 public:
  std::vector<uint8_t> bytes;
  size_t maxBytes = std::numeric_limits<size_t>::max();

  size_t write(uint8_t value) override { return write(&value, 1); }
  size_t write(const uint8_t* data, size_t count) override {
    if (bytes.size() >= maxBytes) return 0;
    const size_t remaining = maxBytes - bytes.size();
    const size_t toWrite = count < remaining ? count : remaining;
    bytes.insert(bytes.end(), data, data + toWrite);
    return toWrite;
  }
};

uint32_t le32(const std::vector<uint8_t>& b, size_t at) {
  return uint32_t{b[at]} | (uint32_t{b[at + 1]} << 8) | (uint32_t{b[at + 2]} << 16) | (uint32_t{b[at + 3]} << 24);
}

int bmpPixelLevel(const std::vector<uint8_t>& b, int x, int y) {
  const unsigned bits = b[28];
  const uint32_t width = le32(b, 18);
  const auto rawHeight = static_cast<int32_t>(le32(b, 22));
  if (rawHeight > 0) y = rawHeight - 1 - y;
  const size_t row = le32(b, 10) + static_cast<size_t>(y) * ((width * bits + 31) / 32 * 4);
  const uint8_t byte = b[row + static_cast<size_t>(x) * bits / 8];
  return bits == 1 ? ((byte >> (7 - x % 8)) & 1) : ((byte >> (6 - (x % 4) * 2)) & 3);
}

class JpegToBmpTest : public ::testing::Test {
 protected:
  void SetUp() override {
    FileTest::files.clear();
    ESP.freeHeap = 400000;
    display.width = 40;
    display.height = 528;
    JpegTestClock::reset(0, 0);
  }

  void openFixture(const uint8_t* data, size_t size, HalFile& file) {
    FileTest::files["/input.jpg"].assign(data, data + size);
    ASSERT_TRUE(Storage.openFileForRead("TST", "/input.jpg", file));
  }

  void expectValidBmp(const std::vector<uint8_t>& b, uint32_t expectedW, uint32_t expectedH, uint8_t expectedBpp) {
    ASSERT_GE(b.size(), 62u);
    EXPECT_EQ(b[0], 'B');
    EXPECT_EQ(b[1], 'M');
    EXPECT_EQ(le32(b, 2), b.size());
    EXPECT_EQ(le32(b, 18), expectedW);
    EXPECT_EQ(static_cast<int32_t>(le32(b, 22)), -static_cast<int32_t>(expectedH));
    EXPECT_EQ(b[28], expectedBpp);
    const uint32_t headerSize = 54 + (1u << expectedBpp) * 4;
    const uint32_t stride = (expectedW * expectedBpp + 31) / 32 * 4;
    EXPECT_EQ(le32(b, 10), headerSize);
    EXPECT_EQ(b.size(), headerSize + stride * expectedH);
  }
};

TEST_F(JpegToBmpTest, DownscalesBaselineAcrossAllDctScales) {
  // WIDE_JPEG is 528x40 (gray 104 except last 8 columns black).
  // Targets hit 1/8 (66x5), 1/4 (132x10), 1/2 + GrayRowScaler (198x15), 1/2 (264x20), and 1/1 (528x40).
  const std::pair<int, int> targets[] = {{66, 5}, {132, 10}, {198, 15}, {264, 20}, {528, 40}};
  for (const auto [w, h] : targets) {
    HalFile file;
    openFixture(WIDE_JPEG, sizeof(WIDE_JPEG), file);
    ByteOutput out;
    ASSERT_TRUE(JpegToBmpConverter::jpegFileTo1BitBmpStreamWithSize(file, out, w, h));
    expectValidBmp(out.bytes, static_cast<uint32_t>(w), static_cast<uint32_t>(h), 1);
    EXPECT_EQ(bmpPixelLevel(out.bytes, w - 1, h / 2), 0);
  }
}

TEST_F(JpegToBmpTest, HandlesOddDimensionsAndCropModes) {
  // SCALING_JPEG is 25x19 (odd ceil grids: 1/8 -> 4x3, 1/4 -> 7x5, 1/2 -> 13x10, 1/1 -> 25x19).
  for (const auto [w, h] : std::vector<std::pair<int, int>>{{4, 3}, {7, 5}, {13, 10}, {25, 19}}) {
    HalFile file;
    openFixture(SCALING_JPEG, sizeof(SCALING_JPEG), file);
    ByteOutput out;
    ASSERT_TRUE(JpegToBmpConverter::jpegFileTo1BitBmpStreamWithSize(file, out, w, h));
    expectValidBmp(out.bytes, static_cast<uint32_t>(w), static_cast<uint32_t>(h), 1);
  }

  // 2-bit cover sizing swaps display width/height: targetWidth=132, targetHeight=20.
  display.width = 20;
  display.height = 132;
  {
    HalFile file;
    openFixture(WIDE_JPEG, sizeof(WIDE_JPEG), file);
    ByteOutput out;
    ASSERT_TRUE(JpegToBmpConverter::jpegFileToBmpStream(file, out, /*crop=*/false));
    expectValidBmp(out.bytes, 132, 10, 2);
  }
  {
    HalFile file;
    openFixture(WIDE_JPEG, sizeof(WIDE_JPEG), file);
    ByteOutput out;
    ASSERT_TRUE(JpegToBmpConverter::jpegFileToBmpStream(file, out, /*crop=*/true));
    expectValidBmp(out.bytes, 264, 20, 2);
  }
}

TEST_F(JpegToBmpTest, ProgressiveJpegUsesEighthScaleAndSmoothUpscale) {
  display.width = 48;
  display.height = 48;

  HalFile file;
  openFixture(PROG_64X64_GRAY_JPEG, sizeof(PROG_64X64_GRAY_JPEG), file);
  ByteOutput out;
  ASSERT_TRUE(JpegToBmpConverter::jpegFileToBmpStream(file, out, /*crop=*/false));
  expectValidBmp(out.bytes, 48, 48, 2);
  EXPECT_EQ(bmpPixelLevel(out.bytes, 24, 2), 0);
  EXPECT_EQ(bmpPixelLevel(out.bytes, 24, 45), 3);
}

TEST_F(JpegToBmpTest, YieldIsTimeThrottledWithFakeClock) {
  // Target 66x5 has outHeight < 8, isolating JpegToBmpConverter yields from BmpStreamWriter.
  {
    JpegTestClock::reset(1000, 0);
    HalFile file;
    openFixture(WIDE_JPEG, sizeof(WIDE_JPEG), file);
    ByteOutput out;
    ASSERT_TRUE(JpegToBmpConverter::jpegFileTo1BitBmpStreamWithSize(file, out, 66, 5));
    EXPECT_EQ(JpegTestClock::vTaskDelayCalls, 0);
  }
  {
    JpegTestClock::reset(0, 100);
    HalFile file;
    openFixture(WIDE_JPEG, sizeof(WIDE_JPEG), file);
    ByteOutput out;
    ASSERT_TRUE(JpegToBmpConverter::jpegFileTo1BitBmpStreamWithSize(file, out, 66, 5));
    EXPECT_GE(JpegTestClock::vTaskDelayCalls, 1);
    EXPECT_LT(JpegTestClock::vTaskDelayCalls, 10);
  }
  {
    JpegTestClock::reset(std::numeric_limits<uint32_t>::max() - 100u, 100);
    HalFile file;
    openFixture(WIDE_JPEG, sizeof(WIDE_JPEG), file);
    ByteOutput out;
    ASSERT_TRUE(JpegToBmpConverter::jpegFileTo1BitBmpStreamWithSize(file, out, 66, 5));
    EXPECT_GE(JpegTestClock::vTaskDelayCalls, 1);
  }
}

TEST_F(JpegToBmpTest, RejectsInvalidInputsAndPropagatesErrors) {
  // Unsupported 3-component subsampling (0x41 = 4:1:1) fails before decode().
  {
    std::vector<uint8_t> badSub(SCALING_JPEG, SCALING_JPEG + sizeof(SCALING_JPEG));
    bool patched = false;
    for (size_t i = 0; i + 12 < badSub.size(); ++i) {
      if (badSub[i] == 0xff && badSub[i + 1] == 0xc0 && badSub[i + 9] == 0x01) {
        badSub[i + 3] = 0x11;   // SOF0 length for 3 components
        badSub[i + 9] = 0x03;   // 3 components (YCbCr)
        badSub[i + 11] = 0x41;  // 4:1:1 luma sampling (unsupported by JPEGDEC)
        const uint8_t chroma[6] = {0x02, 0x11, 0x00, 0x03, 0x11, 0x00};
        badSub.insert(badSub.begin() + static_cast<std::ptrdiff_t>(i + 13), chroma, chroma + 6);
        patched = true;
        break;
      }
    }
    ASSERT_TRUE(patched);
    HalFile file;
    openFixture(badSub.data(), badSub.size(), file);
    ByteOutput out;
    EXPECT_FALSE(JpegToBmpConverter::jpegFileTo1BitBmpStreamWithSize(file, out, 25, 19));
    EXPECT_TRUE(out.bytes.empty());
  }

  // Empty, closed, low-heap, and short-write failures.
  {
    HalFile empty;
    openFixture(SCALING_JPEG, 0, empty);
    ByteOutput out;
    EXPECT_FALSE(JpegToBmpConverter::jpegFileTo1BitBmpStreamWithSize(empty, out, 25, 19));
    EXPECT_TRUE(out.bytes.empty());
  }
  {
    HalFile closed;
    ByteOutput out;
    EXPECT_FALSE(JpegToBmpConverter::jpegFileTo1BitBmpStreamWithSize(closed, out, 25, 19));
    EXPECT_TRUE(out.bytes.empty());
  }
  {
    ESP.freeHeap = 1024;
    HalFile file;
    openFixture(SCALING_JPEG, sizeof(SCALING_JPEG), file);
    ByteOutput out;
    EXPECT_FALSE(JpegToBmpConverter::jpegFileTo1BitBmpStreamWithSize(file, out, 25, 19));
    EXPECT_TRUE(out.bytes.empty());
    ESP.freeHeap = 400000;
  }
  {
    HalFile file;
    openFixture(SCALING_JPEG, sizeof(SCALING_JPEG), file);
    ByteOutput out;
    out.maxBytes = 70;
    EXPECT_FALSE(JpegToBmpConverter::jpegFileTo1BitBmpStreamWithSize(file, out, 25, 19));
  }
}

}  // namespace
