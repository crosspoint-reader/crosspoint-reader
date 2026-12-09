#include <gtest/gtest.h>

#include <utility>
#include <vector>

#include "Epub/LineGuide.h"

namespace {

TEST(LineGuideTest, ComputeSpanNormalLine) {
  const auto span = lineguide::computeSpan(10, 200, 30, 100, 6, 20, 2);
  EXPECT_TRUE(span.valid);
  EXPECT_EQ(span.x0, 10);
  EXPECT_EQ(span.x1, 230);
  EXPECT_EQ(span.y, 108);
}

TEST(LineGuideTest, ComputeSpanClampsLargeOffsetToInterlineGap) {
  // gapBelow=10: maxBelow = max(10/2, 10-3) = 7 -> y = 100 + 6 + 7 = 113 (leaves 3 px above next line).
  const auto span = lineguide::computeSpan(10, 200, 30, 100, 6, 10, 12);
  EXPECT_TRUE(span.valid);
  EXPECT_EQ(span.y, 113);
  EXPECT_LE(span.y, 100 + 6 + 10 - 3);

  // Tight gapBelow=4: maxBelow = 4/2 = 2 -> y = 100 + 6 + 2 = 108.
  const auto tight = lineguide::computeSpan(10, 200, 30, 100, 6, 4, 12);
  EXPECT_TRUE(tight.valid);
  EXPECT_EQ(tight.y, 108);
}

TEST(LineGuideTest, ComputeSpanNegativeOffsetMovesUpToBaseline) {
  // Partial negative offset: cuts through descenders (baseline + 6 - 3 = 103).
  const auto mid = lineguide::computeSpan(10, 200, 30, 100, 6, 16, -3);
  EXPECT_TRUE(mid.valid);
  EXPECT_EQ(mid.y, 103);

  // Large negative offset clamps at baseline (sits right under a/b/c, never climbs into letter body).
  const auto atBaseline = lineguide::computeSpan(10, 200, 30, 100, 6, 16, -12);
  EXPECT_TRUE(atBaseline.valid);
  EXPECT_EQ(atBaseline.y, 100);
}

TEST(LineGuideTest, ComputeSpanHandlesNegativeDescentAndZeroGap) {
  const auto span = lineguide::computeSpan(20, 120, 40, 100, -7, 0, 5);
  EXPECT_TRUE(span.valid);
  EXPECT_EQ(span.x0, 20);
  EXPECT_EQ(span.x1, 160);
  EXPECT_EQ(span.y, 107);  // 100 + abs(-7) + 0
}

TEST(LineGuideTest, ComputeSpanRejectsEmptyOrInvalidWidth) {
  EXPECT_FALSE(lineguide::computeSpan(10, 10, 0, 100, 6, 20, 2).valid);
  EXPECT_FALSE(lineguide::computeSpan(10, 10, -5, 100, 6, 20, 2).valid);
  EXPECT_FALSE(lineguide::computeSpan(200, 100, 30, 100, 6, 20, 2).valid);
}

TEST(LineGuideTest, ComputeSpanFromBoundsSupportsRtlOrder) {
  const auto span = lineguide::computeSpanFromBounds(40, 280, 100, 6, 16, 2);
  EXPECT_TRUE(span.valid);
  EXPECT_EQ(span.x0, 40);
  EXPECT_EQ(span.x1, 280);
  EXPECT_EQ(span.y, 108);
}

TEST(LineGuideTest, ForEachMarkDotsSmallAndLargeFont) {
  const lineguide::Span span{0, 15, 108, true};

  std::vector<std::pair<int, int>> smallMarks;
  lineguide::forEachMark(span, lineguide::Mode::Dots, 20, [&](int x, int w) { smallMarks.emplace_back(x, w); });
  const std::vector<std::pair<int, int>> expectedSmall = {{0, 1}, {4, 1}, {8, 1}, {12, 1}};
  EXPECT_EQ(smallMarks, expectedSmall);

  std::vector<std::pair<int, int>> largeMarks;
  lineguide::forEachMark(span, lineguide::Mode::Dots, 30, [&](int x, int w) { largeMarks.emplace_back(x, w); });
  const std::vector<std::pair<int, int>> expectedLarge = {{0, 2}, {4, 2}, {8, 2}, {12, 2}};
  EXPECT_EQ(largeMarks, expectedLarge);
}

TEST(LineGuideTest, ForEachMarkDashesAndClipTail) {
  const lineguide::Span span{0, 11, 108, true};
  std::vector<std::pair<int, int>> marks;
  lineguide::forEachMark(span, lineguide::Mode::Dashes, 20, [&](int x, int w) { marks.emplace_back(x, w); });
  const std::vector<std::pair<int, int>> expected = {{0, 3}, {6, 3}};
  EXPECT_EQ(marks, expected);

  const lineguide::Span shortSpan{0, 8, 108, true};
  std::vector<std::pair<int, int>> clipped;
  lineguide::forEachMark(shortSpan, lineguide::Mode::Dashes, 20, [&](int x, int w) { clipped.emplace_back(x, w); });
  const std::vector<std::pair<int, int>> expectedClipped = {{0, 3}, {6, 2}};
  EXPECT_EQ(clipped, expectedClipped);
}

TEST(LineGuideTest, ForEachMarkOffAndInvalidSpanEmitNothing) {
  const lineguide::Span validSpan{0, 20, 108, true};
  int calls = 0;
  lineguide::forEachMark(validSpan, lineguide::Mode::Off, 20, [&](int, int) { ++calls; });
  EXPECT_EQ(calls, 0);

  const lineguide::Span invalidSpan{0, 20, 108, false};
  lineguide::forEachMark(invalidSpan, lineguide::Mode::Dots, 20, [&](int, int) { ++calls; });
  EXPECT_EQ(calls, 0);
}

TEST(LineGuideTest, ScopeRestoresPreviousConfig) {
  const lineguide::Config orig = lineguide::config();
  {
    lineguide::Config active;
    active.mode = lineguide::Mode::Dashes;
    active.offsetPx = 6;
    active.tone = lineguide::Tone::Medium;
    active.lineCompression = 1.45f;
    active.bwOnly = true;
    lineguide::Scope scope(active);
    EXPECT_EQ(lineguide::config().mode, lineguide::Mode::Dashes);
    EXPECT_EQ(lineguide::config().offsetPx, 6);
    EXPECT_EQ(lineguide::config().tone, lineguide::Tone::Medium);
    EXPECT_FLOAT_EQ(lineguide::config().lineCompression, 1.45f);
    EXPECT_TRUE(lineguide::config().bwOnly);
  }
  EXPECT_EQ(lineguide::config().mode, orig.mode);
  EXPECT_EQ(lineguide::config().offsetPx, orig.offsetPx);
}

TEST(LineGuideTest, PackMarks2bppEncodesToneBits) {
  const lineguide::Span span{0, 8, 108, true};
  uint8_t buf[2] = {0xFF, 0xFF};
  // Dots at x=0 and x=4 with width 1 and ink2bpp=1 (0b01) -> byte0 = 0b01000000 = 0x40, byte1 = 0x40.
  lineguide::packMarks2bpp(span, lineguide::Mode::Dots, 20, 1, 0, 8, buf);
  EXPECT_EQ(buf[0], 0x40);
  EXPECT_EQ(buf[1], 0x40);

  // Dashes on [0, 8): (0,3) and (6,2) with ink2bpp=2 (0b10):
  // pixels 0,1,2 -> 10 10 10 00 = 0xA8; pixels 6,7 -> 00 00 10 10 = 0x0A.
  lineguide::packMarks2bpp(span, lineguide::Mode::Dashes, 20, 2, 0, 8, buf);
  EXPECT_EQ(buf[0], 0xA8);
  EXPECT_EQ(buf[1], 0x0A);

  // Sparse BW Light dots on [0, 8): x=0 and x=6 with width 1 and ink2bpp=1 -> 0x40, 0x04.
  lineguide::packMarks2bpp(span, lineguide::Mode::Dots, 20, 1, 0, 8, buf, /*sparseLight=*/true);
  EXPECT_EQ(buf[0], 0x40);
  EXPECT_EQ(buf[1], 0x04);
}

}  // namespace
