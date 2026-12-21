#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <utility>
#include <vector>

#include "lib/GfxRenderer/GlyphBitmap.h"

namespace {
constexpr int PANEL_WIDTH = 40;
constexpr int PANEL_HEIGHT = 32;
constexpr int STRIDE = PANEL_WIDTH / 8;

using glyphBitmap::Plane;

// Logical placements used by the renderer: unrotated text, and side-button
// labels rotated 90 degrees clockwise (glyph x runs up, glyph y runs right).
constexpr std::array<std::array<int, 4>, 2> AXES = {{{1, 0, 0, 1}, {0, -1, 1, 0}}};

std::pair<int, int> physical(int orientation, int x, int y) {
  switch (orientation) {
    case 0:
      return {y, PANEL_HEIGHT - 1 - x};
    case 1:
      return {PANEL_WIDTH - 1 - x, PANEL_HEIGHT - 1 - y};
    case 2:
      return {PANEL_WIDTH - 1 - y, x};
    default:
      return {x, y};
  }
}

// Logical rectangle the renderer clips to; the glyph-local clip is derived from it.
struct Rect {
  int left;
  int top;
  int right;
  int bottom;
};

void compare(int orientation, int rotation, bool twoBit, Plane plane, bool state, int width, int height, int x, int y,
             int originY, int rows, Rect clip) {
  SCOPED_TRACE(::testing::Message() << orientation << ',' << rotation << ',' << twoBit << ',' << static_cast<int>(plane)
                                    << ',' << state << " size=" << width << 'x' << height << " at=" << x << ',' << y
                                    << " band=" << originY << ',' << rows);
  const auto [dxX, dxY, dyX, dyY] = AXES[rotation];
  const glyphBitmap::Frame logical{x, y, dxX, dxY, dyX, dyY};
  std::vector<uint8_t> bitmap((width * height * (twoBit ? 2 : 1) + 7) / 8);
  for (size_t i = 0; i < bitmap.size(); ++i) bitmap[i] = static_cast<uint8_t>(i * 73 + 0x1b);
  // Nonuniform background and guards verify transparent pixels and all off-band bytes.
  std::vector<uint8_t> expected(rows * STRIDE + 32);
  for (size_t i = 0; i < expected.size(); ++i) expected[i] = static_cast<uint8_t>(i * 53 + 0xa5);
  auto actual = expected;
  for (int gy = 0; gy < height; ++gy) {
    for (int gx = 0; gx < width; ++gx) {
      const int lx = x + gx * dxX + gy * dyX;
      const int ly = y + gx * dxY + gy * dyY;
      if (lx < clip.left || ly < clip.top || lx >= clip.right || ly >= clip.bottom) continue;
      const auto [px, py] = physical(orientation, lx, ly);
      if (px < 0 || px >= PANEL_WIDTH || py < originY || py >= originY + rows) continue;
      const int source = gy * width + gx;
      bool draw = false;
      bool black = state;
      if (twoBit) {
        const int value = 3 - ((bitmap[source / 4] >> ((3 - source % 4) * 2)) & 3);
        if (plane == Plane::BW) draw = value < 3;
        if (plane == Plane::GrayLSB) draw = value == 1;
        if (plane == Plane::GrayMSB) draw = value == 1 || value == 2;
        if (plane != Plane::BW) black = false;
      } else {
        draw = (bitmap[source / 8] >> (7 - source % 8)) & 1;
      }
      if (!draw) continue;
      auto& byte = expected[16 + (py - originY) * STRIDE + px / 8];
      if (black)
        byte &= static_cast<uint8_t>(~(0x80 >> (px % 8)));
      else
        byte |= 0x80 >> (px % 8);
    }
  }

  glyphBitmap::Clip local{0, 0, width, height};
  glyphBitmap::clipToRect(logical, clip.left, clip.top, clip.right, clip.bottom, local);

  const auto [px, py] = physical(orientation, x, y);
  const auto [xx, xy] = physical(orientation, x + dxX, y + dxY);
  const auto [yx, yy] = physical(orientation, x + dyX, y + dyY);
  const glyphBitmap::Target target{
      actual.data() + 16, PANEL_WIDTH, STRIDE, originY, rows, {px, py, xx - px, xy - py, yx - px, yy - py}};
  glyphBitmap::draw(bitmap.data(), width, height, twoBit, plane, state, target, local);
  EXPECT_EQ(expected, actual);
  if (plane == Plane::GrayMSB) return;
  auto pairLsb = expected;
  auto pairMsb = expected;
  auto referenceLsb = expected;
  auto referenceMsb = expected;
  auto pairedTarget = target;
  pairedTarget.buffer = pairLsb.data() + 16;
  const bool absolute = plane == Plane::BW;
  glyphBitmap::drawGrayPair(bitmap.data(), width, height, twoBit, absolute, state, pairedTarget, pairMsb.data() + 16,
                            local);
  auto referenceTarget = target;
  referenceTarget.buffer = referenceLsb.data() + 16;
  glyphBitmap::draw(bitmap.data(), width, height, twoBit, plane, state, referenceTarget, local);
  referenceTarget.buffer = referenceMsb.data() + 16;
  glyphBitmap::draw(bitmap.data(), width, height, twoBit, absolute ? Plane::BW : Plane::GrayMSB, state, referenceTarget,
                    local);
  EXPECT_EQ(referenceLsb, pairLsb);
  EXPECT_EQ(referenceMsb, pairMsb);
}
}  // namespace

