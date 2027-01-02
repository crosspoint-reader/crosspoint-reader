#include <gtest/gtest.h>

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

#include "MathDraw.h"
#include "MathLayout.h"
#include "MathTree.h"
#include "MathWord.h"

namespace {

constexpr int EM = 30;

// A reader font with Latin only and a math font with the rest; every glyph is half an
// em wide and 0.7 em tall, lowercase g j p q y hang 0.2 em below the baseline.
class FixtureMetrics final : public MathMetrics {
 public:
  bool mathFontPresent = true;
  int emPixels() const override { return EM; }
  bool glyph(const uint8_t font, const uint32_t cp, uint8_t, const int scale256, const bool anyFont,
             MathGlyph& out) const override {
    out = MathGlyph{};
    const bool mathGlyph = cp >= 0x370 || cp == '+' || cp == '=' || cp == '<' || cp == '>';
    if (font == MathWord::MathFont && (!mathFontPresent || !mathGlyph)) return false;
    if (font == MathWord::ReaderFont && cp >= 0x250 && !anyFont) return false;
    const int em = EM * scale256 / 256;
    out.advance = static_cast<int16_t>(em / 2);
    out.top = static_cast<int16_t>(em * 7 / 10);
    out.bottom = static_cast<int16_t>(cp < 0x80 && strchr("gjpqy", static_cast<int>(cp)) ? em / 5 : 0);
    if (cp == '+' || cp == '=' || cp == 0x2212) {
      out.top = static_cast<int16_t>(em / 2);
      out.bottom = 0;
    }
    if (cp == '(' || cp == ')') {
      out.top = static_cast<int16_t>(em * 3 / 4);
      out.bottom = static_cast<int16_t>(em / 4);
    }
    out.right = out.advance;
    out.drawScale = static_cast<uint16_t>(scale256);
    return true;
  }
};

// Builds a MathTree from a compact XML string through the same calls the chapter parser makes.
void build(MathTree& tree, const std::string& xml, const char* display = "inline") {
  const char* rootAtts[] = {"display", display, nullptr};
  tree.begin(rootAtts);
  size_t i = 0;
  while (i < xml.size()) {
    if (xml[i] != '<') {
      const size_t end = xml.find('<', i);
      tree.characters(xml.data() + i, static_cast<int>((end == std::string::npos ? xml.size() : end) - i));
      i = end == std::string::npos ? xml.size() : end;
      continue;
    }
    const size_t close = xml.find('>', i);
    std::string tag = xml.substr(i + 1, close - i - 1);
    i = close + 1;
    if (tag[0] == '/') {
      tree.endElement();
      continue;
    }
    // name key="value" ...
    std::vector<std::string> parts;
    size_t at = 0;
    const size_t space = tag.find(' ');
    parts.push_back(tag.substr(0, space));
    at = space;
    while (at != std::string::npos && at < tag.size()) {
      const size_t equals = tag.find('=', at);
      if (equals == std::string::npos) break;
      const size_t quoteEnd = tag.find('"', equals + 2);
      parts.push_back(tag.substr(at + 1, equals - at - 1));
      parts.push_back(tag.substr(equals + 2, quoteEnd - equals - 2));
      at = tag.find(' ', quoteEnd);
    }
    std::vector<const char*> atts;
    for (size_t k = 1; k < parts.size(); ++k) atts.push_back(parts[k].c_str());
    atts.push_back(nullptr);
    tree.startElement(parts[0].c_str(), atts.data());
  }
}

struct Laid {
  bool ok = false;
  std::vector<std::string> words;
  std::vector<MathWord::Item> items;  // of all words, x relative to each word
  MathWord::Extent first;
};

Laid layOut(const std::string& xml, const char* display = "inline", const int width = 480,
            const FixtureMetrics& metrics = FixtureMetrics()) {
  MathTree tree;
  build(tree, xml, display);
  Laid laid;
  MathLayout layout(tree, metrics);
  laid.ok = layout.layout(width, 700, laid.words);
  for (size_t w = 0; w < laid.words.size(); ++w) {
    MathWord::Reader reader(laid.words[w]);
    EXPECT_TRUE(reader.valid());
    if (w == 0) laid.first = reader.extent;
    MathWord::Item item;
    while (reader.next(item)) laid.items.push_back(item);
    EXPECT_TRUE(reader.valid());
  }
  return laid;
}

const MathWord::Item* glyphOf(const Laid& laid, const uint32_t cp) {
  for (const auto& item : laid.items) {
    if (item.kind == MathWord::Item::Glyph && item.cp == cp) return &item;
  }
  return nullptr;
}

const MathWord::Item* shapeOf(const Laid& laid, const uint8_t shape) {
  for (const auto& item : laid.items) {
    if (item.kind == MathWord::Item::ShapeItem && item.shape == shape) return &item;
  }
  return nullptr;
}

class RecordingCanvas final : public MathCanvas {
 public:
  int minX = 1 << 20, minY = 1 << 20, maxX = -(1 << 20), maxY = -(1 << 20);
  int rects = 0;
  int glyphs = 0;
  bool shapes = true;
  void fillRect(const int x, const int y, const int width, const int height) override {
    minX = std::min(minX, x);
    minY = std::min(minY, y);
    maxX = std::max(maxX, x + width);
    maxY = std::max(maxY, y + height);
    rects++;
  }
  void glyph(uint8_t, uint32_t, uint8_t, int, int, int) override { glyphs++; }
  bool drawsShapes() const override { return shapes; }
};

}  // namespace

