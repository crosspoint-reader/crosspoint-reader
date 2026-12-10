#include <XtcPageRender.h>
#include <gtest/gtest.h>

#include <cstdint>
#include <iterator>
#include <string>
#include <vector>

namespace {

struct Pixel {
  uint16_t x;
  uint16_t y;
  uint8_t value;
};

struct Draw {
  uint16_t x;
  uint16_t y;
  bool black;
};

std::vector<Pixel> collectPixels(const uint8_t* page, size_t size, uint16_t width, uint16_t height, uint8_t bitDepth) {
  std::vector<Pixel> pixels;
  const bool ok =
      xtcpage::forEachPixel(page, size, width, height, bitDepth,
                            [&](uint16_t x, uint16_t y, uint8_t value) { pixels.push_back(Pixel{x, y, value}); });
  EXPECT_TRUE(ok);
  return pixels;
}

std::vector<Draw> collectPass(const uint8_t* page, size_t size, uint16_t width, uint16_t height, uint8_t bitDepth,
                              xtcpage::RenderPass pass) {
  std::vector<Draw> draws;
  const bool ok = xtcpage::renderPass(page, size, width, height, bitDepth, pass,
                                      [&](uint16_t x, uint16_t y, bool black) { draws.push_back(Draw{x, y, black}); });
  EXPECT_TRUE(ok);
  return draws;
}

void expectDraw(const std::vector<Draw>& draws, size_t index, uint16_t x, uint16_t y, bool black) {
  ASSERT_LT(index, draws.size());
  EXPECT_EQ(draws[index].x, x);
  EXPECT_EQ(draws[index].y, y);
  EXPECT_EQ(draws[index].black, black);
}

enum class TestStyle : uint8_t { Regular = 0, Bold = 1 };

struct ScreenCall {
  enum class Kind { Clear, Text, Display };
  Kind kind;
  int fontId = 0;
  int y = 0;
  std::string text{};
  bool black = false;
  TestStyle style = TestStyle::Regular;
};

class RecordingRenderer {
 public:
  std::vector<ScreenCall> calls;

  void clearScreen() { calls.push_back({ScreenCall::Kind::Clear}); }
  void drawCenteredText(int fontId, int y, const char* text, bool black, TestStyle style) {
    calls.push_back({ScreenCall::Kind::Text, fontId, y, text, black, style});
  }
  void displayBuffer() { calls.push_back({ScreenCall::Kind::Display}); }
};

}  // namespace

TEST(XtcPageRender, BufferBytesFollowsPackedFormats) {
  EXPECT_EQ(xtcpage::bufferBytes(8, 8, 1), 8u);
  EXPECT_EQ(xtcpage::bufferBytes(13, 5, 1), 10u);
  EXPECT_EQ(xtcpage::bufferBytes(8, 8, 2), 16u);
  EXPECT_EQ(xtcpage::bufferBytes(13, 9, 2), 52u);
  EXPECT_EQ(xtcpage::bufferBytes(0, 8, 1), 0u);
  EXPECT_EQ(xtcpage::bufferBytes(8, 0, 2), 0u);
  EXPECT_EQ(xtcpage::bufferBytes(8, 8, 3), 0u);
}

TEST(XtcPageRender, PageFailureScreenSelectionAndDrawSequence) {
  for (const xtcpage::PageFailure failure : {xtcpage::PageFailure::Metadata, xtcpage::PageFailure::Load}) {
    RecordingRenderer renderer;
    xtcpage::drawPageFailureScreen(renderer, failure, 12, TestStyle::Bold, "page-load-error", "memory-error");

    ASSERT_EQ(renderer.calls.size(), 3u);
    EXPECT_EQ(renderer.calls[0].kind, ScreenCall::Kind::Clear);
    EXPECT_EQ(renderer.calls[1].kind, ScreenCall::Kind::Text);
    EXPECT_EQ(renderer.calls[1].fontId, 12);
    EXPECT_EQ(renderer.calls[1].y, 300);
    EXPECT_EQ(renderer.calls[1].text, "page-load-error");
    EXPECT_TRUE(renderer.calls[1].black);
    EXPECT_EQ(renderer.calls[1].style, TestStyle::Bold);
    EXPECT_EQ(renderer.calls[2].kind, ScreenCall::Kind::Display);
  }

  RecordingRenderer renderer;
  xtcpage::drawPageFailureScreen(renderer, xtcpage::PageFailure::Memory, 12, TestStyle::Bold, "page-load-error",
                                 "memory-error");
  ASSERT_EQ(renderer.calls.size(), 3u);
  EXPECT_EQ(renderer.calls[0].kind, ScreenCall::Kind::Clear);
  EXPECT_EQ(renderer.calls[1].kind, ScreenCall::Kind::Text);
  EXPECT_EQ(renderer.calls[1].text, "memory-error");
  EXPECT_EQ(renderer.calls[2].kind, ScreenCall::Kind::Display);
}

TEST(XtcPageRender, OneBitPixelsFollowPackedRows) {
  const uint8_t page[] = {0xA5, 0x3C};
  const std::vector<Pixel> pixels = collectPixels(page, sizeof(page), 8, 2, 1);
  const uint8_t expected[] = {1, 0, 1, 0, 0, 1, 0, 1, 0, 0, 1, 1, 1, 1, 0, 0};

  ASSERT_EQ(pixels.size(), std::size(expected));
  for (size_t i = 0; i < pixels.size(); i++) {
    EXPECT_EQ(pixels[i].x, i % 8);
    EXPECT_EQ(pixels[i].y, i / 8);
    EXPECT_EQ(pixels[i].value, expected[i]) << "pixel " << i;
  }
}

