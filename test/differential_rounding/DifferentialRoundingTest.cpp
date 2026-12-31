#include <Utf8.h>
#include <gtest/gtest.h>

#include <cmath>
#include <cstdlib>
#include <utility>

#include "lib/EpdFont/EpdFont.h"
#include "lib/EpdFont/EpdFontData.h"
#include "lib/EpdFont/EpdFontFamily.h"

// ============================================================================
// Synthetic test font
//
// Glyphs: 'T' (0x54), 'a' (0x61), 'o' (0x6F), 'x' (0x78)
//   - 'x' advance is 136 FP (8.5px) -- frac = 8, exactly at the rounding
//     boundary where absolute vs differential snapping diverges for "oo".
//   - No U+FFFD replacement glyph, so unknown codepoints trigger the
//     null-glyph path in getTextBounds.
//
// Kern pairs (4.4 fixed-point):
//   T->a: -5  (-0.3125px)     T->o: -7  (-0.4375px)
//   o->a: -2  (-0.125px)      o->o: -3  (-0.1875px)
// ============================================================================

namespace {

// clang-format off
const EpdGlyph kGlyphs[] = {
  // idx  width  height  advanceX  left  top  dataLength  dataOffset
  /* 0 'T' */ { 8, 12, 137, 0, 12, 0, 0 },
  /* 1 'a' */ { 7,  8, 130, 0,  8, 0, 0 },
  /* 2 'o' */ { 8,  8, 145, 0,  8, 0, 0 },
  /* 3 'x' */ { 7,  8, 136, 0,  8, 0, 0 },
};

const EpdUnicodeInterval kIntervals[] = {
  { 0x54, 0x54, 0 },  // 'T' -> glyph[0]
  { 0x61, 0x61, 1 },  // 'a' -> glyph[1]
  { 0x6F, 0x6F, 2 },  // 'o' -> glyph[2]
  { 0x78, 0x78, 3 },  // 'x' -> glyph[3]
};

const EpdKernClassEntry kKernLeft[] = {
  { 0x54, 1 },  // 'T' -> left class 1
  { 0x6F, 2 },  // 'o' -> left class 2
};

const EpdKernClassEntry kKernRight[] = {
  { 0x61, 1 },  // 'a' -> right class 1
  { 0x6F, 2 },  // 'o' -> right class 2
};

// Flat matrix: leftClassCount(2) x rightClassCount(2), 4.4 fixed-point
//   [L1,R1]=kern(T,a)  [L1,R2]=kern(T,o)  [L2,R1]=kern(o,a)  [L2,R2]=kern(o,o)
const int8_t kKernMatrix[] = { -5, -7, -2, -3 };

const EpdFontData kTestFontData = {
  .bitmap            = nullptr,
  .glyph             = kGlyphs,
  .intervals         = kIntervals,
  .intervalCount     = 4,
  .advanceY          = 16,
  .ascender          = 12,
  .descender         = 0,
  .is2Bit            = false,
  .groups            = nullptr,
  .groupCount        = 0,
  .glyphToGroup      = nullptr,
  .kernLeftClasses   = kKernLeft,
  .kernRightClasses  = kKernRight,
  .kernMatrix        = kKernMatrix,
  .kernLeftEntryCount  = 2,
  .kernRightEntryCount = 2,
  .kernLeftClassCount  = 2,
  .kernRightClassCount = 2,
  .ligaturePairs     = nullptr,
  .ligaturePairCount = 0,
  .glyphMissHandler  = nullptr,
  .glyphMissCtx      = nullptr,
};
// clang-format on

EpdFont& testFont() {
  static EpdFont font(&kTestFontData);
  return font;
}

int textWidth(const char* str) {
  int w = 0, h = 0;
  testFont().getTextDimensions(str, &w, &h);
  return w;
}

int textHeight(const char* str) {
  int w = 0, h = 0;
  testFont().getTextDimensions(str, &w, &h);
  return h;
}

// Simulate the old absolute-snap gap for comparison
int absoluteGap(int32_t startFP, int32_t advanceFP, int32_t kernFP) {
  int32_t nextFP = startFP + advanceFP + kernFP;
  return fp4::toPixel(nextFP) - fp4::toPixel(startFP);
}

}  // namespace

