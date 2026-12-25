#include <BuiltinFonts.h>
#include <EpdFont.h>
#include <FontScratch.h>
#include <HalMemory.h>
#include <gtest/gtest.h>

#include <cstring>
#include <string>
#include <vector>

namespace {
using Style = EpdFontFamily::Style;

class BuiltinFontsTest : public ::testing::Test {
 protected:
  FontScratch scratch;
  void SetUp() override { builtinFonts::setScratch(&scratch); }
  void TearDown() override {
    builtinFonts::endPage();
    builtinFonts::setLanguage({});
    builtinFonts::setScratch(nullptr);
    HalMemory::internalHeap = {};
  }

  // Bitmap bytes of one character, empty when it has none.
  static std::vector<uint8_t> draw(const EpdFontData* data, const uint32_t codepoint) {
    const EpdFont font(data);
    EpdGlyph decoded{};
    const auto* glyph = font.getGlyph(codepoint, decoded);
    if (!glyph) return {};
    const auto* pixels = data->vectorBitmapHandler(data->glyphMissCtx, glyph);
    return pixels ? std::vector<uint8_t>(pixels, pixels + glyph->dataLength) : std::vector<uint8_t>{};
  }
};

TEST_F(BuiltinFontsTest, EverySizeAndStyleDrawsLetters) {
  for (const bool serif : {false, true}) {
    int previousHeight = 0;
    for (uint8_t points = builtinFonts::MIN_POINT_SIZE; points <= builtinFonts::MAX_POINT_SIZE; ++points) {
      const auto family = builtinFonts::readerFamily(serif, points);
      for (const Style style : {EpdFontFamily::REGULAR, EpdFontFamily::BOLD, EpdFontFamily::ITALIC}) {
        const auto* data = family.getData(style);
        ASSERT_TRUE(builtinFonts::isBuiltin(data));
        for (const uint32_t cp : {0x41u, 0x67u, 0xE9u, 0x416u, 0x3A9u}) {
          EXPECT_FALSE(draw(data, cp).empty()) << serif << " " << int(points) << " " << int(style) << " " << cp;
        }
      }
      const auto* regular = family.getData(EpdFontFamily::REGULAR);
      EXPECT_GT(regular->advanceY, previousHeight);
      previousHeight = regular->advanceY;
      EXPECT_NE(draw(regular, 'g'), draw(family.getData(EpdFontFamily::BOLD), 'g'));
    }
  }
  // Without Serif, both choices draw Sans.
  EXPECT_EQ(draw(builtinFonts::readerFamily(false, 14).getData(EpdFontFamily::REGULAR), 'g') !=
                draw(builtinFonts::readerFamily(true, 14).getData(EpdFontFamily::REGULAR), 'g'),
            builtinFonts::HAS_SERIF);
}

TEST_F(BuiltinFontsTest, GlyphsMatchWithAndWithoutWorkingMemory) {
  const auto* data = builtinFonts::readerFamily(false, 15).getData(EpdFontFamily::REGULAR);
  for (const uint32_t cp : {0x51u, 0x6587u, 0xAC01u, 0x915u, 0x623u}) {
    builtinFonts::setScratch(&scratch);
    builtinFonts::beginPage();
    const auto drawn = draw(data, cp);
    ASSERT_FALSE(drawn.empty()) << cp;
    EXPECT_EQ(draw(data, cp), drawn) << cp;  // from the cache
    builtinFonts::endPage();
    HalMemory::internalHeap = {40000, 20000};  // Too little for the cache
    builtinFonts::beginPage();
    EXPECT_EQ(draw(data, cp), drawn) << cp;
    builtinFonts::endPage();
    HalMemory::internalHeap = {};
    builtinFonts::setScratch(nullptr);
    EXPECT_EQ(draw(data, cp), drawn) << cp;
  }
}

TEST_F(BuiltinFontsTest, HanFollowsTheBookLanguage) {
  const auto* data = builtinFonts::readerFamily(false, 14).getData(EpdFontFamily::REGULAR);
  builtinFonts::beginPage();
  const auto simplified = draw(data, 0x76F4);
  builtinFonts::setLanguage("ja-JP");
  const auto japanese = draw(data, 0x76F4);
  EXPECT_NE(simplified, japanese);
  builtinFonts::setLanguage({});
  EXPECT_EQ(draw(data, 0x76F4), simplified);
}

TEST_F(BuiltinFontsTest, HanWithoutADrawingLeavesTheCharacterToOtherFonts) {
  const EpdFont font(builtinFonts::readerFamily(false, 14).getData(EpdFontFamily::REGULAR));
  EXPECT_TRUE(font.hasCodepoint(0x4E00));
  EXPECT_TRUE(font.hasCodepoint(0xAC00));
  EXPECT_FALSE(font.hasCodepoint(0x9F98));

  // With no other font it still keeps its place on the line, as a box.
  EpdGlyph decoded{};
  const auto* glyph = font.getGlyph(0x9F98, decoded);
  ASSERT_NE(glyph, nullptr);
  EXPECT_GT(glyph->advanceX, 0);
  EXPECT_FALSE(draw(font.data, 0x9F98).empty());
}

TEST_F(BuiltinFontsTest, KerningAndLigaturesWork) {
  for (const bool serif : {false, true}) {
    const EpdFont font(builtinFonts::readerFamily(serif, 18).getData(EpdFontFamily::REGULAR));
    EXPECT_LT(font.getKerning('A', 'V'), 0);
    EXPECT_EQ(font.getKerning('n', 'n'), 0);
    EXPECT_NE(font.getLigature('f', 'i'), 0u);
  }
}

TEST_F(BuiltinFontsTest, ShapesComplexScripts) {
  const auto* data = builtinFonts::readerFamily(false, 14).getData(EpdFontFamily::REGULAR);
  for (const char* text : {"\u0E19\u0E49\u0E33", "\u0939\u093F\u0928\u094D\u0926\u0940", "\u0B95\u0BCA"}) {
    const bool indic = text[1] != '\xB8';
    if (indic && !FREEINK_NOTO_INDIC) {
      EXPECT_FALSE(EpdFont(data).hasCodepoint(0x0939));
      EXPECT_FALSE(EpdFont(data).hasCodepoint(0x0B95));
      break;
    }
    std::string shaped;
    EXPECT_TRUE(data->shapeHandler(data->glyphMissCtx, text, &shaped)) << text;
    EXPECT_FALSE(shaped.empty());
    EXPECT_NE(shaped, text);
  }
}

TEST_F(BuiltinFontsTest, MenuFontsShareLineMetrics) {
  for (const bool serif : {false, true}) {
    EXPECT_EQ(builtinFonts::uiFamily(serif, 8).getData(EpdFontFamily::REGULAR)->advanceY, 20);
    EXPECT_EQ(builtinFonts::uiFamily(serif, 10).getData(EpdFontFamily::REGULAR)->advanceY, 25);
    EXPECT_EQ(builtinFonts::uiFamily(serif, 12).getData(EpdFontFamily::BOLD)->advanceY, 30);
  }
  for (const uint8_t points : {8, 10, 12}) {
    const auto sans = draw(builtinFonts::uiFamily(false, points).getData(EpdFontFamily::REGULAR), 'g');
    const auto serif = draw(builtinFonts::uiFamily(true, points).getData(EpdFontFamily::REGULAR), 'g');
    EXPECT_FALSE(serif.empty());
    EXPECT_EQ(sans != serif, builtinFonts::HAS_SERIF);
  }
}

TEST_F(BuiltinFontsTest, ScaledMenuFontsAreGrayAndHalfAsTallAgain) {
  for (const bool serif : {false, true}) {
    for (const uint8_t points : {8, 10, 12}) {
      const auto family = builtinFonts::scaledUiFamily(serif, points * 3 / 2);
      const auto* regular = family.getData(EpdFontFamily::REGULAR);
      EXPECT_TRUE(regular->is2Bit);
      const int menuLine = builtinFonts::uiFamily(serif, points).getData(EpdFontFamily::REGULAR)->advanceY;
      EXPECT_EQ(regular->advanceY, (menuLine * 3 + 1) / 2);
      EXPECT_NE(draw(regular, 'g'), draw(family.getData(EpdFontFamily::BOLD), 'g'));
      EXPECT_EQ(draw(regular, 'g'),
                draw(builtinFonts::readerFamily(serif, points * 3 / 2).getData(EpdFontFamily::REGULAR), 'g'));
    }
  }
}
}  // namespace
