#include <GfxRenderer.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cstdio>
#include <memory>
#include <string>
#include <tuple>
#include <vector>

#include "blocks/TextBlock.h"
#include "test/ScopedTempDir.h"

namespace {

std::unique_ptr<TextBlock> roundTrip(const TextBlock& block, const char* name) {
  const ScopedTempDir tempDir;
  const auto path = tempDir.path() / name;
  {
    HalFile out;
    EXPECT_TRUE(out.open(path.c_str(), "wb"));
    serialization::BufferedFileWriter buffered(out, 512);
    EXPECT_TRUE(block.serialize(buffered));
    EXPECT_TRUE(buffered.flush());
  }
  HalFile in;
  EXPECT_TRUE(in.open(path.c_str(), "rb"));
  return TextBlock::deserialize(in);
}

// A shaped word as the renderer stores it: arbitrary bytes that are not the logical text.
const std::string kShaped = "\xF3\xBE\x80\x80\xF3\xB0\x80\x96";

}  // namespace

TEST(TextBlockDisplay, KeepsLogicalAndDisplayTextApart) {
  const std::vector<std::string> words = {"hello", "\xE0\xA6\x95\xE0\xA6\xBF", "world"};  // hello কি world
  const std::vector<std::string> display = {"", kShaped, ""};
  TextBlock block(words, {0, 50, 90}, {EpdFontFamily::REGULAR, EpdFontFamily::BOLD, EpdFontFamily::REGULAR}, {},
                  BlockStyle(), {}, {}, {}, UINT16_MAX, display);
  ASSERT_TRUE(block.valid());
  EXPECT_STREQ(block.wordText(1), words[1].c_str());
  EXPECT_EQ(block.displayForm(1), kShaped);
  EXPECT_EQ(block.displayForm(0), nullptr);  // no display form: draws the text itself
  EXPECT_EQ(block.displayForm(2), nullptr);

  const auto restored = roundTrip(block, "display.bin");
  ASSERT_NE(restored, nullptr);
  ASSERT_EQ(restored->wordCount(), 3);
  for (uint16_t i = 0; i < 3; i++) {
    EXPECT_STREQ(restored->wordText(i), words[i].c_str());
    EXPECT_STREQ(restored->displayForm(i), block.displayForm(i));
    EXPECT_EQ(restored->wordXpos(i), block.wordXpos(i));
    EXPECT_EQ(restored->wordStyle(i), block.wordStyle(i));
  }
}

TEST(TextBlockDisplay, LinesWithoutComplexScriptStoreNoDisplayRegion) {
  const std::vector<std::string> words = {"plain", "line"};
  TextBlock block(words, {0, 40}, {EpdFontFamily::REGULAR, EpdFontFamily::REGULAR}, {});
  ASSERT_TRUE(block.valid());
  const auto restored = roundTrip(block, "plain.bin");
  ASSERT_NE(restored, nullptr);
  EXPECT_EQ(restored->displayForm(0), nullptr);
  EXPECT_EQ(restored->displayForm(1), nullptr);
}

TEST(TextBlockDisplay, RoundTripsTheHeadingFlag) {
  for (const bool heading : {false, true}) {
    BlockStyle style;
    style.isHeading = heading;
    const auto restored = roundTrip(TextBlock({"Title"}, {0}, {EpdFontFamily::REGULAR}, {}, style), "heading.bin");
    ASSERT_NE(restored, nullptr);
    EXPECT_EQ(restored->getBlockStyle().isHeading, heading);
  }
}

TEST(TextBlockDisplay, RejectsACorruptDisplayOffset) {
  const std::vector<std::string> words = {"\xE0\xA6\x95", "\xE0\xA6\x96"};
  TextBlock block(words, {0, 20}, {EpdFontFamily::REGULAR, EpdFontFamily::REGULAR}, {}, BlockStyle(), {}, {}, {},
                  UINT16_MAX, {kShaped, kShaped});
  const ScopedTempDir tempDir;
  const auto path = tempDir.path() / "corrupt.bin";
  {
    HalFile out;
    ASSERT_TRUE(out.open(path.c_str(), "wb"));
    serialization::BufferedFileWriter buffered(out, 512);
    ASSERT_TRUE(block.serialize(buffered));
    ASSERT_TRUE(buffered.flush());
  }
  // Header: wordCount(2) flags(1) textBytes(2) paragraphStartWord(2) displayBytes(2); then
  // sourceRanges[2], textOff[2], xpos[2], displayOff[2].
  std::FILE* f = std::fopen(path.c_str(), "r+b");
  ASSERT_NE(f, nullptr);
  const long displayOff1 = 9 + 2 * 8 + 2 * 2 + 2 * 2 + 2;
  std::fseek(f, displayOff1, SEEK_SET);
  const uint8_t bad[2] = {3, 0};  // points into the middle of the first entry
  std::fwrite(bad, 1, 2, f);
  std::fclose(f);

  HalFile in;
  ASSERT_TRUE(in.open(path.c_str(), "rb"));
  EXPECT_EQ(TextBlock::deserialize(in), nullptr);
}