TEST(MathWord, RoundTripsItemsAndExtent) {
  MathWord::Item glyph;
  glyph.kind = MathWord::Item::Glyph;
  glyph.font = MathWord::MathFont;
  glyph.style = 2;
  glyph.cp = 0x1D6FC;
  glyph.x = -3;
  glyph.y = 12;
  glyph.scale256 = 184;
  MathWord::Item rect;
  rect.kind = MathWord::Item::Rect;
  rect.x = 5;
  rect.y = -9;
  rect.w = 40;
  rect.h = 2;
  MathWord::Item shape;
  shape.kind = MathWord::Item::ShapeItem;
  shape.shape = MathWord::Surd;
  shape.x = 1;
  shape.y = -30;
  shape.w = 14;
  shape.h = 36;
  shape.scale256 = 2;
  const MathWord::Item items[] = {glyph, rect, shape};
  std::string word = "kept";
  ASSERT_TRUE(MathWord::encode({120, 31, 7}, items, 3, word));
  ASSERT_EQ(word.compare(0, 4, "kept"), 0);
  const std::string_view encoded = std::string_view(word).substr(4);
  EXPECT_TRUE(MathWord::is(encoded));
  // The word is plain ASCII between its marks, so word storage and the cache treat it as text.
  for (size_t i = MathWord::MARK_LEN; i + MathWord::MARK_LEN < encoded.size(); ++i) {
    EXPECT_GT(encoded[i], ' ');
    EXPECT_LT(static_cast<unsigned char>(encoded[i]), 0x7F);
  }
  MathWord::Reader reader(encoded);
  ASSERT_TRUE(reader.valid());
  EXPECT_EQ(reader.extent.width, 120);
  EXPECT_EQ(reader.extent.ascent, 31);
  EXPECT_EQ(reader.extent.descent, 7);
  MathWord::Item out;
  ASSERT_TRUE(reader.next(out));
  EXPECT_EQ(out.kind, MathWord::Item::Glyph);
  EXPECT_EQ(out.font, MathWord::MathFont);
  EXPECT_EQ(out.style, 2);
  EXPECT_EQ(out.cp, 0x1D6FCu);
  EXPECT_EQ(out.x, -3);
  EXPECT_EQ(out.y, 12);
  EXPECT_EQ(out.scale256, 184);
  ASSERT_TRUE(reader.next(out));
  EXPECT_EQ(out.kind, MathWord::Item::Rect);
  EXPECT_EQ(out.w, 40);
  EXPECT_EQ(out.y, -9);
  ASSERT_TRUE(reader.next(out));
  EXPECT_EQ(out.kind, MathWord::Item::ShapeItem);
  EXPECT_EQ(out.shape, MathWord::Surd);
  EXPECT_EQ(out.h, 36);
  EXPECT_EQ(out.scale256, 2);
  EXPECT_FALSE(reader.next(out));
  EXPECT_TRUE(reader.valid());
}