// ============================================================================
// Part 1: Pure fp4 math tests
// ============================================================================

TEST(Fp4Math, RoundTripIntegerPixels) {
  for (int px = 0; px < 500; px++) {
    EXPECT_EQ(fp4::toPixel(fp4::fromPixel(px)), px) << "px=" << px;
  }
}

TEST(Fp4Math, RoundingBoundaries) {
  EXPECT_EQ(fp4::toPixel(0), 0);
  EXPECT_EQ(fp4::toPixel(7), 0);    // 0.4375 -> 0
  EXPECT_EQ(fp4::toPixel(8), 1);    // 0.5 -> 1 (round half up)
  EXPECT_EQ(fp4::toPixel(15), 1);   // 0.9375 -> 1
  EXPECT_EQ(fp4::toPixel(16), 1);   // 1.0 -> 1
  EXPECT_EQ(fp4::toPixel(24), 2);   // 1.5 -> 2
  EXPECT_EQ(fp4::toPixel(-8), 0);   // -0.5 -> 0
  EXPECT_EQ(fp4::toPixel(-9), -1);  // -0.5625 -> -1
  EXPECT_EQ(fp4::toPixel(-16), -1);

  EXPECT_EQ(fp4::toPixel(137 + (-9)), 8);  // 128 = 8.0 exact
  EXPECT_EQ(fp4::toPixel(137 + (-5)), 8);  // 132 = 8.25
  EXPECT_EQ(fp4::toPixel(137 + (-1)), 9);  // 136 = 8.5 (half rounds up)
}

TEST(Fp4Math, TtfAdvancesDoNotRoundUpBeforePixelSnapping) {
  // SDK 26.6 advances for Caecilia LT i/l (16pt), x (13pt), & (14pt), K/X (16pt), taken directly from the TTF
  for (const auto [advance26_6, pixels] : {std::pair{670, 10}, {1054, 16}, {1438, 22}, {1502, 23}}) {
    EXPECT_EQ(fp4::toPixel(fp4::truncate26_6_to_4(advance26_6)), pixels);
    EXPECT_EQ(fp4::toPixel((advance26_6 + 2) >> 2), pixels + 1);
  }
}

TEST(Fp4Math, TtfConversionPreservesPixelAndHalfPixelBoundaries) {
  for (int pixels = 0; pixels < 256; ++pixels) {
    EXPECT_EQ(fp4::toPixel(fp4::truncate26_6_to_4(pixels * 64 + 31)), pixels);
    EXPECT_EQ(fp4::toPixel(fp4::truncate26_6_to_4(pixels * 64 + 32)), pixels + 1);
    EXPECT_EQ(fp4::truncate26_6_to_4(pixels * 64), fp4::fromPixel(pixels));
  }
}

TEST(Fp4Math, TtfConversionMatchesSingleSnapWithEveryFp4Kern) {
  // Test [0, 64) pixels at 64 fixed-point steps per pixel; 64px is a chosen range, not a font limit.
  for (int advance26_6 = 0; advance26_6 < 64 * 64; ++advance26_6) {
    for (int kern = -128; kern <= 127; ++kern) {
      const int singleSnap = (advance26_6 + kern * 4 + 32) >> 6;
      EXPECT_EQ(fp4::toPixel(fp4::truncate26_6_to_4(advance26_6) + kern), singleSnap)
          << "advance26_6=" << advance26_6 << " kern=" << kern;
    }
  }
}

TEST(EpdFont, TtfConvertedAdvancesDriveTextBounds) {
  const uint16_t advance = static_cast<uint16_t>(fp4::truncate26_6_to_4(670));
  const EpdGlyph glyphs[] = {{7, 8, advance, 0, 8, 0, 0}, {7, 8, advance, 0, 8, 0, 0}};
  const EpdUnicodeInterval intervals[] = {{'i', 'i', 0}, {'l', 'l', 1}};
  const EpdFontData data = {.glyph = glyphs, .intervals = intervals, .intervalCount = 2};
  const EpdFont font(&data);
  int width = 0, height = 0;
  font.getTextDimensions("il", &width, &height);
  EXPECT_EQ(width, 17);  // second glyph starts at 10, not 11
  font.getTextDimensions("illi", &width, &height);
  EXPECT_EQ(width, 37);
}

