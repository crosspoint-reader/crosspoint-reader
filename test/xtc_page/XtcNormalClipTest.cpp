// Normal (non-zoomed) XTC pages can be larger than the panel in mixed-size
// books. The normal pass must clip destination coordinates to the screen while
// keeping the page's declared width/height as the packed source stride.
//
// Production seam in XtcPageRender.h:
//
//   template <typename DrawPixel>
//   bool renderPass(const uint8_t* page, size_t pageSize, uint16_t width, uint16_t height,
//                   uint8_t bitDepth, RenderPass pass, uint16_t clipWidth, uint16_t clipHeight,
//                   DrawPixel&& drawPixel);
//
// The existing renderPass overload stays unchanged. Clipping only limits the
// destination x/y handed to drawPixel; source decoding still uses width/height
// so pixels are not re-strided or re-positioned.
//
// Bounded traversal seam expected in XtcPageRender.h:
//
//   template <typename Visitor>
//   bool forEachPixel(const uint8_t* page, size_t pageSize, uint16_t width, uint16_t height,
//                     uint8_t bitDepth, uint16_t clipWidth, uint16_t clipHeight, Visitor&& visitor);
//
// It must visit only x < clipWidth and y < clipHeight, while decoding with the
// full declared width/height so an oversized page cannot stall the CPU walking
// rows that will never be drawn.
#include <XtcPageRender.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <iterator>
#include <utility>
#include <vector>

namespace {

struct Pixel {
  uint16_t x;
  uint16_t y;
};

struct Draw {
  uint16_t x;
  uint16_t y;
  bool black;
};

std::vector<uint8_t> packMonoBlackPixels(uint16_t width, uint16_t height, const std::vector<Pixel>& blackPixels) {
  const size_t rowBytes = (static_cast<size_t>(width) + 7) / 8;
  std::vector<uint8_t> page(rowBytes * height, 0xFF);  // 1 is white in 1-bit XTC.
  for (const Pixel& pixel : blackPixels) {
    const size_t offset = static_cast<size_t>(pixel.y) * rowBytes + pixel.x / 8;
    page[offset] &= static_cast<uint8_t>(~(1u << (7u - pixel.x % 8u)));
  }
  return page;
}

// 2-bit values are two column-major planes (columns right-to-left). Value 1 is
// black in the grayscale base and cleanup passes.
std::vector<uint8_t> packGrayscaleOnePixels(uint16_t width, uint16_t height, const std::vector<Pixel>& onePixels) {
  const size_t columnBytes = (static_cast<size_t>(height) + 7) / 8;
  const size_t planeSize = static_cast<size_t>(width) * columnBytes;
  std::vector<uint8_t> page(planeSize * 2, 0);
  uint8_t* lsbPlane = page.data() + planeSize;

  for (const Pixel& pixel : onePixels) {
    const size_t column = static_cast<size_t>(width - 1 - pixel.x);
    const size_t offset = column * columnBytes + pixel.y / 8;
    lsbPlane[offset] |= static_cast<uint8_t>(1u << (7u - pixel.y % 8u));
  }
  return page;
}

void expectDraw(const std::vector<Draw>& draws, size_t index, uint16_t x, uint16_t y, bool black) {
  ASSERT_LT(index, draws.size());
  EXPECT_EQ(draws[index].x, x) << "draw " << index;
  EXPECT_EQ(draws[index].y, y) << "draw " << index;
  EXPECT_EQ(draws[index].black, black) << "draw " << index;
}

void expectNoDrawOutside(const std::vector<Draw>& draws, uint16_t width, uint16_t height) {
  for (const Draw& draw : draws) {
    EXPECT_LT(draw.x, width);
    EXPECT_LT(draw.y, height);
  }
}

}  // namespace

