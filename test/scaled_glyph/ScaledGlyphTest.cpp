#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "lib/EpdFont/EpdFontData.h"
#include "lib/GfxRenderer/ScaledGlyph.h"

namespace {
// Source glyph from rows of '0'..'3' levels.
struct Glyph {
  std::vector<std::string> rows;
  int width() const { return static_cast<int>(rows[0].size()); }
  int height() const { return static_cast<int>(rows.size()); }
  int operator()(const int x, const int y) const { return rows[y][x] - '0'; }
};

std::vector<std::string> downscale(const Glyph& glyph, const int num, const int den) {
  const int dstW = scaledGlyph::scaledExtent(glyph.width(), num, den);
  const int dstH = scaledGlyph::scaledExtent(glyph.height(), num, den);
  std::vector<std::string> out(dstH, std::string(dstW, '0'));
  for (int y = 0; y < dstH; ++y) {
    const scaledGlyph::SrcSpan rows = scaledGlyph::srcSpan(y, glyph.height(), num, den);
    for (int x = 0; x < dstW; ++x) {
      out[y][x] = static_cast<char>('0' + scaledGlyph::downscaledLevel(glyph, glyph.width(), rows, x, y, num, den));
    }
  }
  return out;
}
}  // namespace

// At half scale a one-pixel stroke covers half of each destination pixel: it stays as
// mid gray instead of vanishing or turning solid black.
TEST(ScaledGlyph, HalfScaleKeepsThinStrokesAsGray) {
  const Glyph stroke{{"3000", "3000", "3000", "3000"}};
  EXPECT_EQ(downscale(stroke, 1, 2), (std::vector<std::string>{"20", "20"}));

  const Glyph block{{"3300", "3300", "0030", "0000"}};
  EXPECT_EQ(downscale(block, 1, 2), (std::vector<std::string>{"30", "01"}));
}

// 2-bit sources average their gray levels, rounded to the nearest level.
TEST(ScaledGlyph, HalfScaleAveragesGrayLevels) {
  const Glyph gray{{"1122", "1122"}};
  EXPECT_EQ(downscale(gray, 1, 2), (std::vector<std::string>{"12"}));
  const Glyph mixed{{"3210", "1000"}};
  // (3+2+1+0)/4 = 1.5 rounds up; (0+0+1+0)/4 = 0.25 rounds down to white.
  EXPECT_EQ(downscale(mixed, 1, 2), (std::vector<std::string>{"20"}));
}

// At 3/4 scale a source pixel can straddle two destination pixels and counts by the part
// each covers, so solid areas stay solid and a stroke keeps its weight.
TEST(ScaledGlyph, ThreeQuarterScaleWeighsPartialPixels) {
  const Glyph solid{{"3333", "3333", "3333", "3333"}};
  EXPECT_EQ(downscale(solid, 3, 4), (std::vector<std::string>{"333", "333", "333"}));

  // Source column 1 lies 1/3 in destination column 0 and 2/3 in column 1, so the
  // stroke becomes light gray then mid gray, keeping its total weight.
  const Glyph stroke{{"0300", "0300", "0300", "0300"}};
  EXPECT_EQ(downscale(stroke, 3, 4), (std::vector<std::string>{"120", "120", "120"}));
}

// In a small caps word, capitals keep their advance. Lowercase letters keep the companion
// font's advance, or take 3/4 of the full-size capital's when synthesized.
TEST(ScaledGlyph, SmallCapsAdvancesForMixedCase) {
  constexpr int32_t capital = 10 << 4;  // 10 px in 12.4 fixed point
  constexpr int32_t companionCapital = 8 << 4;
  // "Ab" with a companion font: A from the reader font, b as B from the companion.
  EXPECT_EQ(scaledGlyph::advanceFP(capital, false, false, false), capital);
  EXPECT_EQ(scaledGlyph::advanceFP(companionCapital, false, true, true), companionCapital);
  // Synthesis fallback: b as B scaled to 3/4, rounded.
  EXPECT_EQ(scaledGlyph::advanceFP(capital, false, true, false), 120);
  EXPECT_EQ(scaledGlyph::advanceFP(3, false, true, false), 2);
}

TEST(ScaledGlyph, SuperscriptAdvanceIsHalvedEvenForSmallCaps) {
  EXPECT_EQ(scaledGlyph::advanceFP(161, true, false, false), 81);
  EXPECT_EQ(scaledGlyph::advanceFP(161, true, true, false), 81);
}

// Coverage of the four destination pixel centres across a one-pixel source edge
// (white to black) enlarged 4x: 1/8, 3/8, 5/8 and 7/8 of full black.
TEST(ScaledGlyph, EnlargedEdgeStaysSharp) {
  constexpr int32_t black = 3 << 16;
  const int32_t ramp[] = {black / 8, black * 3 / 8, black * 5 / 8, black * 7 / 8};
  int levels[4];
  for (int i = 0; i < 4; ++i) levels[i] = scaledGlyph::upscaledLevel(ramp[i], 4 * 256);
  // Rounding the coverage alone would give 0 1 2 3, a three-pixel gray edge.
  EXPECT_EQ(std::vector<int>(levels, levels + 4), (std::vector<int>{0, 0, 3, 3}));
  // Half coverage, on the outline itself, rounds to dark gray.
  EXPECT_EQ(scaledGlyph::upscaledLevel(black / 2, 4 * 256), 2);
}

// At scale 1 (or below, which drop caps never use) the level is the rounded coverage;
// solid areas stay solid at any scale.
TEST(ScaledGlyph, UpscaledLevelKeepsCoverageAtScaleOne) {
  for (int32_t coverage = 0; coverage <= (3 << 16); coverage += 4096) {
    EXPECT_EQ(scaledGlyph::upscaledLevel(coverage, 256), (coverage + (1 << 15)) >> 16);
    EXPECT_EQ(scaledGlyph::upscaledLevel(coverage, 128), (coverage + (1 << 15)) >> 16);
  }
  EXPECT_EQ(scaledGlyph::upscaledLevel(0, 4096), 0);
  EXPECT_EQ(scaledGlyph::upscaledLevel(3 << 16, 4096), 3);
  EXPECT_EQ(scaledGlyph::upscaledLevel(3 << 16, 65535), 3);
}

// An accent keeps its place over a letter drawn at half size: centered, and as far above it in proportion.
TEST(ScaledGlyph, MarksShrinkWithTheirLetter) {
  constexpr scaledGlyph::Box letter{2, 20, 14, 20}, dot{4, 26, 4, 4};
  constexpr auto smallLetter = scaledGlyph::scaledBox(letter, 1, 2), smallDot = scaledGlyph::scaledBox(dot, 1, 2);
  EXPECT_EQ(smallDot.width, 2);
  EXPECT_EQ(smallDot.height, 2);
  const int x = combiningMark::anchorOver(combiningMark::Anchor::CenterRaised, 100, smallLetter.left, smallLetter.width,
                                          smallDot.left, smallDot.width) +
                smallDot.left;
  EXPECT_EQ(2 * x + smallDot.width, 2 * (100 + smallLetter.left) + smallLetter.width - 1);
  EXPECT_EQ(combiningMark::raiseAboveBase(combiningMark::Anchor::CenterRaised, smallDot.top, smallDot.height,
                                          smallLetter.top),
            0);
  EXPECT_EQ(scaledGlyph::scaledBox(letter, 1, 1).width, letter.width);
}