TEST(Fp4Math, OldApproachInconsistency) {
  // 'oo' pair: advance=145 (9.0625px), kern=-3 (-0.1875px), combined=142 (8.875px)
  const int32_t advance = 145;
  const int32_t kern = -3;

  int minGap = 999, maxGap = -999;
  for (int startPx = 0; startPx < 100; startPx++) {
    for (int frac = 0; frac < 16; frac++) {
      int32_t startFP = fp4::fromPixel(startPx) + frac;
      int gap = absoluteGap(startFP, advance, kern);
      if (gap < minGap) minGap = gap;
      if (gap > maxGap) maxGap = gap;
    }
  }

  // Absolute snap produces inconsistent gaps depending on subpixel phase.
  EXPECT_GE(maxGap - minGap, 1);
}

TEST(Fp4Math, ExhaustiveKernRange) {
  const int32_t baseAdvance = 128;

  for (int advFrac = 0; advFrac < 16; advFrac++) {
    int32_t advance = baseAdvance + advFrac;
    for (int kern = -128; kern <= 127; kern++) {
      int step = fp4::toPixel(advance + static_cast<int32_t>(kern));
      float idealPx = fp4::toFloat(advance + kern);
      EXPECT_LT(std::abs(step - idealPx), 1.0f) << "advance=" << advance << " kern=" << kern;
    }
  }
}

// ============================================================================
// Part 2: Integration tests using real EpdFont::getTextDimensions
// ============================================================================

TEST(EpdFont, KernLookup) {
  EXPECT_EQ(testFont().getKerning('T', 'a'), -5);
  EXPECT_EQ(testFont().getKerning('T', 'o'), -7);
  EXPECT_EQ(testFont().getKerning('o', 'a'), -2);
  EXPECT_EQ(testFont().getKerning('o', 'o'), -3);
  EXPECT_EQ(testFont().getKerning('a', 'o'), 0);  // 'a' has no left class
  EXPECT_EQ(testFont().getKerning('x', 'o'), 0);  // 'x' has no left class
  EXPECT_EQ(testFont().getKerning('T', 'x'), 0);  // 'x' has no right class
  EXPECT_EQ(testFont().getKerning('T', 'T'), 0);  // 'T' has no right class
}

// The font above is the DENSE representation, which only SD-card fonts use now. Every built-in
// font ships the sparse (CSR) form instead, so it needs its own coverage: same pairs, same
// answers, including the two zero cells that the sparse form stores by omitting them.
namespace {
// Dense equivalent, for reference:  [L1,R1]=-5  [L1,R2]=-7  [L2,R1]=-2  [L2,R2]=-3
// Rows are [rowOffsets[l], rowOffsets[l+1]) and sorted ascending by column.
const uint16_t kKernRowOffsetsFull[] = {0, 2, 4};
const uint8_t kKernSparseColsFull[] = {0, 1, 0, 1};
const int8_t kKernSparseValuesFull[] = {-5, -7, -2, -3};

// A row with a hole: left class 1 keeps only its R2 entry, left class 2 only its R1 entry.
// This is the case the dense form cannot distinguish from a stored zero, and the one a
// binary search gets wrong if it does not confirm the key it landed on.
const uint16_t kKernRowOffsetsSparse[] = {0, 1, 2};
const uint8_t kKernSparseColsSparse[] = {1, 0};
const int8_t kKernSparseValuesSparse[] = {-7, -2};

EpdFontData makeSparseFontData(const uint16_t* rowOffsets, const uint8_t* cols, const int8_t* values) {
  EpdFontData d = kTestFontData;
  d.kernMatrix = nullptr;  // force the sparse path
  d.kernRowOffsets = rowOffsets;
  d.kernSparseCols = cols;
  d.kernSparseValues = values;
  return d;
}
}  // namespace