TEST(GlyphBitmap, MatchesPerPixelReferenceAcrossOrientationsRotationsPlanesAndClipping) {
  for (int orientation = 0; orientation < 4; ++orientation) {
    for (int rotation = 0; rotation < 2; ++rotation) {
      for (bool twoBit : {false, true}) {
        for (Plane plane : {Plane::BW, Plane::GrayLSB, Plane::GrayMSB}) {
          for (bool state : {false, true}) {
            for (int width : {1, 3, 7, 16, 31}) {
              for (const auto [x, y] : {std::pair{-5, -3}, std::pair{0, 0}, std::pair{9, 11}, std::pair{29, 31}}) {
                for (const auto [origin, rows] :
                     {std::pair{0, 32}, std::pair{0, 7}, std::pair{7, 11}, std::pair{28, 4}}) {
                  compare(orientation, rotation, twoBit, plane, state, width, 13, x, y, origin, rows,
                          {-20, -20, 60, 60});
                  compare(orientation, rotation, twoBit, plane, state, width, 13, x, y, origin, rows, {2, 3, 18, 20});
                }
              }
            }
          }
        }
      }
    }
  }
}

TEST(GlyphBitmap, EmptyAndFullyClippedGlyphsDoNotWrite) {
  for (int orientation = 0; orientation < 4; ++orientation) {
    for (int rotation = 0; rotation < 2; ++rotation) {
      compare(orientation, rotation, true, Plane::BW, true, 0, 0, 0, 0, 0, 32, {0, 0, 40, 32});
      compare(orientation, rotation, true, Plane::BW, true, 11, 9, 100, 100, 0, 32, {0, 0, 40, 32});
      compare(orientation, rotation, true, Plane::BW, true, 11, 9, 0, 0, 0, 32, {12, 10, 15, 20});
    }
  }
}

