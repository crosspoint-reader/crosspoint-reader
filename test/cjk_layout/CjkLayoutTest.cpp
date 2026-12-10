#include <Epub/ParsedText.h>
#include <Epub/blocks/TextBlock.h>
#include <GfxRenderer.h>
#include <gtest/gtest.h>

#include <memory>
#include <string>
#include <vector>

namespace {

// Stub renderer metrics: every glyph is 8 px wide and a space is 4 px, so one CJK character is 8 px.
constexpr uint16_t VIEWPORT = 103;
constexpr uint16_t WIDE_VIEWPORT = 106;
constexpr int CELL = 8;

struct Line {
  std::vector<std::string> words;
  std::vector<int16_t> xpos;
};

struct Layout {
  GfxRenderer renderer;
  ParsedText text;
  std::vector<Line> lines;

  explicit Layout(const bool hyphenation = false, const uint8_t indentSpaces = 0,
                  const CssTextAlign alignment = CssTextAlign::Justify, const uint8_t cjkIndentCells = 0)
      : text(hyphenation, false, aligned(alignment), indentSpaces, cjkIndentCells) {}

  static BlockStyle aligned(const CssTextAlign alignment) {
    BlockStyle style;
    style.alignment = alignment;
    return style;
  }

  void add(const char* word, const EpdFontFamily::Style style = EpdFontFamily::REGULAR) { text.addWord(word, style); }

  void run(const bool includeLastLine = true, const uint16_t viewport = VIEWPORT, const int8_t characterSpacing = 0) {
    text.layoutAndExtractLines(
        renderer, 0, viewport,
        [&](std::unique_ptr<TextBlock> block, auto) {
          auto& line = lines.emplace_back();
          for (uint16_t i = 0; i < block->wordCount(); ++i) {
            line.words.emplace_back(block->wordText(i));
            line.xpos.push_back(block->wordXpos(i));
          }
        },
        includeLastLine, characterSpacing);
  }
};

// Twelve ideographs fill one 103 px line.
constexpr const char* TWELVE = "一二三四五六七八九十百千";

// x positions of `count` consecutive characters starting at character `first`.
std::vector<int16_t> cells(const int first, const size_t count, const int origin = 0, const int pitch = CELL) {
  std::vector<int16_t> result;
  for (size_t i = 0; i < count; ++i) result.push_back(static_cast<int16_t>(origin + (first + i) * pitch));
  return result;
}

}  // namespace

TEST(CjkIndent, CountsCharacters) {
  // An indent of 2 is two 8 px characters, not two 4 px spaces. Lines of characters without word
  // spaces are not stretched, so the characters stay 8 px apart.
  Layout layout(false, 0, CssTextAlign::Justify, 2);
  layout.add((std::string(TWELVE) + TWELVE).c_str());
  layout.run();
  ASSERT_GE(layout.lines.size(), 2u);
  EXPECT_EQ(layout.lines[0].xpos, cells(2, 10));
  EXPECT_EQ(layout.lines[1].xpos, cells(0, 12));
}

TEST(CjkIndent, ParagraphIndentDoesNotChangeIt) {
  // A five-space paragraph indent leaves the one-character CJK indent unchanged.
  Layout layout(false, 5, CssTextAlign::Justify, 1);
  layout.add((std::string(TWELVE) + TWELVE).c_str());
  layout.run();
  ASSERT_FALSE(layout.lines.empty());
  EXPECT_EQ(layout.lines[0].xpos.front(), CELL);
}

TEST(CjkIndent, LeavesOneCharacterOnANarrowViewport) {
  // A 30 px viewport fits 3 characters; an indent of 4 is capped at 2.
  Layout layout(false, 0, CssTextAlign::Justify, 4);
  layout.add("一二三四");
  layout.run(true, 30);
  ASSERT_EQ(layout.lines.size(), 2u);
  EXPECT_EQ(layout.lines[0].xpos, cells(2, 1));
  EXPECT_EQ(layout.lines[1].xpos, cells(0, 3));
}