TEST(EpdFont, KernLookupSparseMatchesDense) {
  const EpdFontData sparseData = makeSparseFontData(kKernRowOffsetsFull, kKernSparseColsFull, kKernSparseValuesFull);
  EpdFont sparse(&sparseData);

  // Every pair the dense font answers, the sparse font must answer identically.
  for (const uint32_t left : {'T', 'a', 'o', 'x'}) {
    for (const uint32_t right : {'T', 'a', 'o', 'x'}) {
      EXPECT_EQ(sparse.getKerning(left, right), testFont().getKerning(left, right))
          << "pair " << static_cast<char>(left) << static_cast<char>(right);
    }
  }
}

TEST(EpdFont, KernLookupSparseHandlesMissingEntries) {
  const EpdFontData sparseData =
      makeSparseFontData(kKernRowOffsetsSparse, kKernSparseColsSparse, kKernSparseValuesSparse);
  EpdFont sparse(&sparseData);

  EXPECT_EQ(sparse.getKerning('T', 'o'), -7);  // present, and not the first column of its row
  EXPECT_EQ(sparse.getKerning('o', 'a'), -2);  // present, first column of its row
  EXPECT_EQ(sparse.getKerning('T', 'a'), 0);   // absent: column below the one stored
  EXPECT_EQ(sparse.getKerning('o', 'o'), 0);   // absent: column above the one stored
  EXPECT_EQ(sparse.getKerning('a', 'o'), 0);   // no left class at all
  EXPECT_EQ(sparse.getKerning('T', 'x'), 0);   // no right class at all
}

// The class maps above are the PACKED form, which only SD-card fonts use now. Built-in fonts
// ship the split arrays, so the same coexistence check the matrix gets applies here too.
namespace {
const uint16_t kKernLeftCps[] = {0x54, 0x6F};
const uint8_t kKernLeftIds[] = {1, 2};
const uint16_t kKernRightCps[] = {0x61, 0x6F};
const uint8_t kKernRightIds[] = {1, 2};

EpdFontData makeSplitClassFontData() {
  EpdFontData d = kTestFontData;
  d.kernLeftClasses = nullptr;  // force the split path
  d.kernRightClasses = nullptr;
  d.kernLeftCodepoints = kKernLeftCps;
  d.kernLeftClassIds = kKernLeftIds;
  d.kernRightCodepoints = kKernRightCps;
  d.kernRightClassIds = kKernRightIds;
  return d;
}
}  // namespace

TEST(EpdFont, KernSplitClassMapMatchesPacked) {
  const EpdFontData splitData = makeSplitClassFontData();
  EpdFont split(&splitData);
  for (const uint32_t left : {'T', 'a', 'o', 'x', 'z'}) {
    for (const uint32_t right : {'T', 'a', 'o', 'x', 'z'}) {
      EXPECT_EQ(split.getKerning(left, right), testFont().getKerning(left, right))
          << "pair " << static_cast<char>(left) << static_cast<char>(right);
    }
  }
}

TEST(EpdFont, KernSplitClassMapWithSparseMatrix) {
  // The combination the built-in fonts actually ship: split class maps AND a sparse matrix.
  EpdFontData d = makeSplitClassFontData();
  d.kernMatrix = nullptr;
  d.kernRowOffsets = kKernRowOffsetsFull;
  d.kernSparseCols = kKernSparseColsFull;
  d.kernSparseValues = kKernSparseValuesFull;
  EpdFont shipped(&d);

  EXPECT_EQ(shipped.getKerning('T', 'a'), -5);
  EXPECT_EQ(shipped.getKerning('T', 'o'), -7);
  EXPECT_EQ(shipped.getKerning('o', 'a'), -2);
  EXPECT_EQ(shipped.getKerning('o', 'o'), -3);
  EXPECT_EQ(shipped.getKerning('a', 'o'), 0);  // no left class
  EXPECT_EQ(shipped.getKerning('T', 'x'), 0);  // no right class
}

