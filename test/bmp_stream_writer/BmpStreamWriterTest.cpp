#include <Print.h>
#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

#include "BitmapHelpers.h"
#include "BmpStreamWriter.h"

namespace {

class VectorPrint final : public Print {
 public:
  size_t write(const uint8_t value) override {
    bytes.push_back(value);
    return 1;
  }

  std::vector<uint8_t> bytes;
};

uint32_t read32(const std::vector<uint8_t>& bytes, const size_t offset) {
  return bytes[offset] | static_cast<uint32_t>(bytes[offset + 1]) << 8 |
         static_cast<uint32_t>(bytes[offset + 2]) << 16 | static_cast<uint32_t>(bytes[offset + 3]) << 24;
}

// Complete headers of a 9x3 bitmap; saved screenshots and cached covers depend on every byte.
TEST(BmpHeader, MatchesReferenceBytes) {
  // clang-format off
  const std::vector<uint8_t> oneBitBottomUp = {
      'B', 'M', 74, 0, 0, 0, 0, 0, 0, 0, 62, 0, 0, 0,
      40, 0, 0, 0, 9, 0, 0, 0, 3, 0, 0, 0, 1, 0, 1, 0, 0, 0, 0, 0, 12, 0, 0, 0,
      0x13, 0x0B, 0, 0, 0x13, 0x0B, 0, 0, 2, 0, 0, 0, 2, 0, 0, 0,
      0, 0, 0, 0, 255, 255, 255, 0};
  const std::vector<uint8_t> twoBitTopDown = {
      'B', 'M', 82, 0, 0, 0, 0, 0, 0, 0, 70, 0, 0, 0,
      40, 0, 0, 0, 9, 0, 0, 0, 0xFD, 0xFF, 0xFF, 0xFF, 1, 0, 2, 0, 0, 0, 0, 0, 12, 0, 0, 0,
      0x13, 0x0B, 0, 0, 0x13, 0x0B, 0, 0, 4, 0, 0, 0, 4, 0, 0, 0,
      0, 0, 0, 0, 0x55, 0x55, 0x55, 0, 0xAA, 0xAA, 0xAA, 0, 255, 255, 255, 0};
  // clang-format on
  VectorPrint output;
  ASSERT_TRUE(writeBmpHeader(output, 9, 3, 1, BmpRowOrder::BottomUp));
  EXPECT_EQ(output.bytes, oneBitBottomUp);
  output.bytes.clear();
  ASSERT_TRUE(writeBmpHeader(output, 9, 3, 2, BmpRowOrder::TopDown));
  EXPECT_EQ(output.bytes, twoBitTopDown);
}

// Gray-UI boards store covers and sleep images with one byte per pixel.
TEST(BmpHeader, WritesEightBitGrayPalette) {
  VectorPrint output;
  ASSERT_TRUE(writeBmpHeader(output, 9, 3, 8, BmpRowOrder::TopDown));
  ASSERT_EQ(output.bytes.size(), 54 + 256 * 4);
  EXPECT_EQ(read32(output.bytes, 2), 54 + 256 * 4 + 12 * 3);
  EXPECT_EQ(read32(output.bytes, 10), 54 + 256 * 4);
  EXPECT_EQ(output.bytes[28], 8);
  EXPECT_EQ(read32(output.bytes, 34), 12 * 3);
  EXPECT_EQ(read32(output.bytes, 46), 256);
  for (uint32_t i = 0; i < 256; ++i) EXPECT_EQ(read32(output.bytes, 54 + i * 4), i * 0x010101);
}

TEST(BmpHeader, RejectsOtherDepths) {
  VectorPrint output;
  EXPECT_FALSE(writeBmpHeader(output, 9, 3, 4, BmpRowOrder::TopDown));
  EXPECT_TRUE(output.bytes.empty());
}

TEST(BmpStreamWriter, WritesTwoBitTopDownBitmap) {
  VectorPrint output;
  BmpStreamWriter writer;
  ASSERT_TRUE(writer.begin(output, 2, 1, false));

  ASSERT_EQ(output.bytes.size(), 70);
  EXPECT_EQ(read32(output.bytes, 2), 74);
  EXPECT_EQ(read32(output.bytes, 10), 70);
  EXPECT_EQ(read32(output.bytes, 18), 2);
  EXPECT_EQ(read32(output.bytes, 22), UINT32_MAX);
  EXPECT_EQ(output.bytes[28], 2);
  EXPECT_EQ(output.bytes[58], 0x55);
  EXPECT_EQ(output.bytes[62], 0xAA);

  const uint8_t row[] = {0, 255};
  ASSERT_TRUE(writer.writeRow(row, 0));
  ASSERT_EQ(output.bytes.size(), 74);
  EXPECT_EQ(output.bytes[70], 0x30);
}

TEST(BmpStreamWriter, WritesOneBitTopDownBitmap) {
  VectorPrint output;
  BmpStreamWriter writer;
  ASSERT_TRUE(writer.begin(output, 2, 1, true));

  ASSERT_EQ(output.bytes.size(), 62);
  EXPECT_EQ(read32(output.bytes, 2), 66);
  EXPECT_EQ(read32(output.bytes, 10), 62);
  EXPECT_EQ(output.bytes[28], 1);

  const uint8_t row[] = {0, 255};
  ASSERT_TRUE(writer.writeRow(row, 0));
  ASSERT_EQ(output.bytes.size(), 66);
  EXPECT_EQ(output.bytes[62], 0x40);
}

TEST(BmpStreamWriter, AreaAveragesRowsBeforePacking) {
  VectorPrint output;
  BmpStreamWriter writer;
  ASSERT_TRUE(writer.begin(output, 2, 1, false));

  GrayRowScaler scaler;
  ASSERT_TRUE(scaler.begin(4, 2, writer));
  const uint8_t first[] = {0, 10, 20, 30};
  const uint8_t second[] = {40, 50, 60, 70};
  ASSERT_TRUE(scaler.writeRow(first, 0));
  EXPECT_EQ(output.bytes.size(), 70);
  ASSERT_TRUE(scaler.writeRow(second, 1));
  ASSERT_EQ(output.bytes.size(), 74);
  EXPECT_EQ(output.bytes[70], 0x10);
}

TEST(BmpStreamWriter, CalculatesFitAndCropDimensions) {
  int width;
  int height;
  ASSERT_TRUE(calculateBmpOutputSize(600, 900, 480, 800, false, width, height));
  EXPECT_EQ(width, 480);
  EXPECT_EQ(height, 720);
  ASSERT_TRUE(calculateBmpOutputSize(600, 900, 480, 800, true, width, height));
  EXPECT_EQ(width, 533);
  EXPECT_EQ(height, 800);
}

}  // namespace