TEST(XtcNormalClip, OversizedMonoPageClipsToScreenAndKeepsStride) {
  constexpr uint16_t kPageWidth = 600;
  constexpr uint16_t kPageHeight = 900;
  constexpr uint16_t kScreenWidth = 528;
  constexpr uint16_t kScreenHeight = 792;

  // Four visible corners plus three pixels outside the screen. The outside
  // pixels prove clipping; the visible corners prove the source stride and
  // origin placement were not changed to fit the page.
  const std::vector<Pixel> blackPixels = {{0, 0}, {527, 0}, {0, 791}, {527, 791}, {528, 0}, {0, 792}, {599, 899}};
  const std::vector<uint8_t> page = packMonoBlackPixels(kPageWidth, kPageHeight, blackPixels);

  std::vector<Draw> draws;
  const bool ok = xtcpage::renderPass(page.data(), page.size(), kPageWidth, kPageHeight, 1, xtcpage::RenderPass::Mono,
                                      kScreenWidth, kScreenHeight,
                                      [&](uint16_t x, uint16_t y, bool black) { draws.push_back(Draw{x, y, black}); });

  ASSERT_TRUE(ok);
  ASSERT_EQ(draws.size(), 4u);
  expectDraw(draws, 0, 0, 0, true);
  expectDraw(draws, 1, 527, 0, true);
  expectDraw(draws, 2, 0, 791, true);
  expectDraw(draws, 3, 527, 791, true);
  expectNoDrawOutside(draws, kScreenWidth, kScreenHeight);
}

TEST(XtcNormalClip, OversizedGrayscalePassesClipToScreenAndKeepStride) {
  constexpr uint16_t kPageWidth = 600;
  constexpr uint16_t kPageHeight = 900;
  constexpr uint16_t kScreenWidth = 528;
  constexpr uint16_t kScreenHeight = 792;

  const std::vector<Pixel> onePixels = {{0, 0}, {527, 0}, {0, 791}, {527, 791}, {528, 0}, {0, 792}, {599, 899}};
  const std::vector<uint8_t> page = packGrayscaleOnePixels(kPageWidth, kPageHeight, onePixels);

  for (const xtcpage::RenderPass pass : {xtcpage::RenderPass::GrayscaleBase, xtcpage::RenderPass::GrayscaleCleanup}) {
    std::vector<Draw> draws;
    const bool ok =
        xtcpage::renderPass(page.data(), page.size(), kPageWidth, kPageHeight, 2, pass, kScreenWidth, kScreenHeight,
                            [&](uint16_t x, uint16_t y, bool black) { draws.push_back(Draw{x, y, black}); });

    ASSERT_TRUE(ok);
    ASSERT_EQ(draws.size(), 4u) << "pass " << static_cast<int>(pass);
    expectDraw(draws, 0, 0, 0, true);
    expectDraw(draws, 1, 527, 0, true);
    expectDraw(draws, 2, 0, 791, true);
    expectDraw(draws, 3, 527, 791, true);
    expectNoDrawOutside(draws, kScreenWidth, kScreenHeight);
  }
}

TEST(XtcNormalClip, OversizedTraversalVisitsOnlyClippedPixelsBothBitDepths) {
  constexpr uint16_t kPageWidth = 600;
  constexpr uint16_t kPageHeight = 900;
  constexpr uint16_t kScreenWidth = 528;
  constexpr uint16_t kScreenHeight = 792;
  constexpr size_t kVisiblePixels = static_cast<size_t>(kScreenWidth) * kScreenHeight;

  const std::vector<Pixel> markedPixels = {{0, 0}, {527, 0}, {0, 791}, {527, 791}, {528, 0}, {0, 792}, {599, 899}};
  const Pixel visibleCorners[] = {{0, 0}, {527, 0}, {0, 791}, {527, 791}};

  for (const uint8_t bitDepth : {1, 2}) {
    const std::vector<uint8_t> page = bitDepth == 1 ? packMonoBlackPixels(kPageWidth, kPageHeight, markedPixels)
                                                    : packGrayscaleOnePixels(kPageWidth, kPageHeight, markedPixels);
    const uint8_t expectedCornerValue = bitDepth == 1 ? 0 : 1;

    size_t visits = 0;
    bool inBounds = true;
    bool cornerValuesCorrect = true;
    uint8_t seenCorners = 0;
    const bool ok = xtcpage::forEachPixel(page.data(), page.size(), kPageWidth, kPageHeight, bitDepth, kScreenWidth,
                                          kScreenHeight, [&](uint16_t x, uint16_t y, uint8_t value) {
                                            ++visits;
                                            if (x >= kScreenWidth || y >= kScreenHeight) {
                                              inBounds = false;
                                            }
                                            for (size_t i = 0; i < std::size(visibleCorners); ++i) {
                                              if (x == visibleCorners[i].x && y == visibleCorners[i].y) {
                                                seenCorners |= static_cast<uint8_t>(1u << i);
                                                if (value != expectedCornerValue) {
                                                  cornerValuesCorrect = false;
                                                }
                                              }
                                            }
                                          });

    ASSERT_TRUE(ok) << "bitDepth " << static_cast<int>(bitDepth);
    EXPECT_TRUE(inBounds) << "bitDepth " << static_cast<int>(bitDepth);
    EXPECT_EQ(visits, kVisiblePixels) << "bitDepth " << static_cast<int>(bitDepth);
    EXPECT_EQ(seenCorners, 0x0Fu) << "bitDepth " << static_cast<int>(bitDepth);
    EXPECT_TRUE(cornerValuesCorrect) << "bitDepth " << static_cast<int>(bitDepth);
  }
}