TEST(EpdFont, KernLookupEmptyRowIsZero) {
  // Left class 1 stores nothing (offsets 0,0) — an empty range must not read past its row.
  static const uint16_t rowOffsets[] = {0, 0, 1};
  static const uint8_t cols[] = {0};
  static const int8_t values[] = {-2};
  const EpdFontData sparseData = makeSparseFontData(rowOffsets, cols, values);
  EpdFont sparse(&sparseData);

  EXPECT_EQ(sparse.getKerning('T', 'a'), 0);
  EXPECT_EQ(sparse.getKerning('T', 'o'), 0);
  EXPECT_EQ(sparse.getKerning('o', 'a'), -2);
}

TEST(EpdFont, GlyphLookup) {
  EpdGlyph scratch;
  ASSERT_NE(testFont().getGlyph('T', scratch), nullptr);
  ASSERT_NE(testFont().getGlyph('a', scratch), nullptr);
  ASSERT_NE(testFont().getGlyph('o', scratch), nullptr);
  ASSERT_NE(testFont().getGlyph('x', scratch), nullptr);
  EXPECT_EQ(testFont().getGlyph('T', scratch)->advanceX, 137);
  EXPECT_EQ(testFont().getGlyph('a', scratch)->advanceX, 130);
  EXPECT_EQ(testFont().getGlyph('o', scratch)->advanceX, 145);
  EXPECT_EQ(testFont().getGlyph('x', scratch)->advanceX, 136);

  // No U+FFFD in font, so unknown codepoints return nullptr
  EXPECT_EQ(testFont().getGlyph('Z', scratch), nullptr);
  EXPECT_EQ(testFont().getGlyph('b', scratch), nullptr);
}

// Known-value regression tests.  Expected widths are computed by hand using
// differential rounding.  If someone reverts to absolute snapping, specific
// test cases will fail.
//
// Layout trace for each string (all glyphs have left=0):
//   width = max glyph right edge = lastBaseX + glyph.width
//
// Differential step from glyph A to glyph B:
//   step = fp4::toPixel(advanceA + kern(A,B))
TEST(EpdFont, KnownWidths) {
  // "o": single glyph at x=0, width=8 -> w = 0 + 8 = 8
  EXPECT_EQ(textWidth("o"), 8);

  // "oo": step = toPixel(145 + (-3)) = toPixel(142) = 9
  //   o1 at 0, o2 at 9.  w = 9 + 8 = 17
  EXPECT_EQ(textWidth("oo"), 17);

  // "ooo": two steps of 9 -> o3 at 18, w = 18 + 8 = 26
  EXPECT_EQ(textWidth("ooo"), 26);

  // "To": step = toPixel(137 + (-7)) = 8 -> o at 8, w = 8 + 8 = 16
  EXPECT_EQ(textWidth("To"), 16);

  // "Ta": step = toPixel(137 + (-5)) = 8 -> a at 8, w = 8 + 7 = 15
  EXPECT_EQ(textWidth("Ta"), 15);

  // "oa": step = toPixel(145 + (-2)) = 9 -> a at 9, w = 9 + 7 = 16
  EXPECT_EQ(textWidth("oa"), 16);

  // "Too": T at 0, o1 at 8 (T->o step), o2 at 17 (o->o step). w = 17 + 8 = 25
  EXPECT_EQ(textWidth("Too"), 25);

  // "xo": step = toPixel(136 + 0) = 9 (no kern: x has no left class)
  //   x at 0, o at 9.  w = 9 + 8 = 17
  EXPECT_EQ(textWidth("xo"), 17);
}

// "oo" pair consistency: the pixel gap between two o's must be the same
// regardless of what prefix precedes them.  This is THE key property of
// differential rounding.  With absolute snapping, "xoo" would produce a
// different oo gap than "oo" because 'x' advance (136 FP) puts the first
// 'o' at fractional phase 8, crossing the rounding boundary differently.
TEST(EpdFont, PairConsistencyViaFont) {
  // The oo gap = width(prefix + "oo") - width(prefix + "o")
  // This isolates the pixel distance contributed by the second 'o'.
  const int oo_gap_bare = textWidth("oo") - textWidth("o");
  const int oo_gap_after_x = textWidth("xoo") - textWidth("xo");
  const int oo_gap_after_T = textWidth("Too") - textWidth("To");
  const int oo_gap_after_o = textWidth("ooo") - textWidth("oo");

  EXPECT_EQ(oo_gap_after_x, oo_gap_bare);
  EXPECT_EQ(oo_gap_after_T, oo_gap_bare);
  EXPECT_EQ(oo_gap_after_o, oo_gap_bare);
}