TEST(MathWord, OrdinaryAndDamagedWordsAreNotMath) {
  MathWord::Extent extent;
  EXPECT_FALSE(MathWord::is("hello"));
  EXPECT_FALSE(MathWord::readExtent("hello", extent));
  EXPECT_FALSE(MathWord::readExtent("", extent));
  std::string word;
  ASSERT_TRUE(MathWord::encode({10, 5, 1}, nullptr, 0, word));
  EXPECT_TRUE(MathWord::readExtent(word, extent));
  // An unknown operation stops the reader and marks the word invalid instead of drawing garbage.
  std::string damaged = word;
  damaged.insert(damaged.size() - MathWord::MARK_LEN, "9AAA");
  MathWord::Reader reader(damaged);
  MathWord::Item item;
  EXPECT_FALSE(reader.next(item));
  EXPECT_FALSE(reader.valid());
}

TEST(MathTree, SkipsAnnotationsAndKeepsTokenText) {
  MathTree tree;
  build(tree,
        "<semantics><mrow><mi>x</mi><mo> + </mo><mtext> if </mtext></mrow>"
        "<annotation encoding=\"application/x-tex\">x + \\text{ if }</annotation></semantics>");
  ASSERT_TRUE(tree.complete());
  // Token text is trimmed, except mtext, which keeps a space at each end.
  EXPECT_EQ(tree.plainText(), "x+ if ");
  EXPECT_FALSE(tree.displayBlock());
}

TEST(MathTree, OversizedFormulaIsIncompleteButStillGivesItsText) {
  MathTree tree;
  std::string xml;
  for (size_t i = 0; i < MathTree::MAX_NODES + 10; ++i) xml += "<mi>a</mi>";
  build(tree, xml);
  EXPECT_FALSE(tree.complete());
  // The tokens that got no node are still in the text the reader falls back to.
  EXPECT_EQ(tree.plainText(), std::string(MathTree::MAX_NODES + 10, 'a'));
  std::vector<std::string> words;
  const FixtureMetrics metrics;
  MathLayout layout(tree, metrics);
  EXPECT_FALSE(layout.layout(480, 700, words));
  EXPECT_TRUE(words.empty());
}

TEST(MathTree, TextAfterAnOverflowSkipsAnnotationsAndWhiteSpace) {
  MathTree tree;
  std::string xml;
  for (size_t i = 0; i < MathTree::MAX_NODES; ++i) xml += "<mi>a</mi>";
  xml += "<mrow> <mn>1</mn> <annotation>tex</annotation><mo> + </mo></mrow>";
  build(tree, xml);
  EXPECT_FALSE(tree.complete());
  // The root row takes one node, so the last <mi> is already past the limit.
  EXPECT_EQ(tree.plainText(), std::string(MathTree::MAX_NODES, 'a') + "1+");
}

TEST(MathLayout, MstyleVariantReachesItsTokens) {
  const Laid laid = layOut(
      "<mrow><mstyle mathvariant=\"bold\"><mrow><mi>x</mi><mi mathvariant=\"italic\">y</mi></mrow></mstyle>"
      "<mi>z</mi></mrow>");
  ASSERT_TRUE(laid.ok);
  EXPECT_EQ(glyphOf(laid, 'x')->style, 1);  // bold from the mstyle
  EXPECT_EQ(glyphOf(laid, 'y')->style, 2);  // its own attribute wins
  EXPECT_EQ(glyphOf(laid, 'z')->style, 2);  // outside: the default italic
}

TEST(MathLayout, MinsizeDoesNotStretchAnOperatorMarkedNotStretchy) {
  const Laid fixed = layOut("<mrow><mo stretchy=\"false\" minsize=\"3em\">(</mo><mi>x</mi></mrow>");
  ASSERT_TRUE(fixed.ok);
  EXPECT_NE(glyphOf(fixed, '('), nullptr);
  EXPECT_EQ(shapeOf(fixed, MathWord::ParenLeft), nullptr);
  const Laid grown = layOut("<mrow><mo minsize=\"3em\">(</mo><mi>x</mi></mrow>");
  ASSERT_TRUE(grown.ok);
  EXPECT_NE(shapeOf(grown, MathWord::ParenLeft), nullptr);
}