namespace {
// Text Darkness: values of a packed 2bpp or 1bpp row.
std::vector<uint8_t> unpack(const std::vector<uint8_t>& packed, int width, bool twoBit) {
  std::vector<uint8_t> values(width);
  for (int x = 0; x < width; ++x)
    values[x] = twoBit ? (packed[x / 4] >> (6 - (x % 4) * 2)) & 3 : (packed[x / 8] >> (7 - x % 8)) & 1;
  return values;
}

std::vector<uint8_t> pack(const std::vector<uint8_t>& values, bool twoBit) {
  std::vector<uint8_t> packed((values.size() * (twoBit ? 2 : 1) + 7) / 8);
  for (size_t x = 0; x < values.size(); ++x) {
    if (twoBit)
      packed[x / 4] |= static_cast<uint8_t>(values[x] << (6 - (x % 4) * 2));
    else
      packed[x / 8] |= static_cast<uint8_t>(values[x] << (7 - x % 8));
  }
  return packed;
}

std::vector<uint8_t> embolden(const std::vector<uint8_t>& values, bool twoBit, uint8_t darkness) {
  std::vector<uint8_t> out((values.size() + 1) * (twoBit ? 2 : 1) / 8 + 2);
  const auto packed = pack(values, twoBit);
  glyphBitmap::emboldenRow(packed.data(), static_cast<int>(values.size()), 0, twoBit, darkness, out.data());
  return unpack(out, static_cast<int>(values.size()) + 1, twoBit);
}

// One physical row wide enough for a split 257-pixel glyph row plus the added column.
constexpr int ROW_PANEL_WIDTH = 264;
constexpr int ROW_STRIDE = ROW_PANEL_WIDTH / 8;

// Draw already-mapped 2bpp values into one row of each plane, either in one call or in
// runs of runWidth pixels as drawScaledCodepoint does.
std::array<std::vector<uint8_t>, 3> drawRow(const std::vector<uint8_t>& values, int runWidth) {
  std::array<std::vector<uint8_t>, 3> planes;
  const Plane kinds[3] = {Plane::BW, Plane::GrayLSB, Plane::GrayMSB};
  for (int p = 0; p < 3; ++p) {
    planes[p].assign(ROW_STRIDE, 0x5a);
    for (int runX = 0; runX < static_cast<int>(values.size()); runX += runWidth) {
      const int runW = std::min(runWidth, static_cast<int>(values.size()) - runX);
      const std::vector<uint8_t> run(values.begin() + runX, values.begin() + runX + runW);
      const auto packed = pack(run, true);
      const glyphBitmap::Target target{planes[p].data(), ROW_PANEL_WIDTH, ROW_STRIDE, 0, 1, {runX, 0, 1, 0, 0, 1}};
      glyphBitmap::draw(packed.data(), runW, 1, true, kinds[p], true, target, {0, 0, runW, 1});
    }
  }
  return planes;
}
}  // namespace

TEST(TextDarkness, DarkenLevelsPaintsEachValueAsItsMappedValue) {
  for (uint8_t darkness = 0; darkness < glyphBitmap::TEXT_DARKNESS_LEVELS; ++darkness) {
    for (uint8_t levels : {0x0e, 0x06, 0x04}) {
      uint8_t expected = 0;
      for (int v = 1; v < 4; ++v)
        if (levels & (1 << glyphBitmap::DARKNESS_VALUE_MAP[darkness][v])) expected |= static_cast<uint8_t>(1 << v);
      EXPECT_EQ(expected, glyphBitmap::darkenLevels(levels, darkness)) << int(darkness) << ' ' << int(levels);
    }
  }
  // Off is unchanged; 1-3 paint light gray as dark gray and dark gray as black.
  EXPECT_EQ(0x06, glyphBitmap::darkenLevels(0x06, 0));
  EXPECT_EQ(0x02, glyphBitmap::darkenLevels(0x06, 1));
  EXPECT_EQ(0x02, glyphBitmap::darkenLevels(0x04, 1));
  EXPECT_EQ(0x0e, glyphBitmap::darkenLevels(0x0e, 3));
}