TEST(TextBlockDisplay, ComplexScriptLineWithNothingToRedrawRoundTrips) {
  // An Indic line whose words all draw as their own text (unshaped, with no
  // vowel sign to reorder): the display vector exists but every entry is empty.
  const std::vector<std::string> words = {"\xE0\xA4\x95\xE0\xA5\x80", "\xE0\xA4\xB9\xE0\xA5\x88"};  // की है
  TextBlock block(words, {0, 30}, {EpdFontFamily::REGULAR, EpdFontFamily::REGULAR}, {}, BlockStyle(), {}, {}, {},
                  UINT16_MAX, {"", ""});
  ASSERT_TRUE(block.valid());
  const auto restored = roundTrip(block, "empty-display.bin");
  ASSERT_NE(restored, nullptr) << "a line with no display forms must not store an empty display region";
  EXPECT_EQ(restored->displayForm(0), nullptr);
  EXPECT_EQ(restored->displayForm(1), nullptr);
}

TEST(TextBlockDisplay, FocusSplitWordsDrawTheirLogicalText) {
  // A corrupt cache can pair a focus boundary with a display form shorter than
  // the boundary; the split must still index the logical text.
  const std::vector<std::string> words = {"abcdef"};
  TextBlock block(words, {0}, {EpdFontFamily::REGULAR}, {3}, BlockStyle(), {}, {}, {}, UINT16_MAX, {"x"});
  ASSERT_TRUE(block.valid());
  GfxRenderer renderer;
  block.render(renderer, 0, 0, 0);
  ASSERT_EQ(renderer.textDraws.size(), 2u);
  EXPECT_EQ(renderer.textDraws[0].text, "abc");
  EXPECT_EQ(renderer.textDraws[1].text, "def");
}

TEST(TextBlockDisplay, RenderDrawsTheStoredDisplayForm) {
  const std::vector<std::string> words = {"hello", "\xE0\xA6\x95\xE0\xA6\xBF"};
  TextBlock block(words, {0, 50}, {EpdFontFamily::REGULAR, EpdFontFamily::REGULAR}, {}, BlockStyle(), {}, {}, {},
                  UINT16_MAX, {"", kShaped});
  ASSERT_TRUE(block.valid());
  GfxRenderer renderer;
  block.render(renderer, 0, 0, 0);
  ASSERT_EQ(renderer.textDraws.size(), 2u);
  EXPECT_EQ(renderer.textDraws[0].text, "hello");
  EXPECT_EQ(renderer.textDraws[1].text, kShaped);
}

// Gray strip passes skip a line whose ink cannot reach the active band. The
// fixture ascender is 12 px, so a line at y=100 can ink from y=87 (a raised
// combining mark: ascender + MIN_GAP_PX above the top) down to y=124.
TEST(TextBlockDisplay, StripPassSkipsAnOutOfBandLine) {
  TextBlock block({"word"}, {0}, {EpdFontFamily::REGULAR}, {});
  ASSERT_TRUE(block.valid());
  GfxRenderer renderer;
  renderer.strip = GfxRenderer::StripBand{0, 300, 480, 340};
  block.render(renderer, 0, 0, 100);
  EXPECT_TRUE(renderer.textDraws.empty());
}

TEST(TextBlockDisplay, StripPassDrawsALineWhoseRaisedMarksReachTheBand) {
  TextBlock block({"word"}, {0}, {EpdFontFamily::REGULAR}, {});
  ASSERT_TRUE(block.valid());
  GfxRenderer renderer;
  renderer.strip = GfxRenderer::StripBand{0, 80, 480, 88};
  block.render(renderer, 0, 0, 100);
  EXPECT_EQ(renderer.textDraws.size(), 1u);
}

TEST(TextBlockDisplay, StripPassDrawsHangingIndentInkLeftOfTheBlock) {
  // A negative text-indent puts the first word left of the block's x; in
  // portrait the bands run along logical X.
  TextBlock block({"word"}, {-20}, {EpdFontFamily::REGULAR}, {});
  ASSERT_TRUE(block.valid());
  GfxRenderer renderer;
  renderer.strip = GfxRenderer::StripBand{0, 0, 10, 800};
  block.render(renderer, 0, 20, 100);
  EXPECT_EQ(renderer.textDraws.size(), 1u);
}