TEST(MathLayout, TableTakesColumnAlignmentsFromItsList) {
  // The list on the table, as LaTeXML and MathJax write it; the third column reuses the last value.
  const Laid laid = layOut(
      "<mtable columnalign=\"right left\"><mtr><mtd><mi>a</mi></mtd><mtd><mo>=</mo><mi>b</mi></mtd>"
      "<mtd><mi>u</mi></mtd></mtr>"
      "<mtr><mtd><mi>c</mi><mi>d</mi><mi>e</mi></mtd><mtd><mo>=</mo><mi>f</mi><mi>g</mi><mi>h</mi></mtd>"
      "<mtd><mi>v</mi><mi>w</mi></mtd></mtr>"
      "<mtr columnalign=\"left\"><mtd><mi>k</mi></mtd><mtd><mi>m</mi></mtd><mtd columnalign=\"right\"><mi>n</mi></mtd>"
      "</mtr></mtable>",
      "block");
  ASSERT_TRUE(laid.ok);
  EXPECT_EQ(glyphOf(laid, 'a')->x, glyphOf(laid, 'e')->x);  // first column ends together
  EXPECT_EQ(glyphOf(laid, 'b')->x, glyphOf(laid, 'f')->x);  // second column starts together
  EXPECT_EQ(glyphOf(laid, 'u')->x, glyphOf(laid, 'v')->x);  // third column: left again
  EXPECT_EQ(glyphOf(laid, 'k')->x, glyphOf(laid, 'c')->x);  // a row's own list: left
  EXPECT_EQ(glyphOf(laid, 'n')->x, glyphOf(laid, 'w')->x);  // a cell's own value: right
}

TEST(MathLayout, IdentifierIsItalicAndNumberUpright) {
  const Laid laid = layOut("<mrow><mi>x</mi><mn>2</mn><mi>sin</mi></mrow>");
  ASSERT_TRUE(laid.ok);
  ASSERT_EQ(laid.words.size(), 1u);
  ASSERT_NE(glyphOf(laid, 'x'), nullptr);
  EXPECT_EQ(glyphOf(laid, 'x')->style, 2);
  EXPECT_EQ(glyphOf(laid, '2')->style, 0);
  // A multi-letter identifier is a name, not a product of variables.
  EXPECT_EQ(glyphOf(laid, 's')->style, 0);
}

TEST(MathLayout, MathAlphanumericsUseTheReaderFontsStyles) {
  // U+1D411 MATHEMATICAL BOLD CAPITAL R, the character the unpatched reader drew as a box.
  const Laid laid = layOut("<msup><mi>\xF0\x9D\x90\x91</mi><mi>n</mi></msup>");
  ASSERT_TRUE(laid.ok);
  const MathWord::Item* letter = glyphOf(laid, 'R');
  ASSERT_NE(letter, nullptr);
  EXPECT_EQ(letter->font, MathWord::ReaderFont);
  EXPECT_EQ(letter->style, 1);
  const MathWord::Item* exponent = glyphOf(laid, 'n');
  ASSERT_NE(exponent, nullptr);
  EXPECT_LT(exponent->y, 0);                        // raised
  EXPECT_LT(exponent->scale256, letter->scale256);  // smaller
  EXPECT_GE(exponent->x, EM / 2);                   // after the base
}

TEST(MathLayout, GreekAndDoubleStruckComeFromTheMathFont) {
  const Laid laid = layOut("<mrow><mi>\xCE\xB1</mi><mi mathvariant=\"double-struck\">R</mi></mrow>");
  ASSERT_TRUE(laid.ok);
  // Lowercase Greek is italic: U+1D6FC MATHEMATICAL ITALIC SMALL ALPHA.
  const MathWord::Item* alpha = glyphOf(laid, 0x1D6FC);
  ASSERT_NE(alpha, nullptr);
  EXPECT_EQ(alpha->font, MathWord::MathFont);
  // Double-struck R is the Letterlike Symbols codepoint, not the unassigned slot in the math block.
  ASSERT_NE(glyphOf(laid, 0x211D), nullptr);
}