TEST(TextDarkness, EmboldenRowAddsOneCappedColumn) {
  const std::vector<uint8_t> gray{0, 3, 0, 0, 2, 1, 0};
  EXPECT_EQ((std::vector<uint8_t>{0, 3, 1, 0, 3, 2, 1, 0}), embolden(gray, true, 2));
  EXPECT_EQ((std::vector<uint8_t>{0, 3, 3, 0, 3, 3, 2, 0}), embolden(gray, true, 3));
  EXPECT_EQ((std::vector<uint8_t>{0, 1, 1, 1, 1, 1, 0}), embolden({0, 1, 0, 1, 1, 0}, false, 2));
  EXPECT_EQ((std::vector<uint8_t>{3, 3}), embolden({3}, true, 3));  // trailing added column
}

TEST(TextDarkness, SplitRowsMatchUnsplitRowsInEveryPlane) {
  for (uint8_t darkness : {2, 3}) {
    for (int width : {255, 256, 257}) {
      SCOPED_TRACE(::testing::Message() << "darkness=" << int(darkness) << " width=" << width);
      // Black strokes across and just before the 256-pixel boundary, gray elsewhere.
      std::vector<uint8_t> source(width);
      for (int x = 0; x < width; ++x) source[x] = static_cast<uint8_t>((x * 7 + 3) % 4);
      for (int x = 250; x < std::min(width, 258); ++x) source[x] = 3;
      if (width > 256) source[256] = 0;  // white just after a black pixel at the boundary
      if (width == 256) source[255] = 3;

      // One Emboldener carried across runs, as drawScaledCodepoint does.
      glyphBitmap::Emboldener carried(darkness, true);
      std::vector<uint8_t> mapped;
      for (int x = 0; x <= width; ++x) mapped.push_back(carried.next(x < width ? source[x] : 0));
      EXPECT_EQ(embolden(source, true, darkness), mapped);

      const auto whole = drawRow(mapped, ROW_PANEL_WIDTH);
      const auto split = drawRow(mapped, 256);
      for (int p = 0; p < 3; ++p) EXPECT_EQ(whole[p], split[p]) << "plane " << p;

      // Restarting the embolden at the boundary would lose the left neighbour there.
      if (width > 256) {
        glyphBitmap::Emboldener restarted(darkness, true);
        EXPECT_NE(mapped[256], restarted.next(source[256]));
      }
    }
  }
}

TEST(TextDarkness, EmboldenRowMatchesPerPixelReference) {
  uint32_t seed = 1;
  const auto random = [&seed] { return static_cast<uint8_t>((seed = seed * 1103515245u + 12345u) >> 16); };
  for (bool twoBit : {false, true}) {
    const int perByte = twoBit ? 4 : 8;
    for (int width = 1; width <= 256; ++width) {
      constexpr int HEIGHT = 5;  // consecutive rows start at different bit offsets
      std::vector<uint8_t> bitmap((width * HEIGHT + perByte - 1) / perByte);
      for (auto& byte : bitmap) byte = random();
      const auto source = unpack(bitmap, width * HEIGHT, twoBit);
      for (uint8_t darkness : {2, 3}) {
        for (int row = 0; row < HEIGHT; ++row) {
          const int rowBytes = glyphBitmap::emboldenedRowBytes(width, twoBit);
          std::vector<uint8_t> expected(rowBytes * perByte);  // padding stays 0
          glyphBitmap::Emboldener reference(darkness, twoBit);
          for (int x = 0; x <= width; ++x) expected[x] = reference.next(x < width ? source[row * width + x] : 0);
          std::vector<uint8_t> actual(rowBytes + 1, 0xa5);  // dirty, with a guard byte
          glyphBitmap::emboldenRow(bitmap.data(), width, row, twoBit, darkness, actual.data());
          EXPECT_EQ(0xa5, actual[rowBytes]);
          EXPECT_EQ(expected, unpack(actual, rowBytes * perByte, twoBit))
              << "width=" << width << " row=" << row << " darkness=" << int(darkness) << " twoBit=" << twoBit;
        }
      }
    }
  }
}
