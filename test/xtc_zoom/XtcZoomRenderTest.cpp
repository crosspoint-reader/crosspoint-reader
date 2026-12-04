// Test-first contract for XTC zoom rendering (Task 3).
//
// Proposed production API:
//
//   // XtcPageRender.h
//   bool packedPixelAt(const uint8_t* page, size_t pageSize, uint16_t width, uint16_t height,
//                      uint8_t bitDepth, uint16_t x, uint16_t y, uint8_t& value);
//
//   template <typename DrawPixel>
//   bool renderViewportPass(const uint8_t* page, size_t pageSize, uint16_t width, uint16_t height,
//                           uint8_t bitDepth, const xtczoom::Viewport& viewport, RenderPass pass,
//                           DrawPixel&& drawPixel);
//
// renderViewportPass is destination-driven: it walks every destination pixel,
// maps it through xtczoom::mapPixel, reads the packed source value with
// packedPixelAt, and emits it with the same passDrawsPixel policy as the normal
// renderPass. Unmapped destination pixels are never drawn; the activity's
// existing clearScreen supplies the white background for every pass, including
// the grayscale cleanup pass. A buffer whose dimensions disagree with the
// viewport is rejected so a stale page cannot be sampled.

#include <XtcPageRender.h>
#include <XtcZoom.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <vector>

namespace {

struct SourceImage {
  uint16_t width = 0;
  uint16_t height = 0;
  uint8_t bitDepth = 1;
  std::vector<uint8_t> packed;
  std::vector<uint8_t> values;
};

struct Draw {
  uint16_t x;
  uint16_t y;
  bool black;
};

std::vector<uint8_t> packOneBit(const std::vector<uint8_t>& values, uint16_t width, uint16_t height) {
  const size_t rowBytes = (static_cast<size_t>(width) + 7) / 8;
  std::vector<uint8_t> packed(rowBytes * height, 0);
  for (uint16_t y = 0; y < height; ++y) {
    for (uint16_t x = 0; x < width; ++x) {
      if ((values[static_cast<size_t>(y) * width + x] & 1u) != 0) {
        packed[static_cast<size_t>(y) * rowBytes + x / 8] |= static_cast<uint8_t>(1u << (7u - x % 8u));
      }
    }
  }
  return packed;
}

std::vector<uint8_t> packTwoBit(const std::vector<uint8_t>& values, uint16_t width, uint16_t height) {
  const size_t columnBytes = (static_cast<size_t>(height) + 7) / 8;
  const size_t planeSize = static_cast<size_t>(width) * columnBytes;
  std::vector<uint8_t> packed(planeSize * 2, 0);
  uint8_t* plane1 = packed.data();
  uint8_t* plane2 = plane1 + planeSize;

  for (uint16_t y = 0; y < height; ++y) {
    const size_t byteInColumn = static_cast<size_t>(y) / 8;
    const uint8_t mask = static_cast<uint8_t>(1u << (7u - static_cast<unsigned>(y % 8)));
    for (uint16_t x = 0; x < width; ++x) {
      const size_t column = static_cast<size_t>(width - 1 - x);
      const size_t offset = column * columnBytes + byteInColumn;
      const uint8_t value = static_cast<uint8_t>(values[static_cast<size_t>(y) * width + x] & 0x3u);
      if ((value & 0x2u) != 0) {
        plane1[offset] |= mask;
      }
      if ((value & 0x1u) != 0) {
        plane2[offset] |= mask;
      }
    }
  }
  return packed;
}

SourceImage makeMono(uint16_t width, uint16_t height, std::vector<uint8_t> values) {
  SourceImage image;
  image.width = width;
  image.height = height;
  image.bitDepth = 1;
  image.values = std::move(values);
  image.packed = packOneBit(image.values, width, height);
  return image;
}

SourceImage makeGray(uint16_t width, uint16_t height, std::vector<uint8_t> values) {
  SourceImage image;
  image.width = width;
  image.height = height;
  image.bitDepth = 2;
  image.values = std::move(values);
  image.packed = packTwoBit(image.values, width, height);
  return image;
}

// Independent destination reference: geometry comes from the already-tested
// viewport mapper; pixel policy comes from the production pass predicate.
std::vector<Draw> expectedViewportDraws(const SourceImage& source, const xtczoom::Viewport& viewport,
                                        xtcpage::RenderPass pass) {
  std::vector<Draw> draws;
  for (int32_t y = 0; y < static_cast<int32_t>(viewport.viewportHeight); ++y) {
    for (int32_t x = 0; x < static_cast<int32_t>(viewport.viewportWidth); ++x) {
      uint16_t sourceX = 0;
      uint16_t sourceY = 0;
      if (!xtczoom::mapPixel(viewport, x, y, sourceX, sourceY)) {
        continue;
      }
      bool black = false;
      const uint8_t value = source.values[static_cast<size_t>(sourceY) * source.width + sourceX];
      if (!xtcpage::passDrawsPixel(pass, value, black)) {
        continue;
      }
      draws.push_back(
          Draw{static_cast<uint16_t>(viewport.originX + x), static_cast<uint16_t>(viewport.originY + y), black});
    }
  }
  return draws;
}

std::vector<Draw> actualViewportDraws(const SourceImage& source, const xtczoom::Viewport& viewport,
                                      xtcpage::RenderPass pass) {
  std::vector<Draw> draws;
  const bool ok = xtcpage::renderViewportPass(
      source.packed.data(), source.packed.size(), source.width, source.height, source.bitDepth, viewport, pass,
      [&](uint16_t x, uint16_t y, bool black) { draws.push_back(Draw{x, y, black}); });
  EXPECT_TRUE(ok);
  return draws;
}

void expectSameDraws(const std::vector<Draw>& actual, const std::vector<Draw>& expected) {
  ASSERT_EQ(actual.size(), expected.size());
  for (size_t i = 0; i < actual.size(); ++i) {
    EXPECT_EQ(actual[i].x, expected[i].x) << "draw " << i;
    EXPECT_EQ(actual[i].y, expected[i].y) << "draw " << i;
    EXPECT_EQ(actual[i].black, expected[i].black) << "draw " << i;
  }
}

bool containsDestination(const std::vector<Draw>& draws, uint16_t x, uint16_t y) {
  for (const Draw& draw : draws) {
    if (draw.x == x && draw.y == y) {
      return true;
    }
  }
  return false;
}

}  // namespace