TEST(MathLayout, BoldItalicGreekUsesItsOwnAlphabet) {
  const Laid laid = layOut("<mi mathvariant=\"bold-italic\">\xCE\xB1</mi>");
  ASSERT_TRUE(laid.ok);
  // U+1D736 MATHEMATICAL BOLD ITALIC SMALL ALPHA, not the plain italic U+1D6FC.
  EXPECT_NE(glyphOf(laid, 0x1D736), nullptr);
  EXPECT_EQ(glyphOf(laid, 0x1D6FC), nullptr);
}

TEST(MathLayout, CellsPastTheLastTableColumnDoNotOverlap) {
  std::string xml = "<mtable><mtr>";
  for (int i = 0; i < 23; ++i) xml += "<mtd><mn>1</mn></mtd>";
  // z is in the last column of the grid; a, b and c are past it.
  xml += "<mtd><mi>z</mi></mtd><mtd><mi>a</mi></mtd><mtd><mi>b</mi></mtd><mtd><mi>c</mi></mtd></mtr></mtable>";
  const Laid laid = layOut(xml, "block", 4000);
  ASSERT_TRUE(laid.ok);
  ASSERT_NE(glyphOf(laid, 'c'), nullptr);
  // Each cell starts after the whole of the one before it, not merely to its right.
  const char order[] = {'z', 'a', 'b', 'c'};
  for (size_t i = 1; i < sizeof(order); ++i) {
    const MathWord::Item* before = glyphOf(laid, order[i - 1]);
    const int advance = EM * before->scale256 / 256 / 2;  // the fixture's glyph width
    EXPECT_GE(glyphOf(laid, order[i])->x, before->x + advance) << order[i];
  }
}

TEST(MathLayout, WithoutAMathFontTheReaderFontStandsIn) {
  FixtureMetrics metrics;
  metrics.mathFontPresent = false;
  const Laid laid = layOut("<mi>\xCE\xB1</mi>", "inline", 480, metrics);
  ASSERT_TRUE(laid.ok);
  const MathWord::Item* alpha = glyphOf(laid, 0x3B1);
  ASSERT_NE(alpha, nullptr);
  EXPECT_EQ(alpha->font, MathWord::ReaderFont);
}

TEST(MathLayout, FractionStacksItsPartsAroundABar) {
  const Laid laid = layOut("<mfrac><mn>1</mn><mn>2</mn></mfrac>", "block");
  ASSERT_TRUE(laid.ok);
  const MathWord::Item* top = glyphOf(laid, '1');
  const MathWord::Item* bottom = glyphOf(laid, '2');
  ASSERT_NE(top, nullptr);
  ASSERT_NE(bottom, nullptr);
  const auto bar = std::find_if(laid.items.begin(), laid.items.end(),
                                [](const MathWord::Item& item) { return item.kind == MathWord::Item::Rect; });
  ASSERT_NE(bar, laid.items.end());
  EXPECT_LT(top->y, bar->y);                   // numerator's baseline above the bar
  EXPECT_GT(bottom->y - EM * 7 / 10, bar->y);  // denominator's top below it
  EXPECT_GT(laid.first.ascent, EM * 7 / 10);
  EXPECT_GT(laid.first.descent, 0);
  // linethickness="0" (binomial coefficients) draws no bar.
  const Laid binomial = layOut("<mfrac linethickness=\"0\"><mi>n</mi><mi>k</mi></mfrac>", "block");
  ASSERT_TRUE(binomial.ok);
  EXPECT_TRUE(std::none_of(binomial.items.begin(), binomial.items.end(),
                           [](const MathWord::Item& item) { return item.kind == MathWord::Item::Rect; }));
}

