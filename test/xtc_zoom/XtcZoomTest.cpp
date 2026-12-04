#include <XtcZoom.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <vector>

namespace {

// Fixtures use the packed layouts consumed by the reader: 1-bit rows are
// MSB-first; 2-bit pages are two column-major planes, columns right-to-left.
struct SourceImage {
  uint16_t width = 0;
  uint16_t height = 0;
  uint8_t bitDepth = 1;
  std::vector<uint8_t> packed;
  std::vector<uint8_t> values;
};

struct ScaledImage {
  int32_t width = 0;
  int32_t height = 0;
  std::vector<uint8_t> values;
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

std::vector<uint8_t> unpackOneBit(const std::vector<uint8_t>& packed, uint16_t width, uint16_t height) {
  const size_t rowBytes = (static_cast<size_t>(width) + 7) / 8;
  std::vector<uint8_t> values(static_cast<size_t>(width) * height, 0);
  for (uint16_t y = 0; y < height; ++y) {
    for (uint16_t x = 0; x < width; ++x) {
      values[static_cast<size_t>(y) * width + x] =
          static_cast<uint8_t>((packed[static_cast<size_t>(y) * rowBytes + x / 8] >> (7u - x % 8u)) & 1u);
    }
  }
  return values;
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

std::vector<uint8_t> unpackTwoBit(const std::vector<uint8_t>& packed, uint16_t width, uint16_t height) {
  const size_t columnBytes = (static_cast<size_t>(height) + 7) / 8;
  const size_t planeSize = static_cast<size_t>(width) * columnBytes;
  const uint8_t* plane1 = packed.data();
  const uint8_t* plane2 = plane1 + planeSize;
  std::vector<uint8_t> values(static_cast<size_t>(width) * height, 0);

  for (uint16_t y = 0; y < height; ++y) {
    const size_t byteInColumn = static_cast<size_t>(y) / 8;
    const unsigned bitInByte = 7u - static_cast<unsigned>(y % 8);
    for (uint16_t x = 0; x < width; ++x) {
      const size_t column = static_cast<size_t>(width - 1 - x);
      const size_t offset = column * columnBytes + byteInColumn;
      const uint8_t high = static_cast<uint8_t>((plane1[offset] >> bitInByte) & 1u);
      const uint8_t low = static_cast<uint8_t>((plane2[offset] >> bitInByte) & 1u);
      values[static_cast<size_t>(y) * width + x] = static_cast<uint8_t>((high << 1) | low);
    }
  }
  return values;
}

uint8_t packedValueAt(const SourceImage& source, uint16_t x, uint16_t y) {
  if (source.bitDepth == 2) {
    const size_t columnBytes = (static_cast<size_t>(source.height) + 7) / 8;
    const size_t planeSize = static_cast<size_t>(source.width) * columnBytes;
    const size_t column = static_cast<size_t>(source.width - 1 - x);
    const size_t offset = column * columnBytes + static_cast<size_t>(y) / 8;
    const unsigned bitInByte = 7u - static_cast<unsigned>(y % 8);
    const uint8_t high = static_cast<uint8_t>((source.packed[offset] >> bitInByte) & 1u);
    const uint8_t low = static_cast<uint8_t>((source.packed[planeSize + offset] >> bitInByte) & 1u);
    return static_cast<uint8_t>((high << 1) | low);
  }

  const size_t rowBytes = (static_cast<size_t>(source.width) + 7) / 8;
  return static_cast<uint8_t>((source.packed[static_cast<size_t>(y) * rowBytes + x / 8] >> (7u - x % 8u)) & 1u);
}

SourceImage makeMonoCheckerboard(uint16_t width, uint16_t height) {
  SourceImage image;
  image.width = width;
  image.height = height;
  image.bitDepth = 1;
  image.values.resize(static_cast<size_t>(width) * height);
  for (uint16_t y = 0; y < height; ++y) {
    for (uint16_t x = 0; x < width; ++x) {
      image.values[static_cast<size_t>(y) * width + x] = static_cast<uint8_t>((x + y) & 1u);
    }
  }
  image.packed = packOneBit(image.values, width, height);
  return image;
}

SourceImage makeGrayFourRamp(uint16_t width, uint16_t height) {
  SourceImage image;
  image.width = width;
  image.height = height;
  image.bitDepth = 2;
  image.values.resize(static_cast<size_t>(width) * height);
  for (uint16_t y = 0; y < height; ++y) {
    for (uint16_t x = 0; x < width; ++x) {
      image.values[static_cast<size_t>(y) * width + x] =
          static_cast<uint8_t>((static_cast<unsigned>(x) + static_cast<unsigned>(y)) % 4u);
    }
  }
  image.packed = packTwoBit(image.values, width, height);
  return image;
}

// Expands every source pixel into its 2x2 block. The mapping test compares
// against this raster, so it does not reuse the mapping arithmetic.
ScaledImage scaleNearest(const SourceImage& source) {
  ScaledImage scaled;
  scaled.width = 2 * static_cast<int32_t>(source.width);
  scaled.height = 2 * static_cast<int32_t>(source.height);
  scaled.values.resize(static_cast<size_t>(scaled.width) * static_cast<size_t>(scaled.height));

  for (int32_t y = 0; y < static_cast<int32_t>(source.height); ++y) {
    for (int32_t x = 0; x < static_cast<int32_t>(source.width); ++x) {
      const uint8_t value = source.values[static_cast<size_t>(y) * source.width + static_cast<size_t>(x)];
      for (int32_t dy = 0; dy < 2; ++dy) {
        for (int32_t dx = 0; dx < 2; ++dx) {
          const size_t scaledX = static_cast<size_t>(2 * x + dx);
          const size_t scaledY = static_cast<size_t>(2 * y + dy);
          scaled.values[scaledY * static_cast<size_t>(scaled.width) + scaledX] = value;
        }
      }
    }
  }
  return scaled;
}

void expectOffsets(const xtczoom::Viewport& viewport, int64_t offsetX, int64_t offsetY) {
  EXPECT_EQ(viewport.offsetX, offsetX);
  EXPECT_EQ(viewport.offsetY, offsetY);
}

void expectViewportMatchesReference(const SourceImage& source, const ScaledImage& scaled,
                                    const xtczoom::Viewport& viewport) {
  ASSERT_EQ(viewport.imageWidth, source.width);
  ASSERT_EQ(viewport.imageHeight, source.height);
  ASSERT_EQ(scaled.width, 2 * static_cast<int32_t>(viewport.imageWidth));
  ASSERT_EQ(scaled.height, 2 * static_cast<int32_t>(viewport.imageHeight));

  for (int32_t destY = 0; destY < static_cast<int32_t>(viewport.viewportHeight); ++destY) {
    for (int32_t destX = 0; destX < static_cast<int32_t>(viewport.viewportWidth); ++destX) {
      const int64_t scaledX = viewport.offsetX + destX;
      const int64_t scaledY = viewport.offsetY + destY;
      const bool inImage = scaledX >= 0 && scaledY >= 0 && scaledX < scaled.width && scaledY < scaled.height;

      uint16_t sourceX = 0;
      uint16_t sourceY = 0;
      const bool mapped = xtczoom::mapPixel(viewport, destX, destY, sourceX, sourceY);
      ASSERT_EQ(mapped, inImage) << "destination (" << destX << ", " << destY << "), offset (" << viewport.offsetX
                                 << ", " << viewport.offsetY << ")";

      if (!mapped) {
        continue;
      }

      ASSERT_LT(sourceX, viewport.imageWidth);
      ASSERT_LT(sourceY, viewport.imageHeight);
      const uint8_t actual = packedValueAt(source, sourceX, sourceY);
      const uint8_t expected = scaled.values[static_cast<size_t>(scaledY) * scaled.width + scaledX];
      EXPECT_EQ(actual, expected) << "destination (" << destX << ", " << destY << "), source (" << sourceX << ", "
                                  << sourceY << ")";
      EXPECT_EQ(static_cast<int32_t>(sourceX), scaledX / 2) << "destination (" << destX << ", " << destY << ")";
      EXPECT_EQ(static_cast<int32_t>(sourceY), scaledY / 2) << "destination (" << destX << ", " << destY << ")";
    }
  }
}

void expectAllPanStatesMatch(const SourceImage& source, uint16_t viewportWidth, uint16_t viewportHeight) {
  const ScaledImage scaled = scaleNearest(source);

  xtczoom::Viewport viewport = xtczoom::center(source.width, source.height, viewportWidth, viewportHeight);
  expectViewportMatchesReference(source, scaled, viewport);

  for (const xtczoom::PanDirection direction : {xtczoom::PanDirection::Left, xtczoom::PanDirection::Right,
                                                xtczoom::PanDirection::Up, xtczoom::PanDirection::Down}) {
    xtczoom::Viewport panned = viewport;
    for (int step = 0; step < 8; ++step) {
      if (!xtczoom::pan(panned, direction)) {
        break;
      }
      expectViewportMatchesReference(source, scaled, panned);
    }
  }
}

// Every destination corner and the viewport centre that can show image data
// must resolve to a source pixel inside the declared image.
void expectBoundedMapping(const xtczoom::Viewport& viewport) {
  const int32_t xs[] = {0, static_cast<int32_t>(viewport.viewportWidth) - 1};
  const int32_t ys[] = {0, static_cast<int32_t>(viewport.viewportHeight) - 1};
  for (const int32_t x : xs) {
    for (const int32_t y : ys) {
      uint16_t sourceX = 0;
      uint16_t sourceY = 0;
      if (xtczoom::mapPixel(viewport, x, y, sourceX, sourceY)) {
        EXPECT_LT(sourceX, viewport.imageWidth);
        EXPECT_LT(sourceY, viewport.imageHeight);
      }
    }
  }

  if (viewport.imageWidth != 0 && viewport.imageHeight != 0 && viewport.viewportWidth != 0 &&
      viewport.viewportHeight != 0) {
    uint16_t sourceX = 0;
    uint16_t sourceY = 0;
    EXPECT_TRUE(xtczoom::mapPixel(viewport, viewport.viewportWidth / 2, viewport.viewportHeight / 2, sourceX, sourceY));
  }

  uint16_t sourceX = 0;
  uint16_t sourceY = 0;
  EXPECT_FALSE(xtczoom::mapPixel(viewport, -1, 0, sourceX, sourceY));
  EXPECT_FALSE(xtczoom::mapPixel(viewport, static_cast<int32_t>(viewport.viewportWidth), 0, sourceX, sourceY));
  EXPECT_FALSE(xtczoom::mapPixel(viewport, 0, -1, sourceX, sourceY));
  EXPECT_FALSE(xtczoom::mapPixel(viewport, 0, static_cast<int32_t>(viewport.viewportHeight), sourceX, sourceY));
}

struct CenterCase {
  uint16_t imageWidth;
  uint16_t imageHeight;
  uint16_t viewportWidth;
  uint16_t viewportHeight;
  int32_t expectedX;
  int32_t expectedY;
  const char* name;
};

}  // namespace

TEST(XtcZoomGeometry, EveryCornerWrapsInAllFourDirections) {
  const int32_t xs[] = {0, 264, 528};
  const int32_t ys[] = {0, 396, 792};
  struct DirectionCase {
    xtczoom::PanDirection direction;
    xtczoom::PanDirection reverse;
  };
  const DirectionCase cases[] = {
      {xtczoom::PanDirection::Right, xtczoom::PanDirection::Left},
      {xtczoom::PanDirection::Left, xtczoom::PanDirection::Right},
      {xtczoom::PanDirection::Down, xtczoom::PanDirection::Up},
      {xtczoom::PanDirection::Up, xtczoom::PanDirection::Down},
  };
  for (const auto& test : cases) {
    for (unsigned index = 0; index < 9; ++index) {
      SCOPED_TRACE(static_cast<int>(test.direction));
      SCOPED_TRACE(index);
      auto viewport = xtczoom::topLeft(528, 792, 528, 792);
      viewport.offsetX = xs[index % 3];
      viewport.offsetY = ys[index / 3];
      viewport.originX = 3;
      viewport.originY = 17;
      ASSERT_TRUE(xtczoom::pan(viewport, test.direction));
      EXPECT_EQ(viewport.originX, 3);
      EXPECT_EQ(viewport.originY, 17);
      expectBoundedMapping(viewport);
      ASSERT_TRUE(xtczoom::pan(viewport, test.reverse));
      expectOffsets(viewport, xs[index % 3], ys[index / 3]);
      for (int step = 0; step < 9; ++step) {
        ASSERT_TRUE(xtczoom::pan(viewport, test.direction));
        expectBoundedMapping(viewport);
      }
      expectOffsets(viewport, xs[index % 3], ys[index / 3]);
    }
  }
}

TEST(XtcZoomGeometry, CenterTableMatchesScaleTwoAndSignedOffsets) {
  const CenterCase cases[] = {
      {528, 792, 528, 792, 264, 396, "same-size portrait page"},
      {528, 792, 400, 300, 328, 642, "smaller viewport"},
      {100, 50, 528, 792, -164, -346, "both scaled axes smaller than viewport"},
      {100, 792, 528, 792, -164, 396, "one scaled axis smaller than viewport"},
      {5, 3, 6, 4, 2, 1, "odd source and viewport"},
      {13, 9, 10, 10, 8, 4, "odd source dimensions"},
      {2, 2, 7, 7, -1, -1, "negative odd difference truncates toward zero"},
      {65535, 65535, 528, 792, 65271, 65139, "widest source dimensions"},
      {0, 0, 0, 0, 0, 0, "all dimensions zero"},
  };

  for (const CenterCase& testCase : cases) {
    SCOPED_TRACE(testCase.name);
    const xtczoom::Viewport viewport =
        xtczoom::center(testCase.imageWidth, testCase.imageHeight, testCase.viewportWidth, testCase.viewportHeight);
    EXPECT_EQ(viewport.imageWidth, testCase.imageWidth);
    EXPECT_EQ(viewport.imageHeight, testCase.imageHeight);
    EXPECT_EQ(viewport.viewportWidth, testCase.viewportWidth);
    EXPECT_EQ(viewport.viewportHeight, testCase.viewportHeight);
    expectOffsets(viewport, testCase.expectedX, testCase.expectedY);
  }
}

TEST(XtcZoomGeometry, RepeatedNavigationCyclesThroughCorners) {
  for (const xtczoom::PanDirection direction : {xtczoom::PanDirection::Left, xtczoom::PanDirection::Right,
                                                xtczoom::PanDirection::Up, xtczoom::PanDirection::Down}) {
    xtczoom::Viewport viewport = xtczoom::topLeft(528, 792, 528, 792);
    for (int step = 0; step < 72; ++step) {
      ASSERT_TRUE(xtczoom::pan(viewport, direction));
      expectBoundedMapping(viewport);
    }
    expectOffsets(viewport, 0, 0);
  }
}

TEST(XtcZoomGeometry, SmallerScaledAxesCenterAndDoNotPan) {
  xtczoom::Viewport both = xtczoom::center(100, 50, 528, 792);
  expectOffsets(both, -164, -346);

  for (const xtczoom::PanDirection direction : {xtczoom::PanDirection::Left, xtczoom::PanDirection::Right,
                                                xtczoom::PanDirection::Up, xtczoom::PanDirection::Down}) {
    EXPECT_FALSE(xtczoom::pan(both, direction));
    expectOffsets(both, -164, -346);
  }

  uint16_t sourceX = 0;
  uint16_t sourceY = 0;
  EXPECT_FALSE(xtczoom::mapPixel(both, 0, 0, sourceX, sourceY));
  ASSERT_TRUE(xtczoom::mapPixel(both, 164, 346, sourceX, sourceY));
  EXPECT_EQ(sourceX, 0);
  EXPECT_EQ(sourceY, 0);
  ASSERT_TRUE(xtczoom::mapPixel(both, 264, 396, sourceX, sourceY));
  EXPECT_EQ(sourceX, 50);
  EXPECT_EQ(sourceY, 25);

  for (const auto direction : {xtczoom::PanDirection::Left, xtczoom::PanDirection::Right, xtczoom::PanDirection::Up,
                               xtczoom::PanDirection::Down}) {
    auto oneAxis = xtczoom::topLeft(100, 792, 528, 792);
    ASSERT_TRUE(xtczoom::pan(oneAxis, direction));
    const bool forward = direction == xtczoom::PanDirection::Right || direction == xtczoom::PanDirection::Down;
    expectOffsets(oneAxis, -164, forward ? 396 : 792);
    ASSERT_TRUE(xtczoom::pan(oneAxis, direction));
    expectOffsets(oneAxis, -164, forward ? 792 : 396);
  }

  // A scaled axis exactly matching the viewport has no scroll range.
  xtczoom::Viewport exact = xtczoom::center(264, 396, 528, 792);
  expectOffsets(exact, 0, 0);
  for (const xtczoom::PanDirection direction : {xtczoom::PanDirection::Left, xtczoom::PanDirection::Right,
                                                xtczoom::PanDirection::Up, xtczoom::PanDirection::Down}) {
    EXPECT_FALSE(xtczoom::pan(exact, direction));
    expectOffsets(exact, 0, 0);
  }
}

TEST(XtcZoomGeometry, OnePixelViewportAdvancesWithoutSkippingPixels) {
  {
    xtczoom::Viewport viewport = xtczoom::topLeft(10, 10, 1, 1);
    expectOffsets(viewport, 0, 0);

    ASSERT_TRUE(xtczoom::pan(viewport, xtczoom::PanDirection::Right));
    EXPECT_EQ(viewport.offsetX, 1);
    EXPECT_EQ(viewport.offsetY, 0);
    ASSERT_TRUE(xtczoom::pan(viewport, xtczoom::PanDirection::Right));
    expectOffsets(viewport, 2, 0);

    ASSERT_TRUE(xtczoom::pan(viewport, xtczoom::PanDirection::Left));
    expectOffsets(viewport, 1, 0);
    ASSERT_TRUE(xtczoom::pan(viewport, xtczoom::PanDirection::Left));
    expectOffsets(viewport, 0, 0);
  }

  {
    xtczoom::Viewport viewport = xtczoom::topLeft(10, 10, 1, 1);
    ASSERT_TRUE(xtczoom::pan(viewport, xtczoom::PanDirection::Down));
    EXPECT_EQ(viewport.offsetY, 1);
    EXPECT_EQ(viewport.offsetX, 0);
    ASSERT_TRUE(xtczoom::pan(viewport, xtczoom::PanDirection::Down));
    expectOffsets(viewport, 0, 2);

    ASSERT_TRUE(xtczoom::pan(viewport, xtczoom::PanDirection::Up));
    expectOffsets(viewport, 0, 1);
    ASSERT_TRUE(xtczoom::pan(viewport, xtczoom::PanDirection::Up));
    expectOffsets(viewport, 0, 0);
  }
}

TEST(XtcZoomGeometry, OddDimensionsWrapAtExactImageEdges) {
  auto viewport = xtczoom::topLeft(5, 3, 6, 4);
  const int32_t xs[] = {3, 4, 0, 3, 4, 0};
  const int32_t ys[] = {0, 0, 2, 2, 2, 0};
  for (unsigned step = 0; step < 6; ++step) {
    ASSERT_TRUE(xtczoom::pan(viewport, xtczoom::PanDirection::Right));
    expectOffsets(viewport, xs[step], ys[step]);
    expectBoundedMapping(viewport);
  }
  auto oddViewport = xtczoom::topLeft(10, 10, 7, 7);
  ASSERT_TRUE(xtczoom::pan(oddViewport, xtczoom::PanDirection::Right));
  expectOffsets(oddViewport, 4, 0);
  ASSERT_TRUE(xtczoom::pan(oddViewport, xtczoom::PanDirection::Right));
  expectOffsets(oddViewport, 8, 0);
  ASSERT_TRUE(xtczoom::pan(oddViewport, xtczoom::PanDirection::Right));
  expectOffsets(oddViewport, 12, 0);
  ASSERT_TRUE(xtczoom::pan(oddViewport, xtczoom::PanDirection::Right));
  expectOffsets(oddViewport, 13, 0);
  ASSERT_TRUE(xtczoom::pan(oddViewport, xtczoom::PanDirection::Down));
  expectOffsets(oddViewport, 13, 4);
  ASSERT_TRUE(xtczoom::pan(oddViewport, xtczoom::PanDirection::Down));
  expectOffsets(oddViewport, 13, 8);
  ASSERT_TRUE(xtczoom::pan(oddViewport, xtczoom::PanDirection::Down));
  expectOffsets(oddViewport, 13, 12);
  ASSERT_TRUE(xtczoom::pan(oddViewport, xtczoom::PanDirection::Down));
  expectOffsets(oddViewport, 13, 13);
  expectBoundedMapping(oddViewport);
}

TEST(XtcZoomGeometry, HalfScreenZoomVisitsThreeByThreeGrid) {
  auto viewport = xtczoom::topLeft(528, 792, 528, 792);
  const int64_t xs[] = {0, 264, 528};
  const int64_t ys[] = {0, 396, 792};
  for (const int64_t y : ys) {
    for (const int64_t x : xs) {
      EXPECT_EQ(viewport.offsetX, x);
      EXPECT_EQ(viewport.offsetY, y);
      ASSERT_TRUE(xtczoom::pan(viewport, xtczoom::PanDirection::Right));
    }
  }
  expectOffsets(viewport, 0, 0);
  ASSERT_TRUE(xtczoom::pan(viewport, xtczoom::PanDirection::Left));
  expectOffsets(viewport, 528, 792);
  ASSERT_TRUE(xtczoom::pan(viewport, xtczoom::PanDirection::Left));
  expectOffsets(viewport, 264, 792);
}

TEST(XtcZoomGeometry, HalfScreenOddViewportHasReversibleThreePositions) {
  auto viewport = xtczoom::topLeft(400, 793, 400, 793);
  ASSERT_TRUE(xtczoom::pan(viewport, xtczoom::PanDirection::Down));
  EXPECT_EQ(viewport.offsetY, 397);
  ASSERT_TRUE(xtczoom::pan(viewport, xtczoom::PanDirection::Down));
  EXPECT_EQ(viewport.offsetY, 793);
  ASSERT_TRUE(xtczoom::pan(viewport, xtczoom::PanDirection::Up));
  EXPECT_EQ(viewport.offsetY, 397);
  ASSERT_TRUE(xtczoom::pan(viewport, xtczoom::PanDirection::Up));
  EXPECT_EQ(viewport.offsetY, 0);
}

TEST(XtcZoomGeometry, HalfScreenVerticalPagingReachesEdgeBeforePageTurn) {
  auto viewport = xtczoom::fitWidth(528, 1584, 528, 792);
  EXPECT_EQ(xtczoom::panRotated(viewport, true), xtczoom::PanResult::Moved);
  EXPECT_EQ(viewport.offsetY, 396);
  EXPECT_EQ(xtczoom::panRotated(viewport, true), xtczoom::PanResult::Moved);
  EXPECT_EQ(viewport.offsetY, 792);
  EXPECT_EQ(xtczoom::panRotated(viewport, true), xtczoom::PanResult::NextPage);
  EXPECT_EQ(xtczoom::panRotated(viewport, false), xtczoom::PanResult::Moved);
  EXPECT_EQ(viewport.offsetY, 396);
  EXPECT_EQ(xtczoom::panRotated(viewport, false), xtczoom::PanResult::Moved);
  EXPECT_EQ(viewport.offsetY, 0);
  EXPECT_EQ(xtczoom::panRotated(viewport, false), xtczoom::PanResult::PreviousPage);
}

TEST(XtcZoomGeometry, FittedTallPageCoversEveryVerticalWindowInBothDirections) {
  auto viewport = xtczoom::zoomFittedPage(101, 301, 53, 61);
  ASSERT_EQ(viewport.scaledWidth, 106u);
  ASSERT_EQ(viewport.scaledHeight, 316u);
  const int64_t offsets[] = {31, 62, 93, 124, 155, 186, 217, 248, 255};
  for (const int64_t expected : offsets) {
    const int64_t previous = viewport.offsetY;
    ASSERT_TRUE(xtczoom::pan(viewport, xtczoom::PanDirection::Down));
    EXPECT_EQ(viewport.offsetY, expected);
    EXPECT_LE(viewport.offsetY - previous, viewport.viewportHeight);
  }
  for (const int64_t expected : {int64_t{248}, int64_t{217}, int64_t{186}, int64_t{155}, int64_t{124}, int64_t{93},
                                 int64_t{62}, int64_t{31}, int64_t{0}}) {
    const int64_t previous = viewport.offsetY;
    ASSERT_TRUE(xtczoom::pan(viewport, xtczoom::PanDirection::Up));
    EXPECT_EQ(viewport.offsetY, expected);
    EXPECT_LE(previous - viewport.offsetY, viewport.viewportHeight);
  }
}

TEST(XtcZoomGeometry, FittedZoomKeepsLargeDimensionsBounded) {
  auto viewport = xtczoom::zoomFittedPage(1, 65535, 528, 792);
  EXPECT_EQ(viewport.scaledWidth, 2u);
  EXPECT_EQ(viewport.scaledHeight, 131070u);
  EXPECT_EQ(viewport.offsetX, -263);
  ASSERT_TRUE(xtczoom::pan(viewport, xtczoom::PanDirection::Down));
  EXPECT_EQ(viewport.offsetY, 396);
  expectBoundedMapping(viewport);
}

TEST(XtcZoomGeometry, OversizedAndTinySourcesKeepEveryCornerBounded) {
  struct BoundsCase {
    uint16_t imageWidth;
    uint16_t imageHeight;
    uint16_t viewportWidth;
    uint16_t viewportHeight;
    const char* name;
  };

  const BoundsCase cases[] = {
      {528, 792, 528, 792, "portrait page"},
      {65535, 65535, 528, 792, "widest source dimensions"},
      {65535, 1, 528, 792, "wide one-pixel source"},
      {1, 65535, 528, 792, "tall one-pixel source"},
      {3, 5, 528, 792, "source smaller than viewport"},
      {17, 13, 8, 5, "odd source and viewport"},
      {7, 5, 6, 4, "odd source and small viewport"},
  };

  for (const BoundsCase& testCase : cases) {
    SCOPED_TRACE(testCase.name);
    xtczoom::Viewport viewport =
        xtczoom::center(testCase.imageWidth, testCase.imageHeight, testCase.viewportWidth, testCase.viewportHeight);
    expectBoundedMapping(viewport);

    for (const xtczoom::PanDirection direction : {xtczoom::PanDirection::Left, xtczoom::PanDirection::Right,
                                                  xtczoom::PanDirection::Up, xtczoom::PanDirection::Down}) {
      xtczoom::Viewport panned = viewport;
      for (int step = 0; step < 16; ++step) {
        if (!xtczoom::pan(panned, direction)) {
          break;
        }
        expectBoundedMapping(panned);
      }
    }
  }
}

TEST(XtcZoomGeometry, ZeroAxesHaveNoSourceAndNoPan) {
  xtczoom::Viewport empty = xtczoom::center(0, 0, 0, 0);
  expectOffsets(empty, 0, 0);
  for (const xtczoom::PanDirection direction : {xtczoom::PanDirection::Left, xtczoom::PanDirection::Right,
                                                xtczoom::PanDirection::Up, xtczoom::PanDirection::Down}) {
    EXPECT_FALSE(xtczoom::pan(empty, direction));
  }

  uint16_t sourceX = 0;
  uint16_t sourceY = 0;
  EXPECT_FALSE(xtczoom::mapPixel(empty, 0, 0, sourceX, sourceY));

  // A zero-sized image axis must never produce a source pixel.
  for (const xtczoom::Viewport viewport : {xtczoom::center(0, 792, 528, 792), xtczoom::center(528, 0, 528, 792)}) {
    const int32_t xs[] = {0, static_cast<int32_t>(viewport.viewportWidth) - 1};
    const int32_t ys[] = {0, static_cast<int32_t>(viewport.viewportHeight) - 1};
    for (const int32_t x : xs) {
      for (const int32_t y : ys) {
        EXPECT_FALSE(xtczoom::mapPixel(viewport, x, y, sourceX, sourceY));
      }
    }
  }

  // A zero-sized viewport has no destination pixel and no pan step.
  xtczoom::Viewport noPixels = xtczoom::center(528, 792, 0, 0);
  EXPECT_EQ(noPixels.imageWidth, 528);
  EXPECT_EQ(noPixels.imageHeight, 792);
  EXPECT_EQ(noPixels.viewportWidth, 0);
  EXPECT_EQ(noPixels.viewportHeight, 0);
  for (const xtczoom::PanDirection direction : {xtczoom::PanDirection::Left, xtczoom::PanDirection::Right,
                                                xtczoom::PanDirection::Up, xtczoom::PanDirection::Down}) {
    EXPECT_FALSE(xtczoom::pan(noPixels, direction));
  }
  EXPECT_FALSE(xtczoom::mapPixel(noPixels, 0, 0, sourceX, sourceY));
}

TEST(XtcZoomSampling, MonoCheckerboardMatchesNearestNeighborReference) {
  const SourceImage source = makeMonoCheckerboard(5, 3);
  ASSERT_EQ(source.packed, (std::vector<uint8_t>{0x50, 0xA8, 0x50}));
  ASSERT_EQ(unpackOneBit(source.packed, source.width, source.height), source.values);

  expectAllPanStatesMatch(source, 7, 5);
  expectAllPanStatesMatch(source, 10, 6);
  expectAllPanStatesMatch(source, 12, 8);
}

TEST(XtcZoomSampling, GrayscaleFourRampMatchesNearestNeighborReference) {
  const SourceImage source = makeGrayFourRamp(7, 5);
  ASSERT_EQ(source.packed,
            (std::vector<uint8_t>{0xC8, 0x60, 0x30, 0x98, 0xC8, 0x60, 0x30, 0x50, 0xA8, 0x50, 0xA8, 0x50, 0xA8, 0x50}));
  ASSERT_EQ(unpackTwoBit(source.packed, source.width, source.height), source.values);

  expectAllPanStatesMatch(source, 9, 7);
  expectAllPanStatesMatch(source, 14, 10);
  expectAllPanStatesMatch(source, 16, 12);
}

TEST(XtcZoomSampling, BackgroundOutsideScaledImageStaysUnmapped) {
  const SourceImage sources[] = {makeMonoCheckerboard(5, 3), makeGrayFourRamp(7, 5)};

  for (const SourceImage& source : sources) {
    const ScaledImage scaled = scaleNearest(source);
    const xtczoom::Viewport viewport = xtczoom::center(source.width, source.height, 16, 12);
    ASSERT_LT(scaled.width, static_cast<int32_t>(viewport.viewportWidth));
    ASSERT_LT(scaled.height, static_cast<int32_t>(viewport.viewportHeight));
    ASSERT_LT(viewport.offsetX, 0);
    ASSERT_LT(viewport.offsetY, 0);

    size_t mapped = 0;
    size_t background = 0;
    uint16_t sourceX = 0;
    uint16_t sourceY = 0;
    for (int32_t destY = 0; destY < static_cast<int32_t>(viewport.viewportHeight); ++destY) {
      for (int32_t destX = 0; destX < static_cast<int32_t>(viewport.viewportWidth); ++destX) {
        if (xtczoom::mapPixel(viewport, destX, destY, sourceX, sourceY)) {
          ++mapped;
        } else {
          ++background;
        }
      }
    }

    EXPECT_EQ(mapped, static_cast<size_t>(scaled.width) * static_cast<size_t>(scaled.height));
    EXPECT_EQ(background, static_cast<size_t>(viewport.viewportWidth) * viewport.viewportHeight - mapped);
    EXPECT_FALSE(xtczoom::mapPixel(viewport, 0, 0, sourceX, sourceY));

    // The image starts inside the viewport. A white source pixel is still
    // mapped; only the surrounding area is background (white on screen).
    if (source.bitDepth == 1) {
      ASSERT_TRUE(xtczoom::mapPixel(viewport, 2 * 1 - viewport.offsetX, 0 - viewport.offsetY, sourceX, sourceY));
      EXPECT_EQ(sourceX, 1);
      EXPECT_EQ(sourceY, 0);
      EXPECT_EQ(source.values[1], 1u);  // 1-bit XTC: 0 is black, 1 is white.
    } else {
      ASSERT_TRUE(xtczoom::mapPixel(viewport, 0 - viewport.offsetX, 0 - viewport.offsetY, sourceX, sourceY));
      EXPECT_EQ(sourceX, 0);
      EXPECT_EQ(sourceY, 0);
      EXPECT_EQ(source.values[0], 0u);  // 2-bit XTCH: 0 is white.
    }
  }
}

TEST(XtcZoomGeometry, FitWidthLandscapePansAcrossEveryPageStripWithoutWrapping) {
  xtczoom::Viewport viewport = xtczoom::fitWidth(480, 800, 800, 480);
  EXPECT_EQ(viewport.imageWidth, 480);
  EXPECT_EQ(viewport.imageHeight, 800);
  EXPECT_EQ(viewport.viewportWidth, 800);
  EXPECT_EQ(viewport.viewportHeight, 480);
  EXPECT_EQ(viewport.offsetX, 0);
  EXPECT_EQ(viewport.offsetY, 0);
  EXPECT_EQ(xtczoom::panRotated(viewport, true), xtczoom::PanResult::Moved);
  EXPECT_EQ(viewport.offsetY, 240);
  EXPECT_EQ(xtczoom::panRotated(viewport, true), xtczoom::PanResult::Moved);
  EXPECT_EQ(viewport.offsetY, 480);
  EXPECT_EQ(xtczoom::panRotated(viewport, true), xtczoom::PanResult::Moved);
  EXPECT_EQ(viewport.offsetY, 720);
  EXPECT_EQ(xtczoom::panRotated(viewport, true), xtczoom::PanResult::Moved);
  EXPECT_EQ(viewport.offsetY, 854);
  EXPECT_EQ(xtczoom::panRotated(viewport, true), xtczoom::PanResult::NextPage);
  EXPECT_EQ(viewport.offsetY, 854);

  EXPECT_EQ(xtczoom::panRotated(viewport, false), xtczoom::PanResult::Moved);
  EXPECT_EQ(viewport.offsetY, 720);
  EXPECT_EQ(xtczoom::panRotated(viewport, false), xtczoom::PanResult::Moved);
  EXPECT_EQ(viewport.offsetY, 480);
  EXPECT_EQ(xtczoom::panRotated(viewport, false), xtczoom::PanResult::Moved);
  EXPECT_EQ(viewport.offsetY, 240);
  EXPECT_EQ(xtczoom::panRotated(viewport, false), xtczoom::PanResult::Moved);
  EXPECT_EQ(viewport.offsetY, 0);
  EXPECT_EQ(xtczoom::panRotated(viewport, false), xtczoom::PanResult::PreviousPage);
  EXPECT_EQ(viewport.offsetY, 0);
}

TEST(XtcZoomSampling, FitWidthUsesBoundedRationalSamplingAcrossTheOriginalImage) {
  const xtczoom::Viewport viewport = xtczoom::fitWidth(480, 800, 800, 480);

  uint16_t sourceX = 0;
  uint16_t sourceY = 0;
  ASSERT_TRUE(xtczoom::mapPixel(viewport, 0, 0, sourceX, sourceY));
  EXPECT_EQ(sourceX, 0);
  EXPECT_EQ(sourceY, 0);

  xtczoom::Viewport bottom = viewport;
  ASSERT_EQ(xtczoom::panRotated(bottom, true), xtczoom::PanResult::Moved);
  ASSERT_EQ(xtczoom::panRotated(bottom, true), xtczoom::PanResult::Moved);
  ASSERT_EQ(xtczoom::panRotated(bottom, true), xtczoom::PanResult::Moved);
  ASSERT_EQ(xtczoom::panRotated(bottom, true), xtczoom::PanResult::Moved);
  ASSERT_TRUE(xtczoom::mapPixel(bottom, 799, 479, sourceX, sourceY));
  EXPECT_LT(sourceX, 480);
  EXPECT_LT(sourceY, 800);
  EXPECT_EQ(sourceX, 479);
  EXPECT_EQ(sourceY, 799);
}

TEST(XtcZoomGeometry, FitWidthCentersShortPagesAndReportsTheirEdges) {
  xtczoom::Viewport viewport = xtczoom::fitWidth(480, 100, 800, 480);
  EXPECT_EQ(viewport.offsetY, -156);
  EXPECT_EQ(xtczoom::panRotated(viewport, false), xtczoom::PanResult::PreviousPage);
  EXPECT_EQ(viewport.offsetY, -156);
  EXPECT_EQ(xtczoom::panRotated(viewport, true), xtczoom::PanResult::NextPage);
  EXPECT_EQ(viewport.offsetY, -156);
}

TEST(XtcZoomGeometry, FitWidthUsesWideIntermediateForLargeScaledExtents) {
  xtczoom::Viewport viewport = xtczoom::fitWidth(1, 65535, 65535, 65535);
  EXPECT_EQ(viewport.offsetY, 0);

  EXPECT_EQ(xtczoom::panRotated(viewport, true), xtczoom::PanResult::Moved);
  EXPECT_EQ(viewport.offsetY, 32768);

  uint16_t sourceX = 0;
  uint16_t sourceY = 0;
  ASSERT_TRUE(xtczoom::mapPixel(viewport, 0, 0, sourceX, sourceY));
  EXPECT_EQ(sourceX, 0);
  EXPECT_LT(sourceY, 65535);
}

TEST(XtcZoomSampling, FitWidthZeroDimensionsMapNoSourcePixels) {
  uint16_t sourceX = 0;
  uint16_t sourceY = 0;
  for (const xtczoom::Viewport viewport : {xtczoom::fitWidth(0, 800, 800, 480), xtczoom::fitWidth(480, 0, 800, 480),
                                           xtczoom::fitWidth(480, 800, 0, 480), xtczoom::fitWidth(480, 800, 800, 0)}) {
    EXPECT_FALSE(xtczoom::mapPixel(viewport, 0, 0, sourceX, sourceY));
  }
}