// Null-glyph handling: when a codepoint has no glyph (and no replacement
// glyph), the pending advance from the previous glyph must still be flushed.
// Without the flush fix, the glyph after the null would overlap the one before.
TEST(EpdFont, NullGlyphAdvancePreserved) {
  // 'Z' (0x5A) is not in our font and there's no U+FFFD, so getGlyph returns null.
  // "oZo" should lay out as: o1 at 0, Z skipped (advance flushed), o2 at 9.
  //   toPixel(145) = 9 (o's advance, no kern since Z resets prevCp).
  //   w = 9 + 8 = 17
  EXPECT_EQ(textWidth("oZo"), 17);

  // Multi-null: "oZZo" -- two consecutive nulls, advance still preserved.
  EXPECT_EQ(textWidth("oZZo"), 17);

  // Null at start: "Zo" -- no pending advance to flush, o renders at 0.
  EXPECT_EQ(textWidth("Zo"), 8);
}

TEST(EpdFont, HeightCalculation) {
  // 'T' is tallest: top=12, height=12 -> extent [0, 12)
  // 'o' and 'a': top=8, height=8 -> extent [0, 8)
  EXPECT_EQ(textHeight("o"), 8);
  EXPECT_EQ(textHeight("T"), 12);
  EXPECT_EQ(textHeight("To"), 12);
  EXPECT_EQ(textHeight("oo"), 8);
}

TEST(EpdFont, MissingSolidSymbolsHaveVisibleBounds) {
  // No M or replacement glyph: the fallback uses 3/4 of the 12px ascender.
  EXPECT_EQ(textWidth("█"), 9);
  EXPECT_EQ(textHeight("█"), 12);
  EXPECT_EQ(textWidth("███"), 27);
  EXPECT_EQ(textWidth("■"), 8);
  EXPECT_EQ(textHeight("■"), 10);
  EXPECT_EQ(textWidth("o█o"), 26);
}

TEST(EpdFont, SolidSymbolsUseEmAdvanceAndKeepRealGlyphs) {
  const EpdGlyph glyphs[] = {{10, 12, 168, 0, 12, 0, 0}, {3, 4, 64, 1, 4, 1, 0}};
  const EpdUnicodeInterval intervals[] = {{'M', 'M', 0}, {0x25A0, 0x25A0, 1}};
  EpdFontData data{};
  data.glyph = glyphs;
  data.intervals = intervals;
  data.intervalCount = 2;
  data.ascender = 12;
  const EpdFont font(&data);
  EpdGlyph fallback;
  const auto* block = font.getGlyphMetrics(0x2588, fallback);
  ASSERT_EQ(block, &fallback);
  EXPECT_EQ(block->advanceX, 168);
  EXPECT_EQ(block->width, 11);
  EXPECT_EQ(block->height, 12);
  EXPECT_EQ(font.getGlyphMetrics(0x25A0, fallback), &glyphs[1]);
}

TEST(EpdFont, SolidFallbackOverridesReplacementGlyph) {
  const EpdGlyph replacement{2, 3, 32, 0, 3, 1, 0};
  const EpdUnicodeInterval interval{0xFFFD, 0xFFFD, 0};
  EpdFontData data{};
  data.glyph = &replacement;
  data.intervals = &interval;
  data.intervalCount = 1;
  data.ascender = 12;
  const EpdFont font(&data);
  EpdGlyph fallback;
  EXPECT_EQ(font.getGlyphMetrics(0x2588, fallback), &fallback);
  EXPECT_EQ(fallback.advanceX, fp4::fromPixel(9));
  EXPECT_EQ(fallback.width, 9);
  EXPECT_EQ(fallback.height, 12);
  EXPECT_EQ(font.getGlyphMetrics('Z', fallback), &replacement);
}