TEST(MathLayout, RadicalDrawsSignAndBar) {
  const Laid laid = layOut("<msqrt><mi>x</mi><mo>+</mo><mn>1</mn></msqrt>");
  ASSERT_TRUE(laid.ok);
  const MathWord::Item* surd = shapeOf(laid, MathWord::Surd);
  ASSERT_NE(surd, nullptr);
  const MathWord::Item* radicand = glyphOf(laid, 'x');
  ASSERT_NE(radicand, nullptr);
  EXPECT_GE(radicand->x, surd->x + surd->w);
  EXPECT_LE(surd->y, -EM * 7 / 10);  // the sign reaches above the radicand
}

TEST(MathLayout, BinaryOperatorsGetSpaceAndSignsDoNot) {
  // A line may break after a binary operator, so "a +" and "b" are separate words; the
  // operator's spacing travels with the word that ends in it.
  const Laid sum = layOut("<mrow><mi>a</mi><mo>+</mo><mi>b</mi></mrow>");
  ASSERT_TRUE(sum.ok);
  ASSERT_EQ(sum.words.size(), 2u);
  EXPECT_GT(glyphOf(sum, '+')->x, EM / 2 + 3);                    // space before the operator
  EXPECT_GT(sum.first.width, glyphOf(sum, '+')->x + EM / 2 + 3);  // and after it
  EXPECT_EQ(glyphOf(sum, 'b')->x, 0);
  // +b: a sign hugs its operand and never parts from it.
  const Laid sign = layOut("<mrow><mo>+</mo><mi>b</mi></mrow>");
  ASSERT_TRUE(sign.ok);
  ASSERT_EQ(sign.words.size(), 1u);
  EXPECT_EQ(glyphOf(sign, 'b')->x, glyphOf(sign, '+')->x + EM / 2);
}

TEST(MathLayout, BarMarkedClosingOpensAfterARelation) {
  // pandoc writes \|x\| as two postfix operators.
  const std::string bar = "<mo stretchy=\"false\" form=\"postfix\">|</mo>";
  const Laid laid = layOut("<mrow><mi>y</mi><mo>=</mo>" + bar + "<mi>x</mi>" + bar + "</mrow>");
  ASSERT_TRUE(laid.ok);
  ASSERT_EQ(laid.words.size(), 2u);
  // "y =" keeps the relation's space after it; the bars hug the x.
  EXPECT_GT(laid.first.width, glyphOf(laid, '=')->x + EM / 2 + 3);
  EXPECT_EQ(glyphOf(laid, 'x')->x, EM / 2);
}

TEST(MathLayout, LimitsGoAboveAndBelowOnlyInDisplayStyle) {
  const std::string xml = "<munderover><mo>\xE2\x88\x91</mo><mi>k</mi><mi>n</mi></munderover>";
  const Laid display = layOut(xml, "block");
  const Laid text = layOut(xml, "inline");
  ASSERT_TRUE(display.ok);
  ASSERT_TRUE(text.ok);
  const MathWord::Item* sum = glyphOf(display, 0x2211);
  ASSERT_NE(sum, nullptr);
  // Display: the lower limit is centred under the sum sign, the sign itself is enlarged.
  EXPECT_LT(glyphOf(display, 'k')->x, sum->x + EM);
  EXPECT_GT(glyphOf(display, 'k')->y, 0);
  EXPECT_LT(glyphOf(display, 'n')->y, -EM / 2);
  EXPECT_GT(sum->scale256, 256);
  // Text: both limits sit to the right of the sign.
  const MathWord::Item* inlineSum = glyphOf(text, 0x2211);
  EXPECT_GE(glyphOf(text, 'k')->x, inlineSum->x + EM / 2);
  EXPECT_GE(glyphOf(text, 'n')->x, inlineSum->x + EM / 2);
  EXPECT_EQ(inlineSum->scale256, 256);
}