TEST(CjkIndent, DisallowedLayoutKeepsTheParagraphIndentInSpaces) {
  // A table cell does not use the CJK indent: two 4 px spaces.
  Layout layout(false, 2, CssTextAlign::Justify, 3);
  layout.text.disallowCjkLayout();
  layout.add(TWELVE);
  layout.run();
  ASSERT_FALSE(layout.lines.empty());
  EXPECT_EQ(layout.lines[0].xpos.front(), 8);
}

TEST(CjkIndent, LatinParagraphKeepsTheParagraphIndentInSpaces) {
  Layout layout(false, 2, CssTextAlign::Justify, 4);
  for (const char* word : {"aaaa", "bbbb"}) layout.add(word);
  layout.run();
  ASSERT_FALSE(layout.lines.empty());
  EXPECT_EQ(layout.lines[0].xpos.front(), 8);
}

TEST(CjkIndent, MostlyLatinParagraphWithCjkWordKeepsTheParagraphIndent) {
  Layout layout(false, 2, CssTextAlign::Justify, 4);
  for (const char* word : {"the", "word", "中文", "means", "Chinese"}) layout.add(word);
  layout.run();
  ASSERT_FALSE(layout.lines.empty());
  EXPECT_EQ(layout.lines[0].xpos.front(), 8);
}

TEST(CjkIndent, FullwidthLatinLettersAreNotCjk) {
  // Eight Latin letters and two ideographs are mostly Latin, in fullwidth or ASCII form.
  for (const auto& letters : {std::vector<const char*>{"Ａ", "Ｂ", "Ｃ", "Ｄ", "Ｅ", "Ｆ", "Ｇ", "Ｈ"},
                              std::vector<const char*>{"A", "B", "C", "D", "E", "F", "G", "H"}}) {
    Layout layout(false, 0, CssTextAlign::Justify, 2);
    for (const char* letter : letters) layout.add(letter);
    layout.add("中文");
    layout.run();
    ASSERT_FALSE(layout.lines.empty()) << letters.front();
    EXPECT_EQ(layout.lines[0].xpos.front(), 0) << letters.front();
  }
}

TEST(CjkIndent, CenteredAndRightAlignedLinesHaveNone) {
  // 三月 is 16 px: centered in 106 px it starts at 45, right-aligned at 90.
  Layout centered(false, 0, CssTextAlign::Center, 2);
  centered.add("三月");
  centered.run(true, WIDE_VIEWPORT);
  ASSERT_EQ(centered.lines.size(), 1u);
  EXPECT_EQ(centered.lines[0].xpos, (std::vector<int16_t>{45, 53}));

  Layout right(false, 0, CssTextAlign::Right, 2);
  right.add("三月");
  right.run(true, WIDE_VIEWPORT);
  ASSERT_EQ(right.lines.size(), 1u);
  EXPECT_EQ(right.lines[0].xpos, (std::vector<int16_t>{90, 98}));
}

TEST(CjkIndent, WordWidenedForFollowingRubyIsNotTheCell) {
  // 志's five-kana ruby widens 大 beyond one character; the indent still counts 8 px characters.
  Layout layout(false, 0, CssTextAlign::Justify, 2);
  layout.add((std::string("大志") + TWELVE).c_str());
  layout.text.setRubyForWordAt(1, "こころざし");
  layout.run();
  ASSERT_FALSE(layout.lines.empty());
  EXPECT_EQ(layout.lines[0].xpos.front(), 2 * CELL);
}

TEST(CjkIndent, SuperscriptOrSubscriptCharacterIsNotTheCell) {
  // The stub draws bold glyphs 10 px wide, standing in for a script glyph whose advance differs
  // from the body text. The cell must come from the first plain character.
  for (const auto script : {EpdFontFamily::SUP, EpdFontFamily::SUB}) {
    Layout layout(false, 0, CssTextAlign::Justify, 2);
    layout.renderer.boldGlyphAdvance = 10;
    layout.add("注", static_cast<EpdFontFamily::Style>(EpdFontFamily::BOLD | script));
    layout.add(TWELVE);
    layout.run();
    ASSERT_FALSE(layout.lines.empty()) << "style=" << int{script};
    EXPECT_EQ(layout.lines[0].xpos.front(), 2 * CELL) << "style=" << int{script};
  }
}