TEST(TextBlockDisplay, FocusSplitFollowsTheDrawnWidthOfTheFirstRun) {
  GfxRenderer renderer;
  renderer.renderedKerning = -3;  // layout does not see it, as with .cpfont fonts
  TextBlock ltr({"Valor"}, {0}, {EpdFontFamily::REGULAR}, {2});
  ltr.render(renderer, 0, 0, 100);
  ASSERT_EQ(renderer.textDraws.size(), 2u);
  EXPECT_EQ(renderer.textDraws[1].text, "lor");
  EXPECT_EQ(renderer.textDraws[1].x, 2 * 8 - 2 * 3);  // V-a and a-l are kerned

  renderer.textDraws.clear();
  TextBlock rtl({"שלום"}, {0}, {EpdFontFamily::REGULAR}, {2});
  rtl.render(renderer, 0, 0, 100);
  ASSERT_EQ(renderer.textDraws.size(), 2u);
  EXPECT_EQ(renderer.textDraws[0].text, "ש");
  EXPECT_EQ(renderer.textDraws[0].x, 3 * 8 - 3 * 3);
}

TEST(TextBlockDisplay, FontScanRecordsBothSidesOfTheFocusKerningPair) {
  GfxRenderer renderer;
  renderer.scanning = true;
  const auto recorded = [&renderer](const char* text, const EpdFontFamily::Style style) {
    return std::any_of(renderer.textDraws.begin(), renderer.textDraws.end(),
                       [&](const auto& draw) { return draw.text == text && draw.style == style; });
  };
  TextBlock valor({"Valor"}, {0}, {EpdFontFamily::REGULAR}, {2});
  valor.render(renderer, 0, 0, 100);
  EXPECT_TRUE(recorded("l", EpdFontFamily::BOLD));
  // The suffix can start with a ligature of up to three letters.
  TextBlock ltr({"office"}, {0}, {EpdFontFamily::REGULAR}, {1});
  ltr.render(renderer, 0, 0, 100);
  EXPECT_TRUE(recorded("ffi", EpdFontFamily::BOLD));
  TextBlock rtl({"שלום"}, {0}, {EpdFontFamily::REGULAR}, {2});
  rtl.render(renderer, 0, 0, 100);
  EXPECT_TRUE(recorded("ש", EpdFontFamily::REGULAR));
}

class TextBlockDisplayLayout : public testing::TestWithParam<std::tuple<uint16_t, bool>> {};

TEST_P(TextBlockDisplayLayout, RoundTripsDisplayFormsWithOptionalFocusArrays) {
  const auto [count, hasFocus] = GetParam();
  const std::vector<std::string> words(count, "abcdef");
  std::vector<std::string> display(count);
  std::vector<int16_t> positions(count);
  const std::vector<EpdFontFamily::Style> styles(count, EpdFontFamily::BOLD);
  const std::vector<uint8_t> boundaries(hasFocus ? count : 0, 0);
  for (uint16_t i = 0; i < count; ++i) {
    if (i % 2 == 0) display[i] = kShaped + std::to_string(i);
    positions[i] = i * 20;
  }
  TextBlock block(words, positions, styles, boundaries, BlockStyle(), {}, {}, {}, UINT16_MAX, display);
  ASSERT_TRUE(block.valid());
  const std::string name = "display-layout-" + std::to_string(count) + (hasFocus ? "-focus.bin" : ".bin");
  const auto restored = roundTrip(block, name.c_str());
  ASSERT_NE(restored, nullptr);
  ASSERT_EQ(restored->wordCount(), count);
  for (const TextBlock* candidate : {&block, restored.get()}) {
    for (uint16_t i = 0; i < count; ++i) {
      EXPECT_STREQ(candidate->wordText(i), words[i].c_str());
      EXPECT_STREQ(candidate->displayForm(i), display[i].empty() ? nullptr : display[i].c_str());
      EXPECT_EQ(candidate->wordXpos(i), positions[i]);
      EXPECT_EQ(candidate->wordStyle(i), styles[i]);
      EXPECT_EQ(candidate->focusBoundary(i), 0);
    }
  }
}

INSTANTIATE_TEST_SUITE_P(WordCounts, TextBlockDisplayLayout,
                         testing::Combine(testing::Values<uint16_t>(1, 2, 3, 4), testing::Bool()));