TEST(XtcPageRender, OneBitPixelsIgnoreRowPadding) {
  const uint8_t page[] = {0xA0, 0x40};
  const std::vector<Pixel> pixels = collectPixels(page, sizeof(page), 3, 2, 1);
  const uint8_t expected[] = {1, 0, 1, 0, 1, 0};

  ASSERT_EQ(pixels.size(), std::size(expected));
  for (size_t i = 0; i < pixels.size(); i++) {
    EXPECT_EQ(pixels[i].value, expected[i]) << "pixel " << i;
  }
}

TEST(XtcPageRender, TwoBitPixelsFollowPlanesAndColumnOrder) {
  // width 2, height 8: each column is one byte, planes are column-major right-to-left.
  const uint8_t page[] = {0xAA, 0xCC, 0x55, 0x33};
  const std::vector<Pixel> pixels = collectPixels(page, sizeof(page), 2, 8, 2);
  const uint8_t expected[] = {2, 2, 2, 1, 1, 2, 1, 1, 2, 2, 2, 1, 1, 2, 1, 1};

  ASSERT_EQ(pixels.size(), std::size(expected));
  for (size_t i = 0; i < pixels.size(); i++) {
    EXPECT_EQ(pixels[i].x, i % 2);
    EXPECT_EQ(pixels[i].y, i / 2);
    EXPECT_EQ(pixels[i].value, expected[i]) << "pixel " << i;
  }
}

TEST(XtcPageRender, MonoPassMatchesReaderOutput) {
  const uint8_t page[] = {0xA5, 0x3C};
  const std::vector<Draw> draws = collectPass(page, sizeof(page), 8, 2, 1, xtcpage::RenderPass::Mono);

  ASSERT_EQ(draws.size(), 8u);
  expectDraw(draws, 0, 1, 0, true);
  expectDraw(draws, 1, 3, 0, true);
  expectDraw(draws, 2, 4, 0, true);
  expectDraw(draws, 3, 6, 0, true);
  expectDraw(draws, 4, 0, 1, true);
  expectDraw(draws, 5, 1, 1, true);
  expectDraw(draws, 6, 6, 1, true);
  expectDraw(draws, 7, 7, 1, true);
}

TEST(XtcPageRender, AllGrayscalePassesMatchReaderOutput) {
  // 2x4 2-bit page containing every value 0..3.
  const uint8_t page[] = {0x30, 0xC0, 0x50, 0xA0};

  const std::vector<Draw> base = collectPass(page, sizeof(page), 2, 4, 2, xtcpage::RenderPass::GrayscaleBase);
  ASSERT_EQ(base.size(), 6u);
  expectDraw(base, 0, 0, 0, true);
  expectDraw(base, 1, 0, 1, true);
  expectDraw(base, 2, 1, 1, true);
  expectDraw(base, 3, 0, 2, true);
  expectDraw(base, 4, 1, 2, true);
  expectDraw(base, 5, 1, 3, true);

  const std::vector<Draw> lsb = collectPass(page, sizeof(page), 2, 4, 2, xtcpage::RenderPass::GrayscaleLsb);
  ASSERT_EQ(lsb.size(), 2u);
  expectDraw(lsb, 0, 1, 1, false);
  expectDraw(lsb, 1, 0, 2, false);

  const std::vector<Draw> msb = collectPass(page, sizeof(page), 2, 4, 2, xtcpage::RenderPass::GrayscaleMsb);
  ASSERT_EQ(msb.size(), 4u);
  expectDraw(msb, 0, 0, 1, false);
  expectDraw(msb, 1, 1, 1, false);
  expectDraw(msb, 2, 0, 2, false);
  expectDraw(msb, 3, 1, 2, false);

  const std::vector<Draw> cleanup = collectPass(page, sizeof(page), 2, 4, 2, xtcpage::RenderPass::GrayscaleCleanup);
  ASSERT_EQ(cleanup.size(), base.size());
  for (size_t i = 0; i < base.size(); i++) {
    EXPECT_EQ(cleanup[i].x, base[i].x);
    EXPECT_EQ(cleanup[i].y, base[i].y);
    EXPECT_EQ(cleanup[i].black, base[i].black);
  }
}

TEST(XtcPageRender, ShortBufferIsRejectedWithoutVisitingPixels) {
  uint8_t twoBit[3]{};
  size_t visits = 0;
  EXPECT_FALSE(xtcpage::forEachPixel(twoBit, sizeof(twoBit), 2, 8, 2, [&](uint16_t, uint16_t, uint8_t) { visits++; }));
  EXPECT_EQ(visits, 0u);

  uint8_t oneBit[1]{};
  visits = 0;
  EXPECT_FALSE(xtcpage::forEachPixel(oneBit, sizeof(oneBit), 8, 2, 1, [&](uint16_t, uint16_t, uint8_t) { visits++; }));
  EXPECT_EQ(visits, 0u);
}

TEST(XtcPageRender, UnknownBitDepthIsRejectedWithoutVisitingPixels) {
  uint8_t page[1]{};
  size_t visits = 0;
  EXPECT_FALSE(xtcpage::forEachPixel(page, sizeof(page), 1, 1, 3, [&](uint16_t, uint16_t, uint8_t) { visits++; }));
  EXPECT_EQ(visits, 0u);
}