TEST(CjkIndent, NarrowKanaBeforeAnIdeographIsNotTheCell) {
  // A proportional font draws kana 6 px wide. The paragraph starts with kana, but the cell comes
  // from an ideograph.
  Layout layout(false, 0, CssTextAlign::Justify, 2);
  layout.renderer.kanaGlyphAdvance = 6;
  layout.add((std::string("その") + TWELVE).c_str());
  layout.run();
  ASSERT_FALSE(layout.lines.empty());
  EXPECT_EQ(layout.lines[0].xpos.front(), 2 * CELL);
}

TEST(CjkIndent, KanaOnlyParagraphUsesTheKanaWidth) {
  Layout layout(false, 0, CssTextAlign::Justify, 2);
  layout.renderer.kanaGlyphAdvance = 7;
  layout.add("ああああああああ");
  layout.run();
  ASSERT_FALSE(layout.lines.empty());
  EXPECT_EQ(layout.lines[0].xpos.front(), 2 * 7);
}

TEST(CjkIndent, FirstLineSmallCapsKeepsTheCell) {
  // ::first-line small caps flags every first-line word; the flag does not change the font, so a
  // one-line paragraph still finds its cell and indents by characters.
  Layout layout(false, 0, CssTextAlign::Justify, 2);
  layout.text.setFirstLineSmallCaps(true);
  layout.add("一二三四五");
  layout.run();
  ASSERT_EQ(layout.lines.size(), 1u);
  EXPECT_EQ(layout.lines[0].xpos, cells(2, 5));
}

TEST(CjkIndent, CharacterSpacingWidensEachIndentCharacter) {
  for (const int8_t spacing : {int8_t{2}, int8_t{-2}}) {
    Layout layout(false, 0, CssTextAlign::Justify, 2);
    layout.add(TWELVE);
    layout.run(true, VIEWPORT, spacing);
    ASSERT_FALSE(layout.lines.empty()) << "spacing=" << int{spacing};
    EXPECT_EQ(layout.lines[0].xpos.front(), 2 * (CELL + spacing)) << "spacing=" << int{spacing};
  }
}

TEST(CjkIndent, QuotedLatinWordsAreNotCjk) {
  // The opening quotes do not make 「Hello」 and 「world」 CJK, so one ideograph in three words is
  // mostly Latin.
  Layout layout(false, 0, CssTextAlign::Justify, 2);
  for (const char* word : {"「Hello」", "「world」", "漢"}) layout.add(word);
  layout.run();
  ASSERT_FALSE(layout.lines.empty());
  EXPECT_EQ(layout.lines[0].xpos.front(), 0);
}

TEST(CjkIndent, QuotedChineseWordsAreCjk) {
  // “一” and “二” count as Chinese, so three of five words are CJK.
  Layout layout(false, 0, CssTextAlign::Justify, 2);
  for (const char* word : {"“一”", "“二”", "三", "abc", "def"}) layout.add(word);
  layout.run();
  ASSERT_FALSE(layout.lines.empty());
  EXPECT_EQ(layout.lines[0].xpos.front(), 2 * CELL);
}

TEST(CjkIndent, RubyOnEveryCharacterStillSetsTheCell) {
  // Every character has ruby wider than itself. The cell is still one 8 px character, so the
  // paragraph indents by characters, or not at all when CJK Indent is Off. The ruby overhang
  // moves the first character in by the same amount in every layout.
  const auto firstX = [](const uint8_t indentSpaces, const uint8_t cjkIndent) {
    Layout layout(false, indentSpaces, CssTextAlign::Justify, cjkIndent);
    layout.add("漢字");
    layout.text.setRubyForWordAt(0, "かんかん");
    layout.text.setRubyForWordAt(1, "じじじじ");
    layout.run();
    return layout.lines.empty() ? -1 : layout.lines[0].xpos.front();
  };
  const int overhang = firstX(0, 0);
  ASSERT_GE(overhang, 0);
  EXPECT_EQ(firstX(2, 0), overhang);
  EXPECT_EQ(firstX(2, 2), overhang + 2 * CELL);
}