TEST(MathLayout, StretchyFencesGrowAroundTallContent) {
  const Laid tall = layOut(
      "<mrow><mo stretchy=\"true\" form=\"prefix\">(</mo><mfrac><mn>1</mn><mn>2</mn></mfrac>"
      "<mo stretchy=\"true\" form=\"postfix\">)</mo></mrow>",
      "block");
  ASSERT_TRUE(tall.ok);
  const MathWord::Item* left = shapeOf(tall, MathWord::ParenLeft);
  const MathWord::Item* right = shapeOf(tall, MathWord::ParenRight);
  ASSERT_NE(left, nullptr);
  ASSERT_NE(right, nullptr);
  EXPECT_GT(left->h, EM);
  EXPECT_LT(left->x, right->x);
  EXPECT_EQ(glyphOf(tall, '('), nullptr);
  // Around something of ordinary height the font's own parenthesis stays.
  const Laid small = layOut(
      "<mrow><mo stretchy=\"true\" form=\"prefix\">(</mo><mi>x</mi>"
      "<mo stretchy=\"true\" form=\"postfix\">)</mo></mrow>");
  ASSERT_TRUE(small.ok);
  EXPECT_NE(glyphOf(small, '('), nullptr);
  EXPECT_EQ(shapeOf(small, MathWord::ParenLeft), nullptr);
}

TEST(MathLayout, AccentsAreDrawnToTheWidthOfTheirBase) {
  const Laid vector = layOut("<mover><mi>E</mi><mo accent=\"true\">\xE2\x86\x92</mo></mover>");
  ASSERT_TRUE(vector.ok);
  const MathWord::Item* arrow = shapeOf(vector, MathWord::ArrowRight);
  ASSERT_NE(arrow, nullptr);
  EXPECT_LT(arrow->y + arrow->h, -EM * 7 / 10 + 1);  // clear of the letter's top
  const Laid bar =
      layOut("<mover><mrow><mi>z</mi><mo>+</mo><mi>w</mi></mrow><mo accent=\"true\">\xC2\xAF</mo></mover>");
  ASSERT_TRUE(bar.ok);
  const auto rule = std::find_if(bar.items.begin(), bar.items.end(),
                                 [](const MathWord::Item& item) { return item.kind == MathWord::Item::Rect; });
  ASSERT_NE(rule, bar.items.end());
  EXPECT_GE(rule->w, glyphOf(bar, 'w')->x + EM / 2 - glyphOf(bar, 'z')->x);
}

TEST(MathLayout, TableAlignsColumns) {
  const Laid laid = layOut(
      "<mtable><mtr><mtd columnalign=\"right\"><mi>a</mi></mtd><mtd "
      "columnalign=\"left\"><mo>=</mo><mi>b</mi></mtd></mtr>"
      "<mtr><mtd columnalign=\"right\"><mi>c</mi><mi>d</mi><mi>e</mi></mtd>"
      "<mtd columnalign=\"left\"><mo>=</mo><mi>f</mi></mtd></mtr></mtable>",
      "block");
  ASSERT_TRUE(laid.ok);
  ASSERT_EQ(laid.words.size(), 1u);
  std::vector<const MathWord::Item*> equals;
  for (const auto& item : laid.items) {
    if (item.kind == MathWord::Item::Glyph && item.cp == '=') equals.push_back(&item);
  }
  ASSERT_EQ(equals.size(), 2u);
  EXPECT_EQ(equals[0]->x, equals[1]->x);  // the relation signs line up
  EXPECT_NE(equals[0]->y, equals[1]->y);  // on two rows
  // Right-aligned first column: both rows end at the same x.
  EXPECT_EQ(glyphOf(laid, 'a')->x, glyphOf(laid, 'e')->x);
}

TEST(MathLayout, LongFormulaSplitsAfterOperatorsIntoSeveralWords) {
  std::string xml = "<mrow>";
  for (int i = 0; i < 40; ++i) xml += "<mi>a</mi><mo>+</mo>";
  xml += "<mi>z</mi></mrow>";
  const Laid laid = layOut(xml, "inline", 200);
  ASSERT_TRUE(laid.ok);
  EXPECT_EQ(laid.words.size(), 41u);
  for (const std::string& word : laid.words) {
    MathWord::Extent extent;
    ASSERT_TRUE(MathWord::readExtent(word, extent));
    EXPECT_LE(extent.width, 200);
  }
  // Nothing was shrunk: each piece fits the line as it is.
  EXPECT_EQ(glyphOf(laid, 'a')->scale256, 256);
}