TEST(XtcZoomRender, PackedPixelAtReadsBothFormats) {
  const SourceImage mono = makeMono(3, 2, {1, 0, 1, 0, 1, 0});
  for (uint16_t y = 0; y < mono.height; ++y) {
    for (uint16_t x = 0; x < mono.width; ++x) {
      uint8_t value = 0xFF;
      ASSERT_TRUE(xtcpage::packedPixelAt(mono.packed.data(), mono.packed.size(), mono.width, mono.height, mono.bitDepth,
                                         x, y, value));
      EXPECT_EQ(value, mono.values[static_cast<size_t>(y) * mono.width + x]);
    }
  }

  const SourceImage gray = makeGray(3, 3, {0, 1, 2, 3, 2, 1, 0, 3, 2});
  for (uint16_t y = 0; y < gray.height; ++y) {
    for (uint16_t x = 0; x < gray.width; ++x) {
      uint8_t value = 0xFF;
      ASSERT_TRUE(xtcpage::packedPixelAt(gray.packed.data(), gray.packed.size(), gray.width, gray.height, gray.bitDepth,
                                         x, y, value));
      EXPECT_EQ(value, gray.values[static_cast<size_t>(y) * gray.width + x]);
    }
  }
}

TEST(XtcZoomRender, PackedPixelAtRejectsInvalidRangesAndBuffers) {
  const SourceImage mono = makeMono(3, 2, {1, 0, 1, 0, 1, 0});
  uint8_t value = 0;

  EXPECT_FALSE(xtcpage::packedPixelAt(mono.packed.data(), mono.packed.size(), mono.width, mono.height, mono.bitDepth, 3,
                                      0, value));
  EXPECT_FALSE(xtcpage::packedPixelAt(mono.packed.data(), mono.packed.size(), mono.width, mono.height, mono.bitDepth, 0,
                                      2, value));
  EXPECT_FALSE(xtcpage::packedPixelAt(mono.packed.data(), 1, mono.width, mono.height, mono.bitDepth, 2, 1, value));
  EXPECT_FALSE(xtcpage::packedPixelAt(mono.packed.data(), mono.packed.size(), mono.width, mono.height, 3, 0, 0, value));
  EXPECT_FALSE(
      xtcpage::packedPixelAt(mono.packed.data(), mono.packed.size(), 0, mono.height, mono.bitDepth, 0, 0, value));
  EXPECT_FALSE(
      xtcpage::packedPixelAt(nullptr, mono.packed.size(), mono.width, mono.height, mono.bitDepth, 0, 0, value));
}

