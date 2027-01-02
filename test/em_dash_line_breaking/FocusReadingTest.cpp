#include <Epub/ParsedText.h>
#include <Epub/blocks/TextBlock.h>
#include <GfxRenderer.h>
#include <MiniBidi/BidiUtils.h>
#include <gtest/gtest.h>

#include <algorithm>

namespace {
// The runs drawn for one word, from left to right.
auto drawFocused(const char* word) {
  GfxRenderer renderer;
  BlockStyle blockStyle;
  ParsedText text(false, true, blockStyle, 0);
  text.addWord(word, EpdFontFamily::REGULAR);
  text.layoutAndExtractLines(renderer, 0, 800, [&](auto block, auto) { block->render(renderer, 0, 0, 0); }, true, 0);
  std::sort(renderer.textDraws.begin(), renderer.textDraws.end(),
            [](const auto& a, const auto& b) { return a.x < b.x; });
  return renderer.textDraws;
}
}  // namespace

TEST(FocusReading, KeepsMarksWithTheirLetter) {
  // Hebrew shin with a dagesh, a shin dot and a qamats, then lamed.
  auto draws = drawFocused("\u05E9\u05BC\u05C1\u05B8\u05DC");
  ASSERT_EQ(draws.size(), 2u);
  EXPECT_EQ(draws[0].text, "\u05DC");
  EXPECT_EQ(draws[1].text, "\u05E9\u05BC\u05C1\u05B8");
  EXPECT_TRUE(draws[1].style & EpdFontFamily::BOLD);

  // Latin letters without a composed form.
  draws = drawFocused("q\u0301rs");
  ASSERT_EQ(draws.size(), 2u);
  EXPECT_EQ(draws[0].text, "q\u0301");

  // One letter with its marks is bold as a whole.
  draws = drawFocused("\u05D1\u05BC\u05B0");
  ASSERT_EQ(draws.size(), 1u);
  EXPECT_TRUE(draws[0].style & EpdFontFamily::BOLD);
}

TEST(FocusReading, LosesNothingWhenMarksExceedTheBoldBuffer) {
  std::string word = "q";
  for (int i = 0; i < 40; ++i) word += "\u0301";
  word += "bc";
  std::string drawn;
  for (const auto& draw : drawFocused(word.c_str())) drawn += draw.text;
  EXPECT_EQ(drawn, word);
}

TEST(FocusReading, LeavesArabicWordsWhole) {
  for (const char* word : {"\u0643\u062A\u0627\u0628", "\u0643\u0650\u062A\u064E\u0627\u0628\u064C", "(\u06AF\u0644)",
                           "\u0661\u0669\u0664\u0668", "\uFEDB\uFE98\uFE8E\uFE8F"}) {
    SCOPED_TRACE(word);
    const auto draws = drawFocused(word);
    ASSERT_EQ(draws.size(), 1u);
    EXPECT_EQ(draws[0].text, word);
    EXPECT_FALSE(draws[0].style & EpdFontFamily::BOLD);
  }
}

TEST(FocusReading, PreservesLetterOrderAndRunPlacement) {
  for (const bool rtlParagraph : {false, true}) {
    for (const int8_t tracking : {0, 2}) {
      for (const bool focus : {false, true}) {
        for (const auto style : {EpdFontFamily::REGULAR, EpdFontFamily::ITALIC, EpdFontFamily::BOLD}) {
          for (const char* word : {"שלום", "בראשית", "התלמידים", "reading", "١٢٣٤"}) {
            SCOPED_TRACE(word);
            GfxRenderer renderer;
            renderer.boldGlyphAdvance = 11;
            BlockStyle blockStyle;
            blockStyle.isRtl = rtlParagraph;
            blockStyle.directionDefined = true;
            blockStyle.characterSpacing = tracking;
            ParsedText text(false, focus, blockStyle, 0);
            text.addWord(word, style);
            text.layoutAndExtractLines(
                renderer, 0, 400, [&](auto block, auto) { block->render(renderer, 0, 0, 0); }, true, tracking);
            ASSERT_FALSE(renderer.textDraws.empty());
            std::sort(renderer.textDraws.begin(), renderer.textDraws.end(),
                      [](const auto& a, const auto& b) { return a.x < b.x; });
            std::string actual;
            int nextX = renderer.textDraws.front().x;
            for (const auto& draw : renderer.textDraws) {
              EXPECT_EQ(draw.x, nextX);
              nextX += renderer.getTextAdvanceX(0, draw.text.c_str(), draw.style, tracking) + tracking;
              std::string visual;
              ASSERT_TRUE(BidiUtils::applyBidiVisual(draw.text.c_str(), visual, static_cast<int>(draw.direction)));
              actual += visual;
            }
            std::string expected;
            ASSERT_TRUE(BidiUtils::applyBidiVisual(word, expected));
            EXPECT_EQ(actual, expected);
            // Arabic digits stay whole, like Arabic words.
            if (focus && style != EpdFontFamily::BOLD && word[0] != '\xD9') {
              ASSERT_EQ(renderer.textDraws.size(), 2u);
              const bool rtlWord = BidiUtils::startsWithRtl(word);
              EXPECT_TRUE(renderer.textDraws[rtlWord ? 1 : 0].style & EpdFontFamily::BOLD);
              EXPECT_FALSE(renderer.textDraws[rtlWord ? 0 : 1].style & EpdFontFamily::BOLD);
              if (style == EpdFontFamily::ITALIC) {
                for (const auto& draw : renderer.textDraws) EXPECT_TRUE(draw.style & EpdFontFamily::ITALIC);
              }
            }
          }
        }
      }
    }
  }
}