TEST(MathLayout, UnbreakableFormulaShrinksToThePage) {
  std::string xml = "<msqrt>";
  for (int i = 0; i < 30; ++i) xml += "<mi>a</mi>";
  xml += "</msqrt>";
  const Laid laid = layOut(xml, "block", 300);
  ASSERT_TRUE(laid.ok);
  ASSERT_EQ(laid.words.size(), 1u);
  EXPECT_LE(laid.first.width, 300);
  EXPECT_LT(glyphOf(laid, 'a')->scale256, 256);
}

TEST(MathLayout, PhantomTakesRoomButDrawsNothing) {
  const Laid laid = layOut("<mrow><mi>a</mi><mphantom><mi>b</mi></mphantom><mi>c</mi></mrow>");
  ASSERT_TRUE(laid.ok);
  EXPECT_EQ(glyphOf(laid, 'b'), nullptr);
  EXPECT_EQ(glyphOf(laid, 'c')->x, EM);
}

TEST(MathLayout, DeepNestingNeedsNoRecursion) {
  // 300 nested rows and fractions: the layout walks flat arrays, so depth costs no stack.
  std::string xml;
  for (int i = 0; i < 150; ++i) xml += "<mrow><mfrac><mn>1</mn>";
  xml += "<mi>x</mi>";
  for (int i = 0; i < 150; ++i) xml += "</mfrac></mrow>";
  const Laid laid = layOut(xml, "block");
  EXPECT_TRUE(laid.ok);
}

TEST(MathDraw, ShapesStayInsideTheirBox) {
  for (uint8_t shape = 0; shape < MathWord::ShapeCount; ++shape) {
    for (const auto& [width, height] : {std::pair{9, 60}, std::pair{60, 9}, std::pair{20, 20}, std::pair{3, 3}}) {
      RecordingCanvas canvas;
      MathDraw::drawShape(canvas, shape, 100, 200, width, height, 2);
      ASSERT_GT(canvas.rects, 0) << "shape " << int(shape);
      EXPECT_GE(canvas.minX, 100) << "shape " << int(shape) << " " << width << "x" << height;
      EXPECT_GE(canvas.minY, 200) << "shape " << int(shape) << " " << width << "x" << height;
      EXPECT_LE(canvas.maxX, 100 + width) << "shape " << int(shape) << " " << width << "x" << height;
      EXPECT_LE(canvas.maxY, 200 + height) << "shape " << int(shape) << " " << width << "x" << height;
    }
  }
}

TEST(MathDraw, TildeEndsOnItsMidlineWhenTheSpanIsOdd) {
  struct LastColumn final : MathCanvas {
    int x = -1;
    int top = 0;
    void fillRect(const int rectX, const int rectY, int, int) override {
      if (rectX > x) top = rectY;
      if (rectX >= x) {
        x = rectX;
        top = std::min(top, rectY);
      }
    }
    void glyph(uint8_t, uint32_t, uint8_t, int, int, int) override {}
    bool drawsShapes() const override { return true; }
  } canvas;
  // Width 9 with a stroke of 2 leaves a span of 7: halves of 3 and 4.
  MathDraw::drawShape(canvas, MathWord::Tilde, 100, 200, 9, 60, 2);
  const int reach = 60 - 2;
  EXPECT_EQ(canvas.x, 100 + 7);
  EXPECT_GE(canvas.top, 200 + reach / 2 - 1);  // not swung back up past the middle
}

TEST(MathDraw, FontCacheScanSeesGlyphsOnly) {
  const Laid laid = layOut("<msqrt><mi>x</mi></msqrt>");
  ASSERT_TRUE(laid.ok);
  RecordingCanvas drawing;
  MathDraw::draw(laid.words[0], drawing, 0, 0);
  EXPECT_EQ(drawing.glyphs, 1);
  EXPECT_GT(drawing.rects, 0);
  RecordingCanvas scan;
  scan.shapes = false;
  MathDraw::draw(laid.words[0], scan, 0, 0);
  EXPECT_EQ(scan.glyphs, 1);
  EXPECT_EQ(scan.rects, 0);
}