TEST(XtcZoomRender, MonoViewportPassDrawsBlackOnlyForZeroValues) {
  const SourceImage source = makeMono(2, 2, {0, 1, 0, 1});
  const xtczoom::Viewport viewport = xtczoom::center(source.width, source.height, 4, 4);

  const std::vector<Draw> actual = actualViewportDraws(source, viewport, xtcpage::RenderPass::Mono);
  expectSameDraws(actual, expectedViewportDraws(source, viewport, xtcpage::RenderPass::Mono));

  // Value 0 is black in the mono pass; value 1 stays white.
  EXPECT_EQ(actual.size(), 8u);
  for (const Draw& draw : actual) {
    EXPECT_TRUE(draw.black);
    EXPECT_LT(draw.x, 2u);
  }
}

TEST(XtcZoomRender, GrayViewportPassesKeepPolarityAndSharedGeometry) {
  const SourceImage source = makeGray(3, 3, {0, 1, 2, 3, 0, 1, 2, 3, 0});
  const xtczoom::Viewport viewport = xtczoom::center(source.width, source.height, 6, 6);

  const std::vector<Draw> base = actualViewportDraws(source, viewport, xtcpage::RenderPass::GrayscaleBase);
  const std::vector<Draw> lsb = actualViewportDraws(source, viewport, xtcpage::RenderPass::GrayscaleLsb);
  const std::vector<Draw> msb = actualViewportDraws(source, viewport, xtcpage::RenderPass::GrayscaleMsb);
  const std::vector<Draw> cleanup = actualViewportDraws(source, viewport, xtcpage::RenderPass::GrayscaleCleanup);

  expectSameDraws(base, expectedViewportDraws(source, viewport, xtcpage::RenderPass::GrayscaleBase));
  expectSameDraws(lsb, expectedViewportDraws(source, viewport, xtcpage::RenderPass::GrayscaleLsb));
  expectSameDraws(msb, expectedViewportDraws(source, viewport, xtcpage::RenderPass::GrayscaleMsb));
  expectSameDraws(cleanup, expectedViewportDraws(source, viewport, xtcpage::RenderPass::GrayscaleCleanup));
  expectSameDraws(cleanup, base);

  EXPECT_EQ(base.size(), 24u);  // six non-zero source pixels, each expanded 2x2
  EXPECT_EQ(lsb.size(), 8u);    // value 1 pixels lighten
  EXPECT_EQ(msb.size(), 16u);   // value 1 and 2 pixels lighten
  EXPECT_EQ(cleanup.size(), base.size());

  // Every pass samples the same destination geometry; lightening passes are
  // subsets of the base pass and never invent a destination pixel.
  for (const Draw& draw : lsb) {
    EXPECT_TRUE(containsDestination(base, draw.x, draw.y));
    EXPECT_FALSE(draw.black);
  }
  for (const Draw& draw : msb) {
    EXPECT_TRUE(containsDestination(base, draw.x, draw.y));
    EXPECT_FALSE(draw.black);
  }

  // Value 0 is never drawn in any grayscale pass, including cleanup.
  for (const std::vector<Draw>* draws : {&base, &lsb, &msb, &cleanup}) {
    for (const Draw& draw : *draws) {
      uint16_t sourceX = 0;
      uint16_t sourceY = 0;
      ASSERT_TRUE(xtczoom::mapPixel(viewport, draw.x, draw.y, sourceX, sourceY));
      EXPECT_NE(source.values[static_cast<size_t>(sourceY) * source.width + sourceX], 0u);
    }
  }
}

TEST(XtcZoomRender, ViewportPassLeavesBackgroundUndrawn) {
  const SourceImage source = makeGray(2, 2, {1, 2, 3, 1});
  const xtczoom::Viewport viewport = xtczoom::center(source.width, source.height, 8, 8);

  for (const xtcpage::RenderPass pass : {xtcpage::RenderPass::GrayscaleBase, xtcpage::RenderPass::GrayscaleLsb,
                                         xtcpage::RenderPass::GrayscaleMsb, xtcpage::RenderPass::GrayscaleCleanup}) {
    const std::vector<Draw> draws = actualViewportDraws(source, viewport, pass);
    expectSameDraws(draws, expectedViewportDraws(source, viewport, pass));

    // The 4x4 scaled image is centred at (2, 2); the surrounding frame is clear.
    for (const Draw& draw : draws) {
      EXPECT_GE(draw.x, 2u);
      EXPECT_LT(draw.x, 6u);
      EXPECT_GE(draw.y, 2u);
      EXPECT_LT(draw.y, 6u);
    }
  }
}