TEST(XtcNormalClip, SmallerPageKeepsItsOriginPlacement) {
  constexpr uint16_t kPageWidth = 100;
  constexpr uint16_t kPageHeight = 50;
  constexpr uint16_t kScreenWidth = 528;
  constexpr uint16_t kScreenHeight = 792;

  const std::vector<uint8_t> page = packMonoBlackPixels(kPageWidth, kPageHeight, {{0, 0}, {99, 49}});

  std::vector<Draw> draws;
  const bool ok = xtcpage::renderPass(page.data(), page.size(), kPageWidth, kPageHeight, 1, xtcpage::RenderPass::Mono,
                                      kScreenWidth, kScreenHeight,
                                      [&](uint16_t x, uint16_t y, bool black) { draws.push_back(Draw{x, y, black}); });

  ASSERT_TRUE(ok);
  ASSERT_EQ(draws.size(), 2u);
  expectDraw(draws, 0, 0, 0, true);
  expectDraw(draws, 1, 99, 49, true);
  expectNoDrawOutside(draws, kScreenWidth, kScreenHeight);
}

// A mixed-size book must not keep the first page's dimensions for later pages.
// Render an oversized page and then a smaller one through the same normal path.
TEST(XtcNormalClip, MixedSizeSequenceUsesEachPageGeometry) {
  constexpr uint16_t kScreenWidth = 528;
  constexpr uint16_t kScreenHeight = 792;

  const std::vector<uint8_t> oversized = packMonoBlackPixels(600, 900, {{0, 0}, {527, 791}, {528, 0}, {0, 792}});
  std::vector<Draw> oversizedDraws;
  ASSERT_TRUE(xtcpage::renderPass(
      oversized.data(), oversized.size(), 600, 900, 1, xtcpage::RenderPass::Mono, kScreenWidth, kScreenHeight,
      [&](uint16_t x, uint16_t y, bool black) { oversizedDraws.push_back(Draw{x, y, black}); }));
  ASSERT_EQ(oversizedDraws.size(), 2u);
  expectDraw(oversizedDraws, 0, 0, 0, true);
  expectDraw(oversizedDraws, 1, 527, 791, true);
  expectNoDrawOutside(oversizedDraws, kScreenWidth, kScreenHeight);

  const std::vector<uint8_t> smaller = packMonoBlackPixels(100, 50, {{0, 0}, {99, 49}});
  std::vector<Draw> smallerDraws;
  ASSERT_TRUE(xtcpage::renderPass(
      smaller.data(), smaller.size(), 100, 50, 1, xtcpage::RenderPass::Mono, kScreenWidth, kScreenHeight,
      [&](uint16_t x, uint16_t y, bool black) { smallerDraws.push_back(Draw{x, y, black}); }));
  ASSERT_EQ(smallerDraws.size(), 2u);
  expectDraw(smallerDraws, 0, 0, 0, true);
  expectDraw(smallerDraws, 1, 99, 49, true);
  expectNoDrawOutside(smallerDraws, kScreenWidth, kScreenHeight);
}