TEST(EpdFont, SolidSymbolsRespectOnDemandFontCoverage) {
  const EpdGlyph realBlock{7, 9, 112, 0, 9, 1, 0};
  EpdFontData data{};
  data.ascender = 12;
  data.glyphMissCtx = const_cast<EpdGlyph*>(&realBlock);
  data.coverageHandler = [](void*, uint32_t cp) { return cp == 0x2588; };
  data.glyphMissHandler = [](void* ctx, uint32_t cp) -> const EpdGlyph* {
    return cp == 0x2588 ? static_cast<const EpdGlyph*>(ctx) : nullptr;
  };
  const EpdFont font(&data);
  EpdGlyph fallback;
  EXPECT_EQ(font.getGlyphMetrics(0x2588, fallback), &realBlock);
  EXPECT_EQ(font.getGlyphMetrics(0x25A0, fallback), &fallback);
}

TEST(EpdFont, EmptyFontStillMeasuresSolidSymbols) {
  const EpdFontData data{};
  const EpdFont font(&data);
  int width, height;
  font.getTextDimensions("██", &width, &height);
  EXPECT_EQ(width, 12);
  EXPECT_EQ(height, 8);
}

TEST(EpdFont, MissingTurnedCommaUsesQuoteAndNativeGlyphWins) {
  EpdGlyph scratch;
  const EpdGlyph glyphs[] = {{3, 5, 64, 0, 8, 1, 0}, {4, 6, 80, 0, 9, 1, 1}};
  const EpdUnicodeInterval intervals[] = {{0x02BB, 0x02BB, 0}, {0x2018, 0x2018, 1}};
  EpdFontData data{};
  data.glyph = glyphs;
  data.intervals = intervals + 1;
  data.intervalCount = 1;
  const EpdFont font(&data);
  EXPECT_EQ(font.getGlyph(0x02BB, scratch), &glyphs[1]);
  data.intervals = intervals;
  data.intervalCount = 2;
  EXPECT_EQ(font.getGlyph(0x02BB, scratch), &glyphs[0]);
}

TEST(UiFontFallback, MixesGlyphsAndOmitsUnsupportedCharacters) {
  EpdFontData customData = kTestFontData;
  customData.intervals = kIntervals + 1;
  customData.intervalCount = 1;  // Only 'a'.
  EpdFont custom(&customData);
  EpdFontFamily builtin(10, &testFont());
  EpdFontFamily family(10, &custom);
  family.setGlyphFallback(&builtin);

  EpdGlyph solid;
  GlyphBitmapSource source;
  EXPECT_EQ(family.getGlyphMetrics('T', solid, EpdFontFamily::REGULAR, &source), &kGlyphs[0]);
  EXPECT_EQ(source.font, &kTestFontData);
  EXPECT_EQ(family.getGlyphMetrics('a', solid, EpdFontFamily::REGULAR, &source), &kGlyphs[1]);
  EXPECT_EQ(source.font, &customData);
  EXPECT_EQ(family.getGlyphMetrics('?', solid), nullptr);
  EXPECT_EQ(family.getKerning('T', 'a'), 0);
  int width = 0;
  int height = 0;
  family.getTextDimensions("T?a", &width, &height);
  EXPECT_EQ(width, fp4::toPixel(kGlyphs[0].advanceX) + kGlyphs[1].width);
  EXPECT_EQ(height, kGlyphs[0].height);
}