TEST(XtcZoomRender, AllZeroGrayPageLeavesEveryPassEmpty) {
  const SourceImage source = makeGray(2, 2, {0, 0, 0, 0});
  const xtczoom::Viewport viewport = xtczoom::center(source.width, source.height, 8, 8);

  for (const xtcpage::RenderPass pass : {xtcpage::RenderPass::GrayscaleBase, xtcpage::RenderPass::GrayscaleLsb,
                                         xtcpage::RenderPass::GrayscaleMsb, xtcpage::RenderPass::GrayscaleCleanup}) {
    EXPECT_TRUE(actualViewportDraws(source, viewport, pass).empty());
  }
}

TEST(XtcZoomRender, AllWhiteMonoPageLeavesMonoPassEmpty) {
  const SourceImage source = makeMono(2, 2, {1, 1, 1, 1});
  const xtczoom::Viewport viewport = xtczoom::center(source.width, source.height, 8, 8);

  EXPECT_TRUE(actualViewportDraws(source, viewport, xtcpage::RenderPass::Mono).empty());
}

TEST(XtcZoomRender, ViewportPassRejectsMismatchedGeometryAndBadBuffers) {
  const SourceImage source = makeMono(2, 2, {0, 1, 0, 1});
  const xtczoom::Viewport viewport = xtczoom::center(source.width, source.height, 4, 4);
  const auto collect = [](uint16_t, uint16_t, bool) {};

  EXPECT_FALSE(xtcpage::renderViewportPass(source.packed.data(), source.packed.size(), 3, 2, 1, viewport,
                                           xtcpage::RenderPass::Mono, collect));
  EXPECT_FALSE(
      xtcpage::renderViewportPass(source.packed.data(), 1, 2, 2, 1, viewport, xtcpage::RenderPass::Mono, collect));
  EXPECT_FALSE(xtcpage::renderViewportPass(nullptr, source.packed.size(), 2, 2, 1, viewport, xtcpage::RenderPass::Mono,
                                           collect));
  EXPECT_FALSE(xtcpage::renderViewportPass(source.packed.data(), source.packed.size(), 2, 2, 3, viewport,
                                           xtcpage::RenderPass::Mono, collect));

  const xtczoom::Viewport zeroViewport = xtczoom::center(2, 2, 0, 0);
  EXPECT_FALSE(xtcpage::renderViewportPass(source.packed.data(), source.packed.size(), 2, 2, 1, zeroViewport,
                                           xtcpage::RenderPass::Mono, collect));

  const xtczoom::Viewport zeroImage = xtczoom::center(0, 0, 4, 4);
  EXPECT_FALSE(xtcpage::renderViewportPass(source.packed.data(), source.packed.size(), 0, 0, 1, zeroImage,
                                           xtcpage::RenderPass::Mono, collect));
}