TEST(PanelGrayLevels, EvenLevelsKeepBalancedThresholds) {
  const uint8_t even[4] = {0, 85, 170, 255};
  setPanelGrayLevels(even);
  int value = -1;
  EXPECT_EQ(quantizePanelLevel(42, value), 0);
  EXPECT_EQ(quantizePanelLevel(43, value), 1);
  EXPECT_EQ(value, 85);
  EXPECT_EQ(quantizePanelLevel(127, value), 1);
  EXPECT_EQ(quantizePanelLevel(128, value), 2);
  EXPECT_EQ(quantizePanelLevel(212, value), 2);
  EXPECT_EQ(quantizePanelLevel(213, value), 3);
  EXPECT_STREQ(panelGrayLevelsTag(), "");  // cached covers keep their names
}

TEST(PanelGrayLevels, MeasuredLevelsMoveThresholdsAndCacheNames) {
  const uint8_t a4[4] = {0, 87, 168, 255};  // EEGO A4 tuned four-gray waveform
  setPanelGrayLevels(a4);
  int value = -1;
  EXPECT_EQ(quantizePanelLevel(90, value), 1);  // a mid-gray cover title stays dark gray
  EXPECT_EQ(value, 87);
  EXPECT_EQ(quantizePanelLevel(43, value), 0);
  EXPECT_EQ(quantizePanelLevel(44, value), 1);
  EXPECT_EQ(quantizePanelLevel(127, value), 1);
  EXPECT_EQ(quantizePanelLevel(128, value), 2);
  EXPECT_EQ(quantizePanelLevel(211, value), 2);
  EXPECT_EQ(quantizePanelLevel(212, value), 3);
  EXPECT_STREQ(panelGrayLevelsTag(), "_lv0057a8ff");
  const uint8_t even[4] = {0, 85, 170, 255};
  setPanelGrayLevels(even);
}

TEST(AtkinsonDitherer, RowMatchesSinglePixels) {
  const uint8_t panels[2][4] = {{0, 85, 170, 255}, {0, 92, 199, 255}};
  uint32_t random = 1;
  const auto next = [&random](const uint32_t limit) {
    random = random * 1103515245u + 12345u;
    return (random >> 16) % limit;
  };
  for (const auto& panel : panels) {
    setPanelGrayLevels(panel);
    for (const int width : {1, 2, 3, 97, 680}) {
      AtkinsonDitherer single(width, true);
      AtkinsonDitherer whole(width, true);
      for (int y = 0; y < 40; y++) {
        std::vector<uint8_t> row(width);
        for (auto& gray : row) gray = next(3) ? 255 : next(256);  // mostly white, as a page
        std::vector<uint8_t> expected;
        for (int x = 0; x < width; x++) expected.push_back(single.processPixel(row[x], x));
        whole.processPanelRow(row.data(), width);
        ASSERT_EQ(row, expected) << "width " << width << ", row " << y;
        single.nextRow();
        whole.nextRow();
      }
    }
  }
  setPanelGrayLevels(panels[0]);
}