TEST(BookFontFallback, DrawsReplacementGlyphWhenBothFontsMiss) {
  static constexpr EpdGlyph glyphs[] = {
      {8, 10, fp4::fromPixel(9), 0, 10, 0, 0},  // 'T'
      {6, 8, fp4::fromPixel(7), 0, 8, 0, 0},    // 'a'
      {7, 9, fp4::fromPixel(8), 0, 9, 0, 0},    // U+FFFD
  };
  static constexpr EpdUnicodeInterval builtinIntervals[] = {
      {'T', 'T', 0}, {0x2588, 0x2588, 0}, {REPLACEMENT_GLYPH, REPLACEMENT_GLYPH, 2}};
  static constexpr EpdUnicodeInterval customIntervals[] = {{'a', 'a', 1}};
  EpdFontData builtinData = kTestFontData;
  builtinData.glyph = glyphs;
  builtinData.intervals = builtinIntervals;
  builtinData.intervalCount = 3;
  EpdFontData customData = kTestFontData;
  customData.glyph = glyphs;
  customData.intervals = customIntervals;
  customData.intervalCount = 1;

  EpdFont builtinFace(&builtinData);
  EpdFont customFace(&customData);
  EpdFontFamily builtin(10, &builtinFace);
  EpdFontFamily family(10, &customFace);
  family.setGlyphFallback(&builtin, /*omitMissing=*/false);

  EpdGlyph scratch;
  GlyphBitmapSource source;
  EXPECT_EQ(family.getGlyphMetrics('?', scratch, EpdFontFamily::REGULAR, &source), &glyphs[2]);
  EXPECT_EQ(source.font, &builtinData);
  // A real fallback block wins; a block neither font has is synthesized, not replaced.
  EXPECT_EQ(family.getGlyphMetrics(0x2588, scratch, EpdFontFamily::REGULAR, &source), &glyphs[0]);
  ASSERT_EQ(family.getGlyphMetrics(0x25A0, scratch, EpdFontFamily::REGULAR, &source), &scratch);
  EXPECT_EQ(source.index, GlyphBitmapSource::SOLID);
  EXPECT_EQ(source.font, &customData);
  int width = 0;
  int height = 0;
  family.getTextDimensions("T?a", &width, &height);
  EXPECT_EQ(width, fp4::toPixel(glyphs[0].advanceX) + fp4::toPixel(glyphs[2].advanceX) + glyphs[1].width);
  EXPECT_EQ(height, glyphs[0].height);
}

TEST(UiFontFallback, SwitchesToBuiltinsWhenGlyphLoadFails) {
  EpdFontData customData = kTestFontData;
  customData.ascender = 20;
  EpdFont custom(&customData);
  EpdFontFamily builtin(10, &testFont());
  EpdFontFamily family(10, &custom);
  std::atomic<bool> failed = false;
  family.setGlyphFallback(&builtin);
  family.setGlyphLoadFailureFlag(&failed);
  EXPECT_EQ(family.getData(), &customData);
  failed = true;
  EXPECT_EQ(family.getData(), &kTestFontData);
  EpdGlyph solid;
  GlyphBitmapSource source;
  EXPECT_EQ(family.getGlyphMetrics('a', solid, EpdFontFamily::REGULAR, &source), &kGlyphs[1]);
  EXPECT_EQ(source.font, &kTestFontData);
  EXPECT_EQ(family.getGlyphMetrics('?', solid), nullptr);
}

TEST(CompactGlyphs, NativeBitmapAndSyntheticSolidHaveDistinctSources) {
  const EpdBuiltinGlyph glyphs[] = {{1, 1, 16, 0, 1, 0}, {9, 3, 147, -2, 7, 531}};
  const EpdUnicodeInterval intervals[] = {{'M', 'M', 0}, {0x25A0, 0x25A0, 1}};
  EpdFontData data{};
  data.builtinGlyphs = glyphs;
  data.intervals = intervals;
  data.intervalCount = 2;
  data.is2Bit = true;
  EpdFont font(&data);
  EpdFontFamily family(12, &font);
  EpdGlyph scratch;
  GlyphBitmapSource source;
  ASSERT_EQ(family.getGlyphMetrics(0x25A0, scratch, EpdFontFamily::REGULAR, &source), &scratch);
  EXPECT_EQ(source.font, &data);
  EXPECT_EQ(source.index, 1u);
  EXPECT_EQ(scratch.dataLength, 7);
  EXPECT_EQ(scratch.dataOffset, 531u);
  EXPECT_EQ(scratch.left, -2);
  ASSERT_EQ(family.getGlyphMetrics(0x2588, scratch, EpdFontFamily::REGULAR, &source), &scratch);
  EXPECT_EQ(source.index, GlyphBitmapSource::SOLID);
  EXPECT_EQ(scratch.dataLength, 0);
}