TEST(XtcZoomRender, RotationFitWidthUsesRationalSourceMappingForPackedMonoAndGray) {
  constexpr uint16_t width = 7;
  constexpr uint16_t height = 12;
  constexpr uint16_t viewportWidth = 10;
  constexpr uint16_t viewportHeight = 8;
  std::vector<uint8_t> monoValues(static_cast<size_t>(width) * height, 0);
  std::vector<uint8_t> grayValues(static_cast<size_t>(width) * height, 0);

  // Asymmetric markers distinguish all source edges and corners after
  // non-integral 10/7 fit-width sampling.
  monoValues[0] = 1;
  monoValues[width - 1] = 1;
  monoValues[static_cast<size_t>(height - 1) * width] = 1;
  monoValues.back() = 1;
  grayValues[0] = 1;
  grayValues[width - 1] = 2;
  grayValues[static_cast<size_t>(height - 1) * width] = 3;
  grayValues.back() = 1;
  for (size_t i = 0; i < grayValues.size(); ++i) {
    if (grayValues[i] == 0 && (i % 5) == 0) grayValues[i] = static_cast<uint8_t>(1 + (i % 3));
  }

  const SourceImage mono = makeMono(width, height, std::move(monoValues));
  const SourceImage gray = makeGray(width, height, std::move(grayValues));
  for (const SourceImage* source : {&mono, &gray}) {
    xtczoom::Viewport viewport = xtczoom::fitWidth(source->width, source->height, viewportWidth, viewportHeight);
    viewport.originX = 4;
    viewport.originY = 11;
    ASSERT_EQ(viewport.scaleNumerator, 10u);
    ASSERT_EQ(viewport.scaleDenominator, 7u);
    ASSERT_EQ(viewport.scaledHeight, 18u);
    ASSERT_EQ(viewport.offsetY, 0);

    const std::vector<xtcpage::RenderPass> passes =
        source->bitDepth == 1 ? std::vector<xtcpage::RenderPass>{xtcpage::RenderPass::Mono}
                              : std::vector<xtcpage::RenderPass>{
                                    xtcpage::RenderPass::GrayscaleBase, xtcpage::RenderPass::GrayscaleLsb,
                                    xtcpage::RenderPass::GrayscaleMsb, xtcpage::RenderPass::GrayscaleCleanup};
    for (const xtcpage::RenderPass pass : passes) {
      const std::vector<Draw> actual = actualViewportDraws(*source, viewport, pass);
      expectSameDraws(actual, expectedViewportDraws(*source, viewport, pass));
      for (const Draw& draw : actual) {
        uint16_t sourceX = 0;
        uint16_t sourceY = 0;
        ASSERT_TRUE(
            xtczoom::mapPixel(viewport, draw.x - viewport.originX, draw.y - viewport.originY, sourceX, sourceY));
        uint8_t packedValue = 0xFF;
        ASSERT_TRUE(xtcpage::packedPixelAt(source->packed.data(), source->packed.size(), source->width, source->height,
                                           source->bitDepth, sourceX, sourceY, packedValue));
        EXPECT_EQ(packedValue, source->values[static_cast<size_t>(sourceY) * source->width + sourceX]);
      }
    }

    // Changing the renderer-space origin moves destination pixels without
    // changing their source samples.
    const auto beforeOriginChange = actualViewportDraws(*source, viewport, passes.front());
    viewport.originX = 19;
    viewport.originY = 3;
    const auto afterOriginChange = actualViewportDraws(*source, viewport, passes.front());
    ASSERT_EQ(afterOriginChange.size(), beforeOriginChange.size());
    for (size_t i = 0; i < afterOriginChange.size(); ++i) {
      EXPECT_EQ(afterOriginChange[i].x, beforeOriginChange[i].x + 15);
      EXPECT_EQ(afterOriginChange[i].y, beforeOriginChange[i].y - 8);
      EXPECT_EQ(afterOriginChange[i].black, beforeOriginChange[i].black);
    }

    if (source->bitDepth == 1) {
      viewport.offsetY = static_cast<int64_t>(viewport.scaledHeight) - viewport.viewportHeight;
      const std::vector<Draw> bottom = actualViewportDraws(*source, viewport, xtcpage::RenderPass::Mono);
      expectSameDraws(bottom, expectedViewportDraws(*source, viewport, xtcpage::RenderPass::Mono));
    }
  }
}

// The zoom path must not alter the ordinary renderPass behaviour.
TEST(XtcZoomRender, NormalRenderPassOutputIsUnchanged) {
  const uint8_t monoPage[] = {0xA5, 0x3C};
  std::vector<Draw> normalMono;
  ASSERT_TRUE(
      xtcpage::renderPass(monoPage, sizeof(monoPage), 8, 2, 1, xtcpage::RenderPass::Mono,
                          [&](uint16_t x, uint16_t y, bool black) { normalMono.push_back(Draw{x, y, black}); }));

  std::vector<Draw> expectedMono;
  ASSERT_TRUE(xtcpage::forEachPixel(monoPage, sizeof(monoPage), 8, 2, 1, [&](uint16_t x, uint16_t y, uint8_t value) {
    bool black = false;
    if (xtcpage::passDrawsPixel(xtcpage::RenderPass::Mono, value, black)) {
      expectedMono.push_back(Draw{x, y, black});
    }
  }));
  expectSameDraws(normalMono, expectedMono);

  const uint8_t grayPage[] = {0x30, 0xC0, 0x50, 0xA0};
  for (const xtcpage::RenderPass pass : {xtcpage::RenderPass::GrayscaleBase, xtcpage::RenderPass::GrayscaleLsb,
                                         xtcpage::RenderPass::GrayscaleMsb, xtcpage::RenderPass::GrayscaleCleanup}) {
    std::vector<Draw> actual;
    ASSERT_TRUE(xtcpage::renderPass(grayPage, sizeof(grayPage), 2, 4, 2, pass,
                                    [&](uint16_t x, uint16_t y, bool black) { actual.push_back(Draw{x, y, black}); }));

    std::vector<Draw> expected;
    ASSERT_TRUE(xtcpage::forEachPixel(grayPage, sizeof(grayPage), 2, 4, 2, [&](uint16_t x, uint16_t y, uint8_t value) {
      bool black = false;
      if (xtcpage::passDrawsPixel(pass, value, black)) {
        expected.push_back(Draw{x, y, black});
      }
    }));
    expectSameDraws(actual, expected);
  }
}
