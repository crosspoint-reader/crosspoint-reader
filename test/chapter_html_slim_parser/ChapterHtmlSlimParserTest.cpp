#include <Epub.h>
#include <Epub/Page.h>
#include <Epub/converters/ImageDimsProbe.h>
#include <Epub/parsers/AnchorTextOffset.h>
#include <GfxRenderer.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "src/ReaderFontSizes.h"
#include "src/activities/settings/TextSettingsPreview.h"
#include "src/clippings/ClippingText.h"
#include "src/util/ParagraphIndentMigration.h"
#include "test/ScopedTempDir.h"

#define class struct
#define private public
#include "Epub/parsers/ChapterHtmlSlimParser.h"
#undef private
#undef class
#include "../../src/fontIds.h"

namespace {

void installBuiltinVariants(GfxRenderer& renderer) {
  renderer.setFontVariantProvider({&renderer, [](void* ctx, const int fontId, const float scale) {
                                     const int variant = builtinReaderFontVariant(fontId, scale);
                                     return static_cast<GfxRenderer*>(ctx)->getFontMap().count(variant) ? variant : 0;
                                   }});
}

void installSyntheticVariants(GfxRenderer& renderer) {
  renderer.setFontVariantProvider(
      {&renderer,
       [](void* ctx, const int fontId, const float scale) {
         const int variant = fontId * 1000 + static_cast<int>(scale * 100 + 0.5f);
         static_cast<GfxRenderer*>(ctx)->fontMap.emplace(variant, EpdFontFamily(12, nullptr));
         return variant;
       },
       [](void* ctx, const int fontId) {
         static_cast<GfxRenderer*>(ctx)->fontMap.emplace(fontId, EpdFontFamily(12, nullptr));
         return true;
       }});
}

class ChapterHtmlSlimParserTest : public ::testing::TestWithParam<const char*> {
 protected:
  std::string filepath = "unused.xhtml";
  GfxRenderer renderer;
  CssParser cssParser{"/tmp"};
  ChapterHtmlSlimParser parser{nullptr,
                               filepath,
                               renderer,
                               0,
                               1.0f,
                               false,
                               0,
                               static_cast<uint16_t>(renderer.getScreenWidth()),
                               static_cast<uint16_t>(renderer.getScreenHeight()),
                               false,
                               false,
                               {},
                               true,
                               "",
                               "",
                               0,
                               {},
                               nullptr,
                               &cssParser};

  void SetUp() override { parser.currentTextBlock = std::make_unique<ParsedText>(); }
  void TearDown() override { Epub::enableGifProbeForTest = false; }

  // Lays out a body fragment through the cached-page path and joins its words the way a
  // clipping does: '\n' at a paragraph start, ' ' across a source gap, nothing otherwise.
  std::string parseToParagraphText(const std::string& body) {
    const std::string html = "<html><body>" + body + "</body></html>";
    const ScopedTempDir tempDir;
    filepath = (tempDir.path() / "clipping-paragraphs.xhtml").string();
    {
      HalFile file;
      EXPECT_TRUE(file.open(filepath.c_str(), "wb"));
      EXPECT_EQ(file.write(html.data(), html.size()), html.size());
    }
    const auto cachePath = (tempDir.path() / "clipping-paragraphs.bin").string();
    std::string selected;
    uint32_t previousEnd = 0;
    bool paragraphStartPending = false;
    parser.completePageFn = [&](std::unique_ptr<Page> page, auto, auto, auto) {
      {
        HalFile file;
        ASSERT_TRUE(file.open(cachePath.c_str(), "wb"));
        ASSERT_TRUE(page->serialize(file));
      }
      HalFile file;
      ASSERT_TRUE(file.open(cachePath.c_str(), "rb"));
      auto cached = Page::deserialize(file);
      ASSERT_NE(cached, nullptr);
      for (const auto& element : cached->elements) {
        if (element->getTag() != TAG_PageLine) continue;
        const auto& block = *static_cast<const PageLine&>(*element).getBlock();
        for (uint16_t i = 0; i < block.wordCount(); ++i) {
          if (block.wordStartsParagraph(i)) paragraphStartPending = true;
          if (!clippingText::hasVisibleText(block.wordText(i))) continue;
          const auto range = block.wordSourceRange(i);
          const char separator = paragraphStartPending ? '\n' : range.start > previousEnd ? ' ' : '\0';
          ASSERT_TRUE(clippingText::append(selected, block.wordText(i), separator, 4096));
          paragraphStartPending = false;
          previousEnd = range.end;
        }
      }
      EXPECT_EQ(file.position(), file.size());
    };
    parser.paragraphIndentSpaces = 0;
    EXPECT_TRUE(parser.parseAndBuildPages());
    return selected;
  }
};

TEST(ImageDimsProbe, ReadsBothGifSignaturesInFragmentedStreams) {
  for (const uint8_t version : {'7', '9'}) {
    const uint8_t header[] = {'G', 'I', 'F', '8', version, 'a', 0, 12, 2, 0};
    for (size_t split = 0; split <= sizeof(header); ++split) {
      ImageDimsProbe probe;
      probe.write(header, split);
      ImageDimensions dims{};
      EXPECT_EQ(probe.getDimensions(dims), split == sizeof(header));
      probe.write(header + split, sizeof(header) - split);
      ASSERT_TRUE(probe.getDimensions(dims));
      EXPECT_EQ(dims.width, 3072);
      EXPECT_EQ(dims.height, 2);
      EXPECT_EQ(probe.write(0), 0u);
    }
  }
}

TEST(ImageDimsProbe, RejectsInvalidGifHeadersAndDimensions) {
  const std::vector<std::vector<uint8_t>> headers = {
      {'G', 'I', 'F', '8', '8', 'a', 1, 0, 1, 0},   {'G', 'I', 'F', '8', '9', 'b', 1, 0, 1, 0},
      {'G', 'I', 'F', '8', '9', 'a', 0, 0, 1, 0},   {'G', 'I', 'F', '8', '9', 'a', 1, 0, 0, 0},
      {'G', 'I', 'F', '8', '9', 'a', 0, 128, 1, 0},
  };
  for (const auto& header : headers) {
    ImageDimsProbe probe;
    probe.write(header.data(), header.size());
    ImageDimensions dims{};
    EXPECT_FALSE(probe.getDimensions(dims));
  }
}

TEST(ImageDimsProbe, PreservesJpegAndPngDimensions) {
  const std::vector<std::vector<uint8_t>> headers = {
      {0xFF, 0xD8, 0xFF, 0xC0, 0, 17, 8, 0, 2, 0, 3},
      {0x89, 'P', 'N', 'G', 13, 10, 26, 10, 0, 0, 0, 13, 'I', 'H', 'D', 'R', 0, 0, 0, 3, 0, 0, 0, 2},
  };
  for (const auto& header : headers) {
    for (size_t split = 0; split <= header.size(); ++split) {
      ImageDimsProbe probe;
      probe.write(header.data(), split);
      probe.write(header.data() + split, header.size() - split);
      ImageDimensions dims{};
      ASSERT_TRUE(probe.getDimensions(dims));
      EXPECT_EQ(dims.width, 3);
      EXPECT_EQ(dims.height, 2);
    }
  }
}

TEST_F(ChapterHtmlSlimParserTest, StreamsGifDimensionsWithoutExtractingPayload) {
  parser.epub = std::make_shared<Epub>();
  parser.epub->imageBytes = {'G', 'I', 'F', '8', '9', 'a', 1, 0, 1, 0};
  parser.imageRendering = 0;
  const ScopedTempDir tempDir;
  const auto imagePath = tempDir.path() / "gif-probe-0.gif";
  parser.imageBasePath = imagePath.string().substr(0, imagePath.string().size() - 5);
  Epub::enableGifProbeForTest = true;
  const char* attrs[] = {"src", "probe.gif", nullptr};
  ChapterHtmlSlimParser::startElement(&parser, "body", nullptr);
  ChapterHtmlSlimParser::startElement(&parser, "img", attrs);
  EXPECT_EQ(parser.epub->headerProbes, 1u);
  EXPECT_EQ(parser.epub->fullExtractions, 0u);
  EXPECT_FALSE(std::filesystem::exists(imagePath));
}

TEST_F(ChapterHtmlSlimParserTest, AbandonedLayoutStopsExtractingLines) {
  ParsedText text;
  for (int i = 0; i < 100; ++i) text.addWord("word", EpdFontFamily::REGULAR);
  bool stop = false;
  size_t lines = 0;
  text.layoutAndExtractLines(
      renderer, 0, 80,
      [&](std::unique_ptr<TextBlock>, uint32_t) {
        ++lines;
        stop = true;
      },
      true, 0, 100, SIZE_MAX, &stop);
  EXPECT_EQ(lines, 1u);
}

class ParserStopTest : public ChapterHtmlSlimParserTest {};

TEST_P(ParserStopTest, PageCallbackStopsParsingAndClosesFile) {
  std::string html = "<html><body>";
  for (int i = 0; i < 100; ++i) html += GetParam();
  html += "</body></html>";
  const ScopedTempDir tempDir;
  filepath = (tempDir.path() / "parser-stop.xhtml").string();
  {
    HalFile file;
    ASSERT_TRUE(file.open(filepath.c_str(), "wb"));
    ASSERT_EQ(file.write(html.data(), html.size()), html.size());
  }
  renderer.sdFont = true;
  parser.viewportWidth = 160;
  parser.viewportHeight = 32;
  unsigned pages = 0;
  size_t fontPreparationsAtStop = 0;
  parser.completePageFn = [&](std::unique_ptr<Page> page, auto, auto, auto) {
    ASSERT_NE(page, nullptr);
    ++pages;
    fontPreparationsAtStop = renderer.fontPreparations;
    parser.requestStop();
  };
  EXPECT_FALSE(parser.parseAndBuildPages());
  EXPECT_EQ(pages, 1u);
  EXPECT_EQ(renderer.fontPreparations, fontPreparationsAtStop);
  EXPECT_EQ(parser.xmlParser_, nullptr);
  EXPECT_FALSE(parser.parseFile_.isOpen());
}

INSTANTIATE_TEST_SUITE_P(
    FlowBoundaries, ParserStopTest,
    ::testing::Values("<p>one two three four five six seven eight</p>", "one two three four five six seven eight ",
                      "<p>one two three four five six</p><hr/>",
                      "<table><tr><td>one two three four</td><td>five six seven eight</td></tr></table>"));

TEST_F(ChapterHtmlSlimParserTest, StopDuringFinalFlushDoesNotEmitAnotherPage) {
  parser.viewportWidth = 80;
  parser.viewportHeight = 32;
  for (int i = 0; i < 100; ++i) parser.currentTextBlock->addWord("word", EpdFontFamily::REGULAR);
  unsigned pages = 0;
  parser.completePageFn = [&](std::unique_ptr<Page> page, auto, auto, auto) {
    ASSERT_NE(page, nullptr);
    ++pages;
    parser.requestStop();
  };
  EXPECT_FALSE(parser.finishParse());
  EXPECT_EQ(pages, 1u);
}

TEST_F(ChapterHtmlSlimParserTest, RubySurvivesPartialParagraphExtraction) {
  ParsedText text;
  text.addWord("a", EpdFontFamily::REGULAR);
  text.addWord("b", EpdFontFamily::REGULAR);
  text.addWord("c", EpdFontFamily::REGULAR);
  text.setRubyForWordAt(2, "c");
  size_t lines = 0;
  text.layoutAndExtractLines(
      renderer, 0, 20,
      [&](std::unique_ptr<TextBlock> line, auto) {
        ++lines;
        EXPECT_TRUE(line->getRubyTexts().empty());
      },
      false);
  EXPECT_EQ(lines, 1u);
  const size_t retainedWords = text.size();
  ASSERT_GT(retainedWords, 0u);
  ASSERT_LT(retainedWords, 3u);
  text.layoutAndExtractLines(renderer, 0, 200, [&](std::unique_ptr<TextBlock> line, auto) {
    ++lines;
    ASSERT_EQ(line->getRubyTexts().size(), retainedWords);
    EXPECT_EQ(line->getRubyTexts().back(), "c");
    for (size_t i = 0; i + 1 < retainedWords; ++i) EXPECT_TRUE(line->getRubyTexts()[i].empty());
  });
  EXPECT_EQ(lines, 2u);
}

TEST_F(ChapterHtmlSlimParserTest, UnequalTableCellsAndRubySurvivePageBreaks) {
  parser.viewportWidth = 240;
  parser.viewportHeight = 32;
  parser.tableRowCells.reserve(2);
  std::multiset<std::string> expected;
  for (int column = 0; column < 2; ++column) {
    auto cell = std::make_unique<ParsedText>();
    for (int index = 0; index < (column == 0 ? 30 : 3); ++index) {
      const auto word = std::string(column == 0 ? "left" : "right") + std::to_string(index);
      expected.insert(word);
      cell->addWord(word, EpdFontFamily::REGULAR);
    }
    if (column == 0) cell->setRubyGroupAt(0, 2, "reading");
    parser.tableRowCells.push_back(std::move(cell));
  }
  std::multiset<std::string> actual;
  unsigned pages = 0;
  unsigned rubyLines = 0;
  auto inspect = [&](std::unique_ptr<Page> page, auto, auto, auto) {
    ++pages;
    for (const auto& element : page->elements) {
      if (element->getTag() != TAG_PageLine) continue;
      const auto& line = static_cast<const PageLine&>(*element);
      const auto& block = *line.getBlock();
      ASSERT_TRUE(block.valid());
      EXPECT_LE(element->yPos + 16 + block.getRubyShift(12), parser.viewportHeight);
      rubyLines += block.hasRuby();
      for (uint16_t word = 0; word < block.wordCount(); ++word) actual.insert(block.wordText(word));
    }
  };
  parser.completePageFn = inspect;
  parser.finishTableRow();
  ASSERT_NE(parser.currentPage, nullptr);
  inspect(std::move(parser.currentPage), 0, 0, 0);
  EXPECT_GT(pages, 2u);
  EXPECT_EQ(rubyLines, 1u);
  EXPECT_EQ(actual, expected);
  for (const auto& lines : parser.tableCellLines) EXPECT_TRUE(lines.empty());
}

TEST(ReaderFontSizes, BuiltinVariantsStayInFamilyAndRespectSizeBounds) {
  for (const auto& family : {
           std::array{NOTOSANS_12_FONT_ID, NOTOSANS_14_FONT_ID, NOTOSANS_16_FONT_ID, NOTOSANS_18_FONT_ID},
       }) {
    EXPECT_EQ(builtinReaderFontVariant(family[1], 1.0f), family[1]);
    EXPECT_EQ(builtinReaderFontVariant(family[1], 2.0f), family[3]);
    EXPECT_EQ(builtinReaderFontVariant(family[1], 1.17f), family[2]);
    EXPECT_EQ(builtinReaderFontVariant(family[1], 0.83f), family[0]);
    EXPECT_EQ(builtinReaderFontVariant(family[3], 0.9f), family[2]);
    EXPECT_EQ(builtinReaderFontVariant(family[0], 0.5f), family[0]);
    EXPECT_EQ(builtinReaderFontVariant(family[3], 3.0f), family[3]);
    EXPECT_EQ(builtinReaderFontVariant(family[0], 1.25f), family[1]);  // ties keep the smaller size
  }
  EXPECT_EQ(builtinReaderFontVariant(12345, 2.0f), 0);
}

TEST_F(ChapterHtmlSlimParserTest, BlockFontScaleUsesProviderAndFallsBackToBodyFont) {
  installBuiltinVariants(renderer);
  for (const int id : {NOTOSANS_12_FONT_ID, NOTOSANS_14_FONT_ID, NOTOSANS_16_FONT_ID, NOTOSANS_18_FONT_ID}) {
    renderer.fontMap.emplace(id, EpdFontFamily(12, nullptr));
  }
  parser.fontId = NOTOSANS_14_FONT_ID;
  EXPECT_EQ(parser.fontIdForScale(1.0f), NOTOSANS_14_FONT_ID);
  EXPECT_EQ(parser.fontIdForScale(2.0f), NOTOSANS_18_FONT_ID);
  EXPECT_EQ(parser.fontIdForScale(1.17f), NOTOSANS_16_FONT_ID);
  EXPECT_EQ(parser.fontIdForScale(0.83f), NOTOSANS_12_FONT_ID);
  EXPECT_EQ(parser.fontIdForScale(0.96f), NOTOSANS_14_FONT_ID);
  EXPECT_EQ(parser.fontIdForScale(1.04f), NOTOSANS_14_FONT_ID);
  parser.fontId = 54321;  // family not registered with the renderer
  EXPECT_EQ(parser.fontIdForScale(2.0f), 54321);
  parser.fontId = 12345;  // SD or vector font: never rescaled
  EXPECT_EQ(parser.fontIdForScale(2.0f), 12345);
}

TEST(FontVariantProvider, NearUnitScalesKeepBaseFontWithoutResolving) {
  int calls = 0;
  FontVariantProvider provider{&calls, [](void* ctx, int, float) {
                                 ++*static_cast<int*>(ctx);
                                 return 42;
                               }};
  for (const int font : {NOTOSANS_14_FONT_ID, NOTOSANS_16_FONT_ID, 7}) {
    for (const float scale : {0.96f, 0.99f, 1.0f, 1.04f}) EXPECT_EQ(provider.resolveFont(font, scale), font);
  }
  EXPECT_EQ(calls, 0);
  EXPECT_EQ(provider.resolveFont(7, 0.94f), 42);
  EXPECT_EQ(calls, 1);
}

TEST_F(ChapterHtmlSlimParserTest, BuiltinFontSelectionDelegatesToInstalledProvider) {
  parser.fontId = NOTOSANS_14_FONT_ID;
  int calls = 0;
  renderer.setFontVariantProvider({&calls, [](void* ctx, const int fontId, const float scale) {
                                     ++*static_cast<int*>(ctx);
                                     EXPECT_EQ(fontId, NOTOSANS_14_FONT_ID);
                                     EXPECT_FLOAT_EQ(scale, 0.8f);
                                     return 42;
                                   }});
  EXPECT_EQ(parser.fontIdForScale(0.8f), 42);
  EXPECT_EQ(calls, 1);
}

TEST_F(ChapterHtmlSlimParserTest, MissingVariantProviderFallsBackToBodyFont) {
  parser.fontId = NOTOSANS_14_FONT_ID;
  EXPECT_EQ(renderer.resolveFontVariant(parser.fontId, 2.0f), 0);
  EXPECT_EQ(parser.fontIdForScale(2.0f), parser.fontId);
  EXPECT_EQ(parser.fontIdForScale(0.96f), parser.fontId);
}

TEST_F(ChapterHtmlSlimParserTest, BlockFontScaleInheritsAndUsesHeadingDefaults) {
  parser.blockStyleStack.assign(1, BlockStyle{});
  BlockStyle heading;
  parser.applyBlockFontScale(heading, CssStyle{}, "h2");
  EXPECT_FLOAT_EQ(heading.fontScale, 1.5f);

  CssStyle css;
  css.fontSize = CssLength{0.5f, CssUnit::Em};
  css.defined.fontSize = 1;
  parser.blockStyleStack.push_back(heading);
  BlockStyle child;
  parser.applyBlockFontScale(child, css, "p");
  EXPECT_FLOAT_EQ(child.fontScale, 0.75f);

  css.fontSize = CssLength{1.2f, CssUnit::Rem};
  parser.applyBlockFontScale(child, css, "p");
  EXPECT_FLOAT_EQ(child.fontScale, 1.2f);

  BlockStyle plain;
  const BlockStyle inherited = heading.getCombinedBlockStyle(plain, BlockStyle::CombineAxis::Horizontal);
  EXPECT_FLOAT_EQ(inherited.fontScale, 1.5f);
}

TEST_F(ChapterHtmlSlimParserTest, PageImageDeserializeRejectsMissingImageBlock) {
  const ScopedTempDir tempDir;
  const auto path = tempDir.path() / "missing-image-cache.bin";
  {
    HalFile output;
    ASSERT_TRUE(output.open(path.c_str(), "wb"));
    const int16_t coordinates[] = {0, 0};
    output.write(coordinates, sizeof(coordinates));
  }
  HalFile input;
  ASSERT_TRUE(input.open(path.c_str(), "rb"));
  EXPECT_EQ(PageImage::deserialize(input), nullptr);
}

TEST_P(ChapterHtmlSlimParserTest, KeepsCssVerticalAlignAndInternalLinkMetadata) {
  const char* verticalAlign = GetParam();
  const char* expectedHref = "#note-target";
  const XML_Char* attributes[] = {"href", expectedHref, "style", verticalAlign, nullptr};

  ChapterHtmlSlimParser::startElement(&parser, "a", attributes);
  const uint8_t linkId = parser.currentFootnoteLinkId;
  ASSERT_NE(linkId, 0u);
  ChapterHtmlSlimParser::characterData(&parser, "1", 1);
  ChapterHtmlSlimParser::endElement(&parser, "a");

  ASSERT_EQ(parser.currentTextBlock->size(), 1u);
  const auto style = parser.currentTextBlock->getWordStyleAt(0);
  const auto expectedStyle =
      std::string(verticalAlign).find("super") != std::string::npos ? EpdFontFamily::SUP : EpdFontFamily::SUB;
  EXPECT_NE(static_cast<uint8_t>(style) & static_cast<uint8_t>(expectedStyle), 0u);

  ASSERT_EQ(parser.pendingFootnotes.size(), 1u);
  const FootnoteEntry& footnote = parser.pendingFootnotes.front().entry;
  EXPECT_STREQ(footnote.href, expectedHref);
  ASSERT_EQ(parser.currentTextBlock->wordLinkIds.size(), 1u);
  EXPECT_EQ(parser.currentTextBlock->wordLinkIds.front(), linkId);
  EXPECT_TRUE(parser.currentTextBlock->linkTargetMatches(linkId, parser.currentReference));
}

INSTANTIATE_TEST_SUITE_P(CssVerticalAlign, ChapterHtmlSlimParserTest,
                         ::testing::Values("vertical-align: super", "vertical-align: sub"));

TEST_F(ChapterHtmlSlimParserTest, ParagraphWithHiddenAttributeShouldBeSkipped) {
  const XML_Char* attributes[] = {"hidden", "hidden", nullptr};

  parser.beginParse();
  ChapterHtmlSlimParser::startElement(&parser, "p", attributes);
  ChapterHtmlSlimParser::characterData(&parser, "[HIDDEN]", 8);

  ASSERT_EQ(parser.partWordBufferIndex, 0);
}

TEST_F(ChapterHtmlSlimParserTest, HeaderWithHiddenAttributeShouldBeSkipped) {
  const XML_Char* attributes[] = {"hidden", "hidden", nullptr};

  parser.beginParse();
  ChapterHtmlSlimParser::startElement(&parser, "h1", attributes);
  ChapterHtmlSlimParser::characterData(&parser, "[HIDDEN]", 8);

  ASSERT_EQ(parser.partWordBufferIndex, 0);
}

TEST_F(ChapterHtmlSlimParserTest, HeadingBlocksAreNotHyphenated) {
  const XML_Char* noAttributes[] = {nullptr};
  parser.hyphenationEnabled = true;

  parser.beginParse();
  ChapterHtmlSlimParser::startElement(&parser, "h2", noAttributes);
  ChapterHtmlSlimParser::characterData(&parser, "Title ", 6);
  ASSERT_NE(parser.currentTextBlock, nullptr);
  EXPECT_FALSE(parser.currentTextBlock->isHyphenationEnabled());
  // A line break inside the heading starts another block of the same heading.
  ChapterHtmlSlimParser::startElement(&parser, "br", noAttributes);
  ChapterHtmlSlimParser::endElement(&parser, "br");
  ChapterHtmlSlimParser::characterData(&parser, "More ", 5);
  EXPECT_FALSE(parser.currentTextBlock->isHyphenationEnabled());
  ChapterHtmlSlimParser::endElement(&parser, "h2");

  ChapterHtmlSlimParser::startElement(&parser, "p", noAttributes);
  ChapterHtmlSlimParser::characterData(&parser, "Body ", 5);
  ASSERT_NE(parser.currentTextBlock, nullptr);
  EXPECT_TRUE(parser.currentTextBlock->isHyphenationEnabled());
  ChapterHtmlSlimParser::endElement(&parser, "p");
  parser.abortParse();
}

TEST_F(ChapterHtmlSlimParserTest, SpanWithHiddenAttributeShouldBeSkipped) {
  const XML_Char* attributes[] = {"hidden", "hidden", nullptr};

  parser.beginParse();
  ChapterHtmlSlimParser::startElement(&parser, "p", nullptr);
  ChapterHtmlSlimParser::characterData(&parser, "Before ", 7);
  ChapterHtmlSlimParser::startElement(&parser, "span", attributes);
  ChapterHtmlSlimParser::characterData(&parser, "[HIDDEN]", 8);
  ChapterHtmlSlimParser::endElement(&parser, "span");
  ChapterHtmlSlimParser::characterData(&parser, " After ", 7);

  ASSERT_EQ(parser.currentTextBlock->size(), 2);
  ASSERT_EQ(parser.currentTextBlock->wordAt(0), "Before");
  ASSERT_EQ(parser.currentTextBlock->wordAt(1), "After");
}

TEST_F(ChapterHtmlSlimParserTest, DivWithHiddenAttributeContentShouldBeSkipped) {
  const XML_Char* attributes[] = {"hidden", "hidden", nullptr};

  parser.beginParse();
  ChapterHtmlSlimParser::startElement(&parser, "div", attributes);
  ChapterHtmlSlimParser::startElement(&parser, "p", nullptr);
  ChapterHtmlSlimParser::characterData(&parser, "[HIDDEN]", 8);

  ASSERT_EQ(parser.partWordBufferIndex, 0);
}

TEST_F(ChapterHtmlSlimParserTest, SmallCapsSpanMarksWordsWithoutChangingText) {
  const XML_Char* attributes[] = {"style", "font-variant: small-caps", nullptr};
  parser.beginParse();
  ChapterHtmlSlimParser::startElement(&parser, "p", nullptr);
  ChapterHtmlSlimParser::characterData(&parser, "Plain ", 6);
  ChapterHtmlSlimParser::startElement(&parser, "span", attributes);
  ChapterHtmlSlimParser::characterData(&parser, "Chapter", 7);
  ChapterHtmlSlimParser::endElement(&parser, "span");
  ChapterHtmlSlimParser::characterData(&parser, " after", 6);
  ChapterHtmlSlimParser::endElement(&parser, "p");

  ASSERT_EQ(parser.currentTextBlock->size(), 0u);  // flushed to the page on </p>
  ASSERT_NE(parser.currentPage, nullptr);
  const auto& block = *static_cast<const PageLine&>(*parser.currentPage->elements.front()).getBlock();
  ASSERT_EQ(block.wordCount(), 3);
  EXPECT_STREQ(block.wordText(1), "Chapter");
  EXPECT_EQ(block.wordStyle(0) & EpdFontFamily::SMALL_CAPS, 0);
  EXPECT_NE(block.wordStyle(1) & EpdFontFamily::SMALL_CAPS, 0);
  EXPECT_FALSE(block.wordHasDiscretionaryHyphen(1));  // shares the style byte's high bit
  EXPECT_EQ(block.wordStyle(2) & EpdFontFamily::SMALL_CAPS, 0);
}

TEST_F(ChapterHtmlSlimParserTest, TextTransformChangesStoredText) {
  const XML_Char* upper[] = {"style", "text-transform: uppercase", nullptr};
  const XML_Char* cap[] = {"style", "text-transform: capitalize", nullptr};
  const XML_Char* lower[] = {"style", "text-transform: lowercase", nullptr};
  parser.beginParse();
  ChapterHtmlSlimParser::startElement(&parser, "p", upper);  // block-level, inherited by its text
  ChapterHtmlSlimParser::characterData(&parser, "Dungeon caf\xc3\xa9 ", 14);
  ChapterHtmlSlimParser::startElement(&parser, "span", cap);
  ChapterHtmlSlimParser::characterData(&parser, "\xe2\x80\x9cthe end ", 11);
  ChapterHtmlSlimParser::endElement(&parser, "span");
  ChapterHtmlSlimParser::startElement(&parser, "span", lower);
  ChapterHtmlSlimParser::characterData(&parser, "QUIET", 5);
  ChapterHtmlSlimParser::endElement(&parser, "span");
  ChapterHtmlSlimParser::characterData(&parser, "ly", 2);  // same word, back to uppercase
  ChapterHtmlSlimParser::endElement(&parser, "p");

  ASSERT_NE(parser.currentPage, nullptr);
  const auto& block = *static_cast<const PageLine&>(*parser.currentPage->elements.front()).getBlock();
  ASSERT_EQ(block.wordCount(), 6);
  EXPECT_STREQ(block.wordText(0), "DUNGEON");
  EXPECT_STREQ(block.wordText(1), "CAF\xc3\x89");
  EXPECT_STREQ(block.wordText(2), "\xe2\x80\x9cThe");  // the opening quote is skipped
  EXPECT_STREQ(block.wordText(3), "End");
  EXPECT_STREQ(block.wordText(4), "quiet");
  EXPECT_STREQ(block.wordText(5), "LY");
}

TEST_F(ChapterHtmlSlimParserTest, TextTransformHandlesGreekCapitals) {
  const XML_Char* cap[] = {"style", "text-transform: capitalize", nullptr};
  const XML_Char* lower[] = {"style", "text-transform: lowercase", nullptr};
  parser.beginParse();
  ChapterHtmlSlimParser::startElement(&parser, "p", nullptr);
  ChapterHtmlSlimParser::startElement(&parser, "span", cap);
  ChapterHtmlSlimParser::characterData(&parser, "\xce\x91\xce\xb2\xce\xb3 ", 7);  // Αβγ stays as it is
  ChapterHtmlSlimParser::endElement(&parser, "span");
  ChapterHtmlSlimParser::startElement(&parser, "span", lower);
  ChapterHtmlSlimParser::characterData(&parser, "\xce\x91\xce\x92\xce\x93", 6);  // ΑΒΓ -> αβγ
  ChapterHtmlSlimParser::endElement(&parser, "span");
  ChapterHtmlSlimParser::endElement(&parser, "p");

  ASSERT_NE(parser.currentPage, nullptr);
  const auto& block = *static_cast<const PageLine&>(*parser.currentPage->elements.front()).getBlock();
  ASSERT_EQ(block.wordCount(), 2);
  EXPECT_STREQ(block.wordText(0), "\xce\x91\xce\xb2\xce\xb3");
  EXPECT_STREQ(block.wordText(1), "\xce\xb1\xce\xb2\xce\xb3");
}

TEST_F(ChapterHtmlSlimParserTest, TextTransformHandlesExtendedCyrillicAccentedGreekAndUnmappedLetters) {
  const XML_Char* cap[] = {"style", "text-transform: capitalize", nullptr};
  const XML_Char* lower[] = {"style", "text-transform: lowercase", nullptr};
  const XML_Char* upper[] = {"style", "text-transform: uppercase", nullptr};
  parser.beginParse();
  ChapterHtmlSlimParser::startElement(&parser, "p", nullptr);
  ChapterHtmlSlimParser::startElement(&parser, "span", cap);
  // Європа, Ένα, ßabc must keep their second letter lowercase.
  ChapterHtmlSlimParser::characterData(
      &parser,
      "\xd0\x84\xd0\xb2\xd1\x80\xd0\xbe\xd0\xbf\xd0\xb0 \xce\x88\xce\xbd\xce\xb1 \xc3\x9f"
      "abc ",
      26);
  ChapterHtmlSlimParser::endElement(&parser, "span");
  ChapterHtmlSlimParser::startElement(&parser, "span", lower);
  // ЄВРОПА, Ґ, ΆΝΘΡΩΠΟΣ -> європа, ґ, άνθρωπος.
  ChapterHtmlSlimParser::characterData(&parser,
                                       "\xd0\x84\xd0\x92\xd0\xa0\xd0\x9e\xd0\x9f\xd0\x90 \xd2\x90 "
                                       "\xce\x86\xce\x9d\xce\x98\xce\xa1\xce\xa9\xce\xa0\xce\x9f\xce\xa3 ",
                                       33);
  ChapterHtmlSlimParser::endElement(&parser, "span");
  ChapterHtmlSlimParser::startElement(&parser, "span", upper);
  // європа, ґ, ελλάδα -> ЄВРОПА, Ґ, ΕΛΛΆΔΑ.
  ChapterHtmlSlimParser::characterData(
      &parser,
      "\xd1\x94\xd0\xb2\xd1\x80\xd0\xbe\xd0\xbf\xd0\xb0 \xd2\x91 \xce\xb5\xce\xbb\xce\xbb\xce\xac\xce\xb4\xce\xb1", 28);
  ChapterHtmlSlimParser::endElement(&parser, "span");
  ChapterHtmlSlimParser::endElement(&parser, "p");

  ASSERT_NE(parser.currentPage, nullptr);
  const auto& block = *static_cast<const PageLine&>(*parser.currentPage->elements.front()).getBlock();
  ASSERT_EQ(block.wordCount(), 9);
  EXPECT_STREQ(block.wordText(0), "\xd0\x84\xd0\xb2\xd1\x80\xd0\xbe\xd0\xbf\xd0\xb0");
  EXPECT_STREQ(block.wordText(1), "\xce\x88\xce\xbd\xce\xb1");
  EXPECT_STREQ(block.wordText(2),
               "\xc3\x9f"
               "abc");
  EXPECT_STREQ(block.wordText(3), "\xd1\x94\xd0\xb2\xd1\x80\xd0\xbe\xd0\xbf\xd0\xb0");
  EXPECT_STREQ(block.wordText(4), "\xd2\x91");
  EXPECT_STREQ(block.wordText(5), "\xce\xac\xce\xbd\xce\xb8\xcf\x81\xcf\x89\xcf\x80\xce\xbf\xcf\x83");
  EXPECT_STREQ(block.wordText(6), "\xd0\x84\xd0\x92\xd0\xa0\xd0\x9e\xd0\x9f\xd0\x90");
  EXPECT_STREQ(block.wordText(7), "\xd2\x90");
  EXPECT_STREQ(block.wordText(8), "\xce\x95\xce\x9b\xce\x9b\xce\x86\xce\x94\xce\x91");
}

TEST_F(ChapterHtmlSlimParserTest, CapitalizeHandlesNoBreakSpacesNonePrefixAndPostTableText) {
  const XML_Char* cap[] = {"style", "text-transform: capitalize", nullptr};
  const XML_Char* none[] = {"style", "text-transform: none", nullptr};
  parser.beginParse();
  ChapterHtmlSlimParser::startElement(&parser, "div", cap);
  ChapterHtmlSlimParser::startElement(&parser, "p", nullptr);
  ChapterHtmlSlimParser::characterData(&parser,
                                       "chapter\xc2\xa0one\xe2\x80\xaf"
                                       "two ",
                                       20);
  ChapterHtmlSlimParser::startElement(&parser, "span", none);
  ChapterHtmlSlimParser::characterData(&parser, "foo", 3);
  ChapterHtmlSlimParser::endElement(&parser, "span");
  ChapterHtmlSlimParser::characterData(&parser, "bar", 3);
  ChapterHtmlSlimParser::endElement(&parser, "p");
  ChapterHtmlSlimParser::startElement(&parser, "table", nullptr);
  ChapterHtmlSlimParser::startElement(&parser, "tr", nullptr);
  ChapterHtmlSlimParser::startElement(&parser, "td", nullptr);
  ChapterHtmlSlimParser::characterData(&parser, "cell", 4);
  ChapterHtmlSlimParser::endElement(&parser, "td");
  ChapterHtmlSlimParser::endElement(&parser, "tr");
  ChapterHtmlSlimParser::endElement(&parser, "table");
  ChapterHtmlSlimParser::characterData(&parser, "after", 5);
  ChapterHtmlSlimParser::endElement(&parser, "div");
  parser.makePages();

  ASSERT_NE(parser.currentPage, nullptr);
  std::vector<std::vector<std::string>> lines;
  for (const auto& element : parser.currentPage->elements) {
    if (element->getTag() != TAG_PageLine) continue;
    const auto& block = *static_cast<const PageLine&>(*element).getBlock();
    std::vector<std::string> words;
    for (int i = 0; i < block.wordCount(); ++i) words.emplace_back(block.wordText(i));
    lines.push_back(std::move(words));
  }
  EXPECT_EQ(lines, (std::vector<std::vector<std::string>>{
                       {"Chapter", " ", "One", " ", "Two", "foo", "bar"},
                       {"Cell"},
                       {"After"},
                   }));
}

TEST_F(ChapterHtmlSlimParserTest, CapitalizeRestartsAfterPreservedSpaces) {
  const XML_Char* pre[] = {"style", "white-space: pre; text-transform: capitalize", nullptr};
  parser.beginParse();
  ChapterHtmlSlimParser::startElement(&parser, "p", pre);
  ChapterHtmlSlimParser::characterData(&parser, "one two", 7);
  ChapterHtmlSlimParser::endElement(&parser, "p");

  ASSERT_NE(parser.currentPage, nullptr);
  const auto& block = *static_cast<const PageLine&>(*parser.currentPage->elements.front()).getBlock();
  std::string text;
  for (int i = 0; i < block.wordCount(); ++i) text += block.wordText(i);
  EXPECT_EQ(text, "One Two");
}

TEST_F(ChapterHtmlSlimParserTest, SmallCapsCompanionFontMetricsArePrepared) {
  renderer.sdFont = true;
  renderer.smallCapsCompanion = 77;
  ParsedText text;
  for (int i = 0; i < 3; ++i) text.addWord("abcdefghi", EpdFontFamily::SMALL_CAPS);
  size_t lines = 0;
  text.layoutAndExtractLines(renderer, 0, 480, [&](std::unique_ptr<TextBlock>, auto) { ++lines; });
  EXPECT_EQ(lines, 1u);
  // The companion's capitals were measured from its prepared advances, not from SD.
  EXPECT_EQ(renderer.coldMeasurements, 0u);
}

TEST_F(ChapterHtmlSlimParserTest, SmallCapsMetricsArePreparedForEachInlineFont) {
  renderer.sdFont = true;
  ParsedText text;
  const uint8_t slot = text.sizeSlotFor(0.8f);
  text.setSizeSlotFontId(slot, 42);
  text.addWord("Chapter", EpdFontFamily::SMALL_CAPS);
  text.addWord("other", static_cast<EpdFontFamily::Style>(EpdFontFamily::BOLD | EpdFontFamily::SMALL_CAPS), false,
               false, 8, 0, slot);
  size_t lines = 0;
  text.layoutAndExtractLines(renderer, 0, 480, [&](std::unique_ptr<TextBlock> line, auto) {
    ++lines;
    ASSERT_EQ(line->wordCount(), 2);
    EXPECT_STREQ(line->wordText(0), "Chapter");
    EXPECT_STREQ(line->wordText(1), "other");
    EXPECT_EQ(line->wordFontId(1, 0), 42);
    EXPECT_NE(line->wordStyle(1) & EpdFontFamily::SMALL_CAPS, 0);
  });
  EXPECT_EQ(lines, 1u);
  EXPECT_EQ(renderer.coldMeasurements, 0u);
}

class ChapterPageBreakTest : public ChapterHtmlSlimParserTest {
 protected:
  unsigned pages = 0;
  void SetUp() override {
    ChapterHtmlSlimParserTest::SetUp();
    parser.completePageFn = [this](std::unique_ptr<Page>, uint16_t, uint16_t, uint32_t) { ++pages; };
    parser.beginParse();
  }
  void paragraph(const char* text, const char* style = nullptr) {
    const XML_Char* attributes[] = {"style", style, nullptr};
    ChapterHtmlSlimParser::startElement(&parser, "p", style ? attributes : nullptr);
    ChapterHtmlSlimParser::characterData(&parser, text, static_cast<int>(strlen(text)));
    ChapterHtmlSlimParser::endElement(&parser, "p");
  }
};

TEST_F(ChapterPageBreakTest, BreakBeforeStartsNewPage) {
  paragraph("one");
  paragraph("two");
  EXPECT_EQ(pages, 0u);
  paragraph("three", "page-break-before: always");
  EXPECT_EQ(pages, 1u);
}

TEST_F(ChapterPageBreakTest, BreakAfterAppliesToFollowingContent) {
  paragraph("one", "break-after: page");
  EXPECT_EQ(pages, 0u);
  paragraph("two");
  EXPECT_EQ(pages, 1u);
}

TEST_F(ChapterPageBreakTest, AvoidAndEmptyPageDoNotBreak) {
  paragraph("first", "page-break-before: always");
  paragraph("second", "page-break-before: avoid");
  EXPECT_EQ(pages, 0u);
}

TEST_F(ChapterPageBreakTest, ContainerBreaksOnceBeforeItsFirstChild) {
  paragraph("zero");
  const XML_Char* attributes[] = {"style", "page-break-before: always", nullptr};
  ChapterHtmlSlimParser::startElement(&parser, "div", attributes);
  paragraph("a");
  paragraph("b");
  ChapterHtmlSlimParser::endElement(&parser, "div");
  paragraph("c");
  EXPECT_EQ(pages, 1u);
}

class ChapterBlockDecorationTest : public ChapterHtmlSlimParserTest {
 protected:
  std::vector<std::unique_ptr<Page>> pages;
  ScopedTempDir cssDir;
  void SetUp() override {
    ChapterHtmlSlimParserTest::SetUp();
    parser.completePageFn = [this](std::unique_ptr<Page> page, uint16_t, uint16_t, uint32_t) {
      pages.push_back(std::move(page));
    };
    parser.beginParse();
  }
  void open(const char* tag, const char* style) {
    const XML_Char* attributes[] = {"style", style, nullptr};
    ChapterHtmlSlimParser::startElement(&parser, tag, style ? attributes : nullptr);
  }
  void text(const std::string& value) {
    ChapterHtmlSlimParser::characterData(&parser, value.c_str(), static_cast<int>(value.size()));
  }
  void close(const char* tag) { ChapterHtmlSlimParser::endElement(&parser, tag); }
  void loadFirstLineCss(const std::string& css) {
    const auto cssPath = cssDir.path() / "first-line.css";
    {
      HalFile output;
      ASSERT_TRUE(output.open(cssPath.c_str(), "wb"));
      output.write(css.data(), css.size());
    }
    HalFile input;
    ASSERT_TRUE(input.open(cssPath.c_str(), "rb"));
    ASSERT_EQ(cssParser.loadFromStream(input), CssParser::ParseResult::Complete);
  }
  static std::string words(int count) {
    std::string result;
    for (int i = 0; i < count; ++i) result += "word ";
    return result;
  }
  std::vector<const PageElement*> elementsWithTag(PageElementTag tag) {
    std::vector<const PageElement*> found;
    if (parser.currentPage) pages.push_back(std::move(parser.currentPage));
    for (const auto& page : pages) {
      for (const auto& element : page->elements) {
        if (element->getTag() == tag) found.push_back(element.get());
      }
    }
    return found;
  }
  int frameHeight(const PageElement* frame) {
    const auto path = cssDir.path() / "frame.bin";
    {
      HalFile output;
      EXPECT_TRUE(output.open(path.c_str(), "wb"));
      serialization::BufferedFileWriter buffered(output, 64);
      EXPECT_TRUE(const_cast<PageElement*>(frame)->serialize(buffered));
      EXPECT_TRUE(buffered.flush());
    }
    HalFile input;
    EXPECT_TRUE(input.open(path.c_str(), "rb"));
    uint16_t fields[4] = {};  // x, y, width, height
    EXPECT_EQ(input.read(fields, sizeof(fields)), static_cast<int>(sizeof(fields)));
    return fields[3];
  }
};

// 90% of a 25 px font spaces lines 23 px apart, less than the font's 34 px line height.
class ChapterTightSpacingTest : public ChapterBlockDecorationTest {
 protected:
  static constexpr int GLYPH_HEIGHT = 34;
  void SetUp() override {
    ChapterBlockDecorationTest::SetUp();
    renderer.fontLineHeights[0] = GLYPH_HEIGHT;
    renderer.fontSizePixels[0] = 25;
    renderer.fontAscenders[0] = 28;
    parser.lineCompression = 0.9f;
    parser.viewportHeight = 69;
  }
};

TEST_F(ChapterTightSpacingTest, FontSizeLineSpacingKeepsLastLineInsidePage) {
  open("p", nullptr);
  text(words(80));
  close("p");
  ASSERT_TRUE(parser.finishParse());
  ASSERT_GE(pages.size(), 2u);
  bool checkedSpacing = false;
  for (const auto& page : pages) {
    int previousY = -1;
    for (const auto& element : page->elements) {
      if (element->getTag() != TAG_PageLine) continue;
      EXPECT_LE(element->yPos + GLYPH_HEIGHT, parser.viewportHeight);
      if (previousY >= 0) {
        EXPECT_EQ(element->yPos - previousY, 23);
        checkedSpacing = true;
      }
      previousY = element->yPos;
    }
  }
  EXPECT_TRUE(checkedSpacing);
}

TEST_F(ChapterTightSpacingTest, TightTableLinesStayTogetherAndInsidePage) {
  open("table", nullptr);
  parser.tableColumnWidths = {240, 240};
  parser.tableColumnCount = 2;
  open("tr", nullptr);
  for (int column = 0; column < 2; ++column) {
    open("td", nullptr);
    text(words(80));
    close("td");
  }
  ASSERT_FALSE(parser.tableRowStacked);
  close("tr");
  close("table");
  ASSERT_TRUE(parser.finishParse());
  ASSERT_GE(pages.size(), 2u);
  for (const auto& page : pages) {
    std::map<int, int> columnsAtY;
    for (const auto& element : page->elements) {
      if (element->getTag() != TAG_PageLine) continue;
      EXPECT_LE(element->yPos + GLYPH_HEIGHT, parser.viewportHeight);
      ++columnsAtY[element->yPos];
    }
    for (const auto& [y, columns] : columnsAtY) {
      EXPECT_EQ(columns, 2) << "at y=" << y;
    }
  }
}

TEST_F(ChapterBlockDecorationTest, RepeatedSectionBreaksEachAddOneLine) {
  for (int breaks = 1; breaks <= 3; ++breaks) {
    open("p", "margin-top: 1px");
    text("Before");
    close("p");
    const int before = parser.currentPageNextY;
    for (int i = 0; i < breaks; ++i) {
      const XML_Char* attrs[] = {"class", "section-br", "style", "display: block", nullptr};
      ChapterHtmlSlimParser::startElement(&parser, "br", attrs);
      close("br");
    }
    EXPECT_EQ(parser.currentPageNextY - before, breaks * renderer.getLineHeight(0));
    open("p", "margin-top: 1px");
    text("After");
    close("p");
  }
}

TEST_F(ChapterBlockDecorationTest, AdjoiningVerticalMarginsCollapse) {
  const auto paragraph = [this](const char* style) {
    open("p", style);
    text("Text");
    close("p");
  };
  paragraph("margin: 16px 0");
  paragraph("margin: 16px 0");
  paragraph("margin: 24px 0 5px");
  // The container's bottom margin separates it from what follows, not the paragraph after that.
  open("blockquote", "margin: 20px 0");
  paragraph("margin: 5px 0");
  close("blockquote");
  paragraph("margin: 8px 0 0");
  // Padding keeps the margins on its two sides apart.
  open("blockquote", "margin-bottom: 20px; padding-bottom: 6px");
  paragraph("margin-bottom: 5px");
  close("blockquote");
  paragraph("margin: 8px 0 7px");
  // An empty line between two paragraphs is content, so nothing collapses through it.
  open("br", nullptr);
  close("br");
  paragraph("margin-top: 7px");

  const int lineHeight = renderer.getLineHeight(0);
  const int expectedGaps[] = {16, 24, 20, 20, 0, 5 + 6 + 20, 7 + lineHeight + 7};
  const auto lines = elementsWithTag(TAG_PageLine);
  ASSERT_EQ(lines.size(), std::size(expectedGaps) + 1);
  for (size_t i = 0; i < std::size(expectedGaps); ++i) {
    EXPECT_EQ(lines[i + 1]->yPos - lines[i]->yPos - lineHeight, expectedGaps[i]) << "after line " << i;
  }
}

TEST_F(ChapterBlockDecorationTest, SpacingOfAnEmptyLeadingContainerStaysAboveTheText) {
  open("div", "margin-bottom: 30px");
  close("div");
  open("p", nullptr);
  text("First");
  close("p");
  open("p", nullptr);
  text("Second");
  close("p");
  const auto lines = elementsWithTag(TAG_PageLine);
  ASSERT_EQ(lines.size(), 2u);
  EXPECT_EQ(lines[0]->yPos, 30);
  EXPECT_EQ(lines[1]->yPos, 30 + renderer.getLineHeight(0));
}

TEST_F(ChapterBlockDecorationTest, FrameMarginCollapsesOnlyBelowTheFrame) {
  open("div", "border: 1px solid; padding-bottom: 10px; margin-bottom: 12px");
  open("p", "margin-bottom: 15px");
  text("Framed");
  close("p");
  close("div");
  open("p", "margin-top: 4px");
  text("After");
  close("p");
  const auto lines = elementsWithTag(TAG_PageLine);
  ASSERT_EQ(lines.size(), 2u);
  const int framePadding = 10 + 1;  // padding and border below the framed line
  EXPECT_EQ(lines[1]->yPos - lines[0]->yPos, renderer.getLineHeight(0) + framePadding + 12);
}

TEST_F(ChapterBlockDecorationTest, InlineBreakDoesNotAddParagraphSpacing) {
  parser.extraParagraphSpacing = true;
  open("p", "margin-top: 1px; margin-bottom: 9px");
  text("First");
  open("br", nullptr);
  close("br");
  text("Second");
  close("p");
  const auto lines = elementsWithTag(TAG_PageLine);
  ASSERT_EQ(lines.size(), 2u);
  EXPECT_EQ(lines[1]->yPos - lines[0]->yPos, renderer.getLineHeight(0));
}

TEST_F(ChapterBlockDecorationTest, ImageContainerMarginsApplyOnce) {
  parser.epub = std::make_shared<Epub>();
  parser.epub->imageBytes = {'G', 'I', 'F', '8', '9', 'a', 0x90, 0x01, 0x2C, 0x01};  // 400x300
  parser.imageRendering = 0;
  const ScopedTempDir tempDir;
  parser.imageBasePath = (tempDir.path() / "image-").string();
  Epub::enableGifProbeForTest = true;
  parser.viewportHeight = 2000;
  open("p", "margin-bottom: 10px");
  text("Before");
  close("p");
  open("div", "margin: 16px 0 20px");
  const XML_Char* attributes[] = {"src", "logo.gif", "style", "width: 40px", nullptr};
  ChapterHtmlSlimParser::startElement(&parser, "img", attributes);
  close("img");
  close("div");
  for (int i = 0; i < 2; ++i) {
    open("p", "margin-top: 5px");
    text("After");
    close("p");
  }
  const auto images = elementsWithTag(TAG_PageImage);
  const auto lines = elementsWithTag(TAG_PageLine);
  ASSERT_EQ(images.size(), 1u);
  ASSERT_EQ(lines.size(), 3u);
  const int lineHeight = renderer.getLineHeight(0);
  EXPECT_EQ(images[0]->yPos - lines[0]->yPos, lineHeight + 16);
  EXPECT_EQ(lines[1]->yPos - images[0]->yPos, 30 + 20);
  EXPECT_EQ(lines[2]->yPos - lines[1]->yPos, lineHeight + 5);
}

TEST_F(ChapterBlockDecorationTest, HugeSpacingBelowAnImageKeepsItOnThePage) {
  parser.epub = std::make_shared<Epub>();
  parser.epub->imageBytes = {'G', 'I', 'F', '8', '9', 'a', 0x90, 0x01, 0x2C, 0x01};  // 400x300
  parser.imageRendering = 0;
  const ScopedTempDir tempDir;
  parser.imageBasePath = (tempDir.path() / "image-").string();
  Epub::enableGifProbeForTest = true;
  parser.viewportHeight = 40;
  open("p", nullptr);
  text("Before");
  close("p");
  open("div", "margin-bottom: 20000px; padding-bottom: 20000px");
  const XML_Char* attributes[] = {"src", "logo.gif", "style", "width: 40px", nullptr};
  ChapterHtmlSlimParser::startElement(&parser, "img", attributes);
  close("img");
  close("div");
  const auto images = elementsWithTag(TAG_PageImage);
  ASSERT_EQ(images.size(), 1u);
  EXPECT_LE(images[0]->yPos + 30, parser.viewportHeight);
}

TEST_F(ChapterBlockDecorationTest, ManyEmptyPaddedContainersStillBreakThePage) {
  open("p", nullptr);
  text("Before");
  close("p");
  for (int i = 0; i < 1000; ++i) {
    open("div", "padding-bottom: 40px");
    close("div");
  }
  open("p", nullptr);
  text("After");
  close("p");
  const auto lines = elementsWithTag(TAG_PageLine);
  ASSERT_EQ(lines.size(), 2u);
  EXPECT_EQ(pages.size(), 2u);
  EXPECT_EQ(lines[1]->yPos, 0);
}

TEST_F(ChapterBlockDecorationTest, HugeMarginBelowACarriedHeadingKeepsTextOnThePage) {
  parser.viewportHeight = 200;
  open("p", nullptr);
  text("Before");
  close("p");
  open("div", "margin-bottom: 190px");
  open("h1", nullptr);
  text("Title");
  close("h1");
  close("div");
  for (const char* line : {"One", "Next"}) {
    open("p", nullptr);
    text(line);
    close("p");
  }
  const auto lines = elementsWithTag(TAG_PageLine);
  ASSERT_EQ(lines.size(), 4u);
  for (const auto* line : lines) EXPECT_LE(line->yPos + renderer.getLineHeight(0), parser.viewportHeight);
}

TEST_F(ChapterBlockDecorationTest, PaddingKeepsMarginsOfAnEmptyContainerApart) {
  const struct {
    const char* style;
    int gap;
  } cases[] = {
      {"margin: 20px 0 30px", 30},
      {"margin: 20px 0 30px; padding-bottom: 6px", 20 + 6 + 30},
      {"margin: 20px 0 30px; padding-top: 6px", 20 + 6 + 30},
  };
  const auto paragraph = [this]() {
    open("p", nullptr);
    text("Text");
    close("p");
  };
  parser.viewportHeight = 2000;
  // The first container starts the page, the others follow text.
  open("div", cases[1].style);
  close("div");
  paragraph();
  for (const auto& entry : cases) {
    open("div", entry.style);
    close("div");
    paragraph();
  }
  const auto lines = elementsWithTag(TAG_PageLine);
  ASSERT_EQ(lines.size(), std::size(cases) + 1);
  EXPECT_EQ(lines[0]->yPos, cases[1].gap);
  for (size_t i = 0; i < std::size(cases); ++i) {
    EXPECT_EQ(lines[i + 1]->yPos - lines[i]->yPos - renderer.getLineHeight(0), cases[i].gap) << cases[i].style;
  }
}

TEST_F(ChapterBlockDecorationTest, SpacingOfAnEmptyContainerMovesWithItsPageBreak) {
  open("p", nullptr);
  text("Before");
  close("p");
  open("div", "page-break-before: always; margin: 20px 0 30px; padding-bottom: 6px");
  close("div");
  open("p", "page-break-after: always");
  text("After");
  close("p");
  open("div", "margin: 20px 0 30px; padding-bottom: 6px");
  close("div");
  open("p", nullptr);
  text("Last");
  close("p");
  const auto lines = elementsWithTag(TAG_PageLine);
  ASSERT_EQ(lines.size(), 3u);
  EXPECT_EQ(pages.size(), 3u);
  EXPECT_EQ(lines[1]->yPos, 20 + 6 + 30);
  EXPECT_EQ(lines[2]->yPos, 20 + 6 + 30);
}

TEST_F(ChapterBlockDecorationTest, BottomMarginOfAnEmptyContainerFollowsItsPageBreak) {
  open("p", nullptr);
  text("Before");
  close("p");
  open("div", "page-break-before: always; margin-bottom: 30px");
  close("div");
  open("p", nullptr);
  text("After");
  close("p");
  const auto lines = elementsWithTag(TAG_PageLine);
  ASSERT_EQ(lines.size(), 2u);
  EXPECT_EQ(pages.size(), 2u);
  EXPECT_EQ(lines[1]->yPos, 30);
}

TEST_F(ChapterBlockDecorationTest, ContainerSpacingStaysOnItsSideOfAPageBreak) {
  const auto paragraph = [this](const char* style) {
    open("p", style);
    text("Text");
    close("p");
  };
  // Opened after the break: the spacing belongs to the new page.
  paragraph("page-break-after: always");
  open("div", "padding-bottom: 6px; margin-bottom: 30px");
  close("div");
  paragraph("page-break-after: always");
  // Same when the break was inside an earlier container.
  open("div", nullptr);
  paragraph("page-break-after: always");
  close("div");
  open("div", "margin-bottom: 30px");
  close("div");
  paragraph(nullptr);
  open("section", nullptr);
  paragraph("page-break-after: always");
  close("section");
  open("div", "margin-bottom: 30px");
  close("div");
  // Opened before the break: the spacing ends the old page.
  open("div", "padding-bottom: 6px; margin-bottom: 30px");
  paragraph("page-break-after: always");
  close("div");
  open("div", "margin-bottom: 30px");
  paragraph(nullptr);
  const XML_Char* hiddenChapterStart[] = {"id", "chapter", "style", "display: none", nullptr};
  parser.tocAnchors = {"chapter"};
  ChapterHtmlSlimParser::startElement(&parser, "p", hiddenChapterStart);
  close("p");
  close("div");
  paragraph(nullptr);
  const auto lines = elementsWithTag(TAG_PageLine);
  const int lineHeight = renderer.getLineHeight(0);
  const int expected[] = {0, 6 + 30, 0, 30, 30 + lineHeight, 30, 0, 0};
  ASSERT_EQ(lines.size(), std::size(expected));
  for (size_t i = 0; i < lines.size(); ++i) EXPECT_EQ(lines[i]->yPos, expected[i]) << "line " << i;
}

TEST_F(ChapterBlockDecorationTest, TopSpacingAsTallAsThePageLeavesNoBlankPage) {
  parser.viewportHeight = 200;
  open("div", "margin-bottom: 200px");
  close("div");
  open("p", "page-break-after: always");
  text("Text");
  close("p");
  open("div", "margin-bottom: 200px");
  close("div");
  open("p", nullptr);
  open("span", "float: left; font-size: 2em");
  text("T");
  close("span");
  text("he end");
  close("p");
  const auto caps = elementsWithTag(TAG_PageDropCap);
  const auto lines = elementsWithTag(TAG_PageLine);
  ASSERT_EQ(caps.size(), 1u);
  ASSERT_EQ(lines.size(), 2u);
  ASSERT_EQ(pages.size(), 2u);
  EXPECT_EQ(pages[1]->elements.size(), 2u);
  for (const auto* line : lines) EXPECT_EQ(line->yPos, 0);
  EXPECT_LE(caps[0]->yPos, parser.viewportHeight);
}

TEST_F(ChapterBlockDecorationTest, EmptyFrameKeepsItsSpacingAroundAnEmptyChild) {
  parser.viewportHeight = 2000;
  const auto paragraph = [this]() {
    open("p", nullptr);
    text("Text");
    close("p");
  };
  paragraph();
  for (const char* childStyle : {"", "padding-bottom: 6px"}) {
    open("div", "border: 1px solid; padding: 10px; margin-top: 12px");
    open("div", childStyle);
    close("div");
    close("div");
    paragraph();
  }
  const auto lines = elementsWithTag(TAG_PageLine);
  ASSERT_EQ(lines.size(), 3u);
  const int frameSpacing = 12 + 2 * (10 + 1);
  EXPECT_EQ(lines[1]->yPos - lines[0]->yPos, renderer.getLineHeight(0) + frameSpacing);
  EXPECT_EQ(lines[2]->yPos - lines[1]->yPos, renderer.getLineHeight(0) + frameSpacing + 6);
  // The child's padding makes the frame taller; it does not move it.
  const auto frames = elementsWithTag(TAG_PageBorderBox);
  ASSERT_EQ(frames.size(), 2u);
  for (size_t i = 0; i < frames.size(); ++i) {
    EXPECT_EQ(frames[i]->yPos - lines[i]->yPos, renderer.getLineHeight(0) + 12) << "frame " << i;
  }
  EXPECT_EQ(frameHeight(frames[0]), 2 * (10 + 1));
  EXPECT_EQ(frameHeight(frames[1]), 2 * (10 + 1) + 6);
}

TEST_F(ChapterBlockDecorationTest, PaddingOfAnAncestorKeepsMarginsApart) {
  parser.viewportHeight = 2000;
  const auto paragraph = [this](const char* style) {
    open("p", style);
    text("Text");
    close("p");
  };
  paragraph("margin-bottom: 20px");
  open("div", "padding-top: 10px");
  paragraph("margin: 30px 0 20px");
  close("div");
  open("div", "padding-top: 10px");
  open("div", "margin-top: 30px; padding-bottom: 6px");
  close("div");
  close("div");
  paragraph("margin-bottom: 20px");
  // Margins on the same side of the padding still collapse.
  open("div", "margin-top: 25px; padding-top: 10px");
  open("div", "margin-top: 30px");
  paragraph("margin: 15px 0 20px");
  close("div");
  close("div");
  // An element's own margin is above its own padding.
  paragraph("margin-top: 30px; padding-top: 10px");

  const int expectedGaps[] = {20 + 10 + 30, 20 + 10 + 30 + 6, 25 + 10 + 30, 30 + 10};
  const auto lines = elementsWithTag(TAG_PageLine);
  ASSERT_EQ(lines.size(), std::size(expectedGaps) + 1);
  for (size_t i = 0; i < std::size(expectedGaps); ++i) {
    EXPECT_EQ(lines[i + 1]->yPos - lines[i]->yPos - renderer.getLineHeight(0), expectedGaps[i]) << "after line " << i;
  }
}

TEST_F(ChapterBlockDecorationTest, PaddingOfAnAncestorStaysAboveAnEmptyFrame) {
  parser.viewportHeight = 2000;
  open("p", nullptr);
  text("Before");
  close("p");
  open("div", "padding-top: 10px");
  open("div", "border: 1px solid; padding: 10px; margin-top: 12px");
  close("div");
  close("div");
  const auto lines = elementsWithTag(TAG_PageLine);
  const auto frames = elementsWithTag(TAG_PageBorderBox);
  ASSERT_EQ(lines.size(), 1u);
  ASSERT_EQ(frames.size(), 1u);
  EXPECT_EQ(frames[0]->yPos - lines[0]->yPos, renderer.getLineHeight(0) + 10 + 12);
  EXPECT_EQ(frameHeight(frames[0]), 2 * (10 + 1));
}

TEST_F(ChapterBlockDecorationTest, ContainerSpacingStaysOnItsSideOfATableOrRule) {
  parser.viewportHeight = 2000;
  const char* style = "margin: 20px 0 30px; padding: 4px 0 6px";
  const auto paragraph = [this]() {
    open("p", nullptr);
    text("Text");
    close("p");
  };
  paragraph();
  open("div", style);
  open("table", nullptr);
  parser.tableColumnWidths = {240, 240};
  parser.tableColumnCount = 2;
  open("tr", nullptr);
  for (int column = 0; column < 2; ++column) {
    open("td", nullptr);
    text("Cell");
    close("td");
  }
  close("tr");
  close("table");
  close("div");
  paragraph();
  open("div", style);
  open("hr", "margin: 5px 0");
  close("hr");
  close("div");
  paragraph();

  const auto lines = elementsWithTag(TAG_PageLine);
  const auto rules = elementsWithTag(TAG_PageHorizontalRule);
  ASSERT_EQ(lines.size(), 5u);  // text, two cells, text, text
  ASSERT_EQ(rules.size(), 2u);  // the row separator and the rule
  const int lineHeight = renderer.getLineHeight(0);
  EXPECT_EQ(lines[1]->yPos - lines[0]->yPos, lineHeight + 20 + 4);
  const int tableBottom = rules[0]->yPos + 3;  // the separator line and the gap below it
  EXPECT_EQ(lines[3]->yPos - tableBottom, 6 + 30);
  EXPECT_EQ(rules[1]->yPos - lines[3]->yPos, lineHeight + 20 + 4 + 5);
  EXPECT_EQ(lines[4]->yPos - rules[1]->yPos, 2 + 5 + 6 + 30);
}

TEST_F(ChapterBlockDecorationTest, PageBreakBeforeATableMovesTheTable) {
  open("p", nullptr);
  text("Before");
  close("p");
  open("div", "page-break-before: always; margin-bottom: 30px");
  close("div");
  open("table", nullptr);
  parser.tableColumnWidths = {240, 240};
  parser.tableColumnCount = 2;
  open("tr", nullptr);
  for (int column = 0; column < 2; ++column) {
    open("td", nullptr);
    text("Cell");
    close("td");
  }
  close("tr");
  close("table");
  const auto lines = elementsWithTag(TAG_PageLine);
  ASSERT_EQ(lines.size(), 3u);
  ASSERT_EQ(pages.size(), 2u);
  EXPECT_EQ(pages[0]->elements.size(), 1u);
}

TEST_F(ChapterBlockDecorationTest, RuleBelowAHugeMarginStaysOnThePage) {
  parser.viewportHeight = 200;
  open("div", "margin-top: 480px");
  open("hr", nullptr);
  close("hr");
  close("div");
  const auto rules = elementsWithTag(TAG_PageHorizontalRule);
  ASSERT_EQ(rules.size(), 1u);
  EXPECT_LE(rules[0]->yPos + 2, parser.viewportHeight);
}

TEST_F(ChapterBlockDecorationTest, RuleAfterTextDoesNotRepeatTheTextsTopMargin) {
  open("div", "margin-top: 20px");
  text("Before");
  open("hr", "margin: 5px 0");
  close("hr");
  text("After");
  close("div");
  const auto lines = elementsWithTag(TAG_PageLine);
  const auto rules = elementsWithTag(TAG_PageHorizontalRule);
  ASSERT_EQ(lines.size(), 2u);
  ASSERT_EQ(rules.size(), 1u);
  EXPECT_EQ(rules[0]->yPos - lines[0]->yPos, renderer.getLineHeight(0) + 5);
  EXPECT_EQ(lines[1]->yPos - rules[0]->yPos, 2 + 5);
}

TEST_F(ChapterBlockDecorationTest, HugeSpacingOfAnEmptyLeadingContainerStaysInRange) {
  parser.viewportHeight = 200;
  open("div", "margin: 20000px 0; padding-bottom: 1px");
  close("div");
  open("p", nullptr);
  text(words(200));
  close("p");
  const auto lines = elementsWithTag(TAG_PageLine);
  ASSERT_GT(lines.size(), 1u);
  for (const auto* line : lines) {
    EXPECT_GE(line->yPos, 0);
    EXPECT_LE(line->yPos + renderer.getLineHeight(0), parser.viewportHeight);
  }
}

TEST_F(ChapterBlockDecorationTest, HugeTopSpacingOfTextStaysInRange) {
  const struct {
    const char* container;
    const char* paragraph;
  } cases[] = {
      {"margin: 20000px 0; padding-bottom: 1px", "margin-top: 32700px; padding-top: 50px"},
      {"padding-top: 30000px", "padding-top: 30000px"},
  };
  parser.viewportHeight = 200;
  for (const auto& entry : cases) {
    open("div", entry.container);
    close("div");
    open("p", entry.paragraph);
    text("Text");
    close("p");
    open("p", "page-break-after: always");
    text("Next");
    close("p");
  }
  const auto lines = elementsWithTag(TAG_PageLine);
  ASSERT_EQ(lines.size(), 2 * std::size(cases));
  for (const auto* line : lines) {
    EXPECT_GE(line->yPos, 0);
    EXPECT_LE(line->yPos + renderer.getLineHeight(0), parser.viewportHeight);
  }
}

TEST_F(ChapterBlockDecorationTest, HugeSpacingOfAnEmptyLeadingFrameStaysOnThePage) {
  parser.viewportHeight = 200;
  open("div", "border: 1px solid; margin-top: 32700px; padding: 10px");
  open("div", "padding-bottom: 300px");
  close("div");
  close("div");
  open("p", nullptr);
  text("After");
  close("p");
  const auto frames = elementsWithTag(TAG_PageBorderBox);
  const auto lines = elementsWithTag(TAG_PageLine);
  ASSERT_EQ(frames.size(), 1u);
  EXPECT_EQ(frames[0]->yPos, 0);
  EXPECT_EQ(frameHeight(frames[0]), parser.viewportHeight);
  ASSERT_EQ(lines.size(), 1u);
  EXPECT_EQ(lines[0]->yPos, 0);
}

TEST_F(ChapterBlockDecorationTest, HorizontalRuleOnANewPageKeepsItsWholeTopMargin) {
  parser.viewportHeight = 60;
  open("p", "margin-bottom: 10px");
  text("Before");
  close("p");
  open("hr", "margin-top: 40px");
  close("hr");
  const auto rules = elementsWithTag(TAG_PageHorizontalRule);
  ASSERT_EQ(rules.size(), 1u);
  EXPECT_EQ(pages.size(), 2u);
  EXPECT_EQ(rules[0]->yPos, 40);
}

TEST_F(ChapterBlockDecorationTest, HugeMarginBelowACarriedHeadingKeepsDropCapWithItsText) {
  parser.viewportHeight = 200;
  open("p", nullptr);
  text("Before");
  close("p");
  open("div", "margin-bottom: 190px");
  open("h1", nullptr);
  text("Title");
  close("h1");
  close("div");
  open("p", nullptr);
  open("span", "float: left; font-size: 2em");
  text("T");
  close("span");
  text("he end");
  close("p");
  const auto caps = elementsWithTag(TAG_PageDropCap);
  const auto lines = elementsWithTag(TAG_PageLine);
  ASSERT_EQ(caps.size(), 1u);
  ASSERT_EQ(lines.size(), 3u);
  EXPECT_LE(caps[0]->yPos, parser.viewportHeight);
  const auto& capPage = pages.back()->elements;
  ASSERT_EQ(capPage.size(), 2u);
  EXPECT_EQ(capPage[0].get(), caps[0]);
  EXPECT_EQ(capPage[1].get(), lines[2]);
}

TEST_F(ChapterBlockDecorationTest, LeadingBreakDoesNotAddBlankSpace) {
  open("br", nullptr);
  close("br");
  open("p", nullptr);
  text("Start");
  close("p");
  const auto lines = elementsWithTag(TAG_PageLine);
  ASSERT_EQ(lines.size(), 1u);
  EXPECT_EQ(lines[0]->yPos, 0);
}

TEST_F(ChapterBlockDecorationTest, HeadingWeightFollowsCss) {
  open("h2", "font-weight: normal");
  text("Light ");
  open("strong", nullptr);
  text("strong");
  close("strong");
  close("h2");
  open("h2", nullptr);
  text("Default");
  close("h2");
  open("h2", "font-weight: bold");
  text("Bold ");
  open("span", "font-weight: normal");
  text("light");
  close("span");
  close("h2");
  open("h2", "font-weight: 0");
  text("Invalid");
  close("h2");
  open("p", nullptr);
  text("Body");
  close("p");
  const auto lines = elementsWithTag(TAG_PageLine);
  ASSERT_EQ(lines.size(), 5u);
  const auto bold = [&](const size_t line, const size_t word) {
    return (static_cast<const PageLine*>(lines[line])->getBlock()->wordStyle(word) & EpdFontFamily::BOLD) != 0;
  };
  EXPECT_FALSE(bold(0, 0));
  EXPECT_TRUE(bold(0, 1));
  EXPECT_TRUE(bold(1, 0));
  EXPECT_TRUE(bold(2, 0));
  EXPECT_FALSE(bold(2, 1));
  EXPECT_TRUE(bold(3, 0));
  EXPECT_FALSE(bold(4, 0));
}

TEST_F(ChapterBlockDecorationTest, BreakAfterHeadingAddsOneLine) {
  open("h2", nullptr);
  text("Heading");
  close("h2");
  const int before = parser.currentPageNextY;
  open("br", nullptr);
  close("br");
  EXPECT_EQ(parser.currentPageNextY - before, renderer.getLineHeight(0));
}

TEST_F(ChapterBlockDecorationTest, PreWrapPreservesSpacesAndLineBreaksAcrossCallbacks) {
  parser.extraParagraphSpacing = true;
  open("p", "white-space: pre-wrap; text-align: justify");
  text("  first");
  text("  word\n");
  text("second");
  close("p");
  const auto lines = elementsWithTag(TAG_PageLine);
  ASSERT_EQ(lines.size(), 2u);
  const auto& first = *static_cast<const PageLine*>(lines[0])->getBlock();
  ASSERT_EQ(first.wordCount(), 6);
  EXPECT_STREQ(first.wordText(0), " ");
  EXPECT_STREQ(first.wordText(1), " ");
  EXPECT_STREQ(first.wordText(2), "first");
  EXPECT_STREQ(first.wordText(3), " ");
  EXPECT_STREQ(first.wordText(4), " ");
  EXPECT_STREQ(first.wordText(5), "word");
  // Literal spaces use the font's space advance, with no inserted word gaps.
  EXPECT_EQ(first.wordXpos(2) - first.wordXpos(0), 2 * renderer.getSpaceWidth(0, EpdFontFamily::REGULAR));
  EXPECT_EQ(lines[1]->yPos - lines[0]->yPos, renderer.getLineHeight(0));
}

TEST_F(ChapterBlockDecorationTest, BlockEmphasisIsInheritedOverriddenAndRestored) {
  open("blockquote", "font-style: italic");
  open("p", nullptr);
  text("Inherited");
  close("p");
  open("p", "font-style: normal");
  text("Normal");
  close("p");
  open("p", nullptr);
  text("Restored");
  close("p");
  close("blockquote");
  open("p", nullptr);
  text("Outside");
  close("p");
  const auto lines = elementsWithTag(TAG_PageLine);
  ASSERT_EQ(lines.size(), 4u);
  for (size_t i = 0; i < lines.size(); ++i) {
    const auto& block = *static_cast<const PageLine*>(lines[i])->getBlock();
    EXPECT_EQ((block.wordStyle(0) & EpdFontFamily::ITALIC) != 0, i == 0 || i == 2);
  }
}

TEST_F(ChapterBlockDecorationTest, ExplicitFontInheritancePreservesInlineAndBlockEmphasis) {
  open("body", "font-weight:normal;font-style:normal");
  open("div", "font-weight:bold;font-style:italic");
  open("p", "font-weight:inherit;font-style:inherit");
  text("Block ");
  open("small", "font-weight:inherit;font-style:inherit");
  text("Small ");
  close("small");
  open("span", "font-weight:normal;font-style:normal");
  text("Normal ");
  open("span", "font-weight:inherit;font-style:inherit");
  text("Nested ");
  close("span");
  close("span");
  text("Restored");
  close("p");
  close("div");
  open("p", "font-weight:inherit;font-style:inherit");
  text("Outside");
  close("p");
  close("body");
  const auto lines = elementsWithTag(TAG_PageLine);
  std::vector<std::pair<std::string, uint8_t>> actual;
  for (const auto* element : lines) {
    const auto& block = *static_cast<const PageLine*>(element)->getBlock();
    for (uint16_t i = 0; i < block.wordCount(); ++i) actual.emplace_back(block.wordText(i), block.wordStyle(i));
  }
  const uint8_t emphasis = EpdFontFamily::BOLD | EpdFontFamily::ITALIC;
  const std::vector<std::pair<std::string, uint8_t>> expected = {
      {"Block", emphasis}, {"Small", emphasis}, {"Normal", 0}, {"Nested", 0}, {"Restored", emphasis}, {"Outside", 0}};
  EXPECT_EQ(actual, expected);
}

TEST_F(ChapterBlockDecorationTest, InheritReplacesEarlierDeclarationsAndAllowsLaterOverrides) {
  open("body", "font-weight:normal;font-style:normal");
  open("div", "font-weight:bold;font-style:italic");
  open("p", "font-weight:normal;font-style:normal;font-weight:inherit;font-style:inherit");
  text("Inherited");
  close("p");
  open("p", "font-weight:inherit;font-style:inherit;font-weight:normal;font-style:normal");
  text("Normal");
  close("p");
  close("div");
  open("p", "font-weight:bold;font-style:italic;font-weight:inherit;font-style:inherit");
  text("ParentNormal");
  close("p");
  close("body");
  const auto lines = elementsWithTag(TAG_PageLine);
  ASSERT_EQ(lines.size(), 3u);
  for (size_t i = 0; i < lines.size(); ++i) {
    const auto& block = *static_cast<const PageLine*>(lines[i])->getBlock();
    EXPECT_EQ(block.wordStyle(0), i == 0 ? EpdFontFamily::BOLD | EpdFontFamily::ITALIC : 0);
  }
}

TEST_F(ChapterBlockDecorationTest, InheritUsesSemanticParentEmphasisAndRestoresSiblingStyle) {
  open("p", nullptr);
  open("b", nullptr);
  open("i", nullptr);
  open("span", "font-weight:inherit;font-style:inherit");
  text("Inherited");
  close("span");
  close("i");
  close("b");
  text(" Outside");
  close("p");
  const auto lines = elementsWithTag(TAG_PageLine);
  ASSERT_EQ(lines.size(), 1u);
  const auto& block = *static_cast<const PageLine*>(lines[0])->getBlock();
  ASSERT_EQ(block.wordCount(), 2u);
  EXPECT_EQ(block.wordStyle(0), EpdFontFamily::BOLD | EpdFontFamily::ITALIC);
  EXPECT_EQ(block.wordStyle(1), EpdFontFamily::REGULAR);
}

TEST_F(ChapterBlockDecorationTest, FontInheritanceUsesWinningCssRuleBeforeInlineOverride) {
  const ScopedTempDir tempDir;
  const auto path = tempDir.path() / "font-inheritance.css";
  {
    HalFile output;
    ASSERT_TRUE(output.open(path.c_str(), "wb"));
    const std::string css =
        "p{font-weight:bold;font-style:italic}"
        ".inherited{font-weight:normal;font-style:normal}"
        "#inherited{font-weight:inherit;font-style:inherit}";
    ASSERT_EQ(output.write(css.data(), css.size()), css.size());
  }
  {
    HalFile input;
    ASSERT_TRUE(input.open(path.c_str(), "rb"));
    ASSERT_EQ(cssParser.loadFromStream(input), CssParser::ParseResult::Complete);
  }
  open("body", "font-weight:normal;font-style:normal");
  const XML_Char* inherited[] = {"id", "inherited", "class", "inherited", nullptr};
  ChapterHtmlSlimParser::startElement(&parser, "p", inherited);
  text("Normal");
  close("p");
  open("div", "font-weight:bold;font-style:italic");
  ChapterHtmlSlimParser::startElement(&parser, "p", inherited);
  text("Emphasis");
  close("p");
  const XML_Char* overridden[] = {"id", "inherited", "style", "font-weight:normal;font-style:normal", nullptr};
  ChapterHtmlSlimParser::startElement(&parser, "p", overridden);
  text("Override");
  close("p");
  close("div");
  close("body");
  const auto lines = elementsWithTag(TAG_PageLine);
  ASSERT_EQ(lines.size(), 3u);
  for (size_t i = 0; i < lines.size(); ++i) {
    const auto& block = *static_cast<const PageLine*>(lines[i])->getBlock();
    EXPECT_EQ(block.wordStyle(0), i == 1 ? EpdFontFamily::BOLD | EpdFontFamily::ITALIC : 0);
  }
}

TEST_F(ChapterBlockDecorationTest, PreElementPreservesNewlinesWithoutLeakingToFollowingParagraph) {
  open("pre", nullptr);
  text("one\ntwo");
  close("pre");
  open("p", nullptr);
  text("three\nfour");
  close("p");
  const auto lines = elementsWithTag(TAG_PageLine);
  ASSERT_EQ(lines.size(), 3u);
  const auto& last = *static_cast<const PageLine*>(lines[2])->getBlock();
  ASSERT_EQ(last.wordCount(), 2);
  EXPECT_STREQ(last.wordText(0), "three");
  EXPECT_STREQ(last.wordText(1), "four");
}

TEST_F(ChapterBlockDecorationTest, FloatedLeadingSpanBecomesDropCap) {
  open("p", nullptr);
  open("span", "float: left; font-size: 3em");
  text("T");
  close("span");
  text("he " + words(60));
  close("p");

  const auto caps = elementsWithTag(TAG_PageDropCap);
  ASSERT_EQ(caps.size(), 1u);
  EXPECT_STREQ(static_cast<const PageDropCap*>(caps[0])->getText(), "T");
  const auto lines = elementsWithTag(TAG_PageLine);
  ASSERT_GT(lines.size(), 4u);
  // Three lines wrap beside the letter, then text returns to the margin.
  EXPECT_GT(lines[0]->xPos, 0);
  EXPECT_EQ(lines[2]->xPos, lines[0]->xPos);
  EXPECT_EQ(lines[3]->xPos, 0);
  EXPECT_STREQ(static_cast<const PageLine*>(lines[0])->getBlock()->wordText(0), "he");
}

TEST_F(ChapterBlockDecorationTest, DropCapAppliesTextTransformAndAdvancesCapitalize) {
  open("p", "text-transform: capitalize");
  open("span", "float: left; font-size: 3em");
  text("t");
  close("span");
  text("he " + words(30));
  close("p");

  open("p", "text-transform: uppercase");
  open("span", "float: left; font-size: 3em");
  text("t");
  close("span");
  text("he " + words(30));
  close("p");

  const auto caps = elementsWithTag(TAG_PageDropCap);
  ASSERT_EQ(caps.size(), 2u);
  EXPECT_STREQ(static_cast<const PageDropCap*>(caps[0])->getText(), "T");
  EXPECT_STREQ(static_cast<const PageDropCap*>(caps[1])->getText(), "T");
  const auto lines = elementsWithTag(TAG_PageLine);
  ASSERT_GE(lines.size(), 2u);
  EXPECT_STREQ(static_cast<const PageLine*>(lines[0])->getBlock()->wordText(0), "he");
  bool sawUpperHe = false;
  for (const auto* line : lines) {
    const auto& block = *static_cast<const PageLine*>(line)->getBlock();
    if (block.wordCount() > 0 && strcmp(block.wordText(0), "HE") == 0) sawUpperHe = true;
  }
  EXPECT_TRUE(sawUpperHe);
}

TEST_F(ChapterTightSpacingTest, TightDropCapMovesWithAllSpannedLines) {
  open("p", nullptr);
  text("Before");
  close("p");
  ASSERT_EQ(parser.currentPageNextY, 23);
  open("p", nullptr);
  open("span", "float: left; font-size: 2em");
  text("T");
  close("span");
  text("he " + words(50));
  close("p");
  ASSERT_TRUE(parser.finishParse());
  ASSERT_GE(pages.size(), 2u);
  size_t capCount = 0;
  for (size_t index = 0; index < pages.size(); ++index) {
    bool hasCap = false;
    size_t besideCap = 0;
    for (const auto& element : pages[index]->elements) {
      if (element->getTag() == TAG_PageDropCap) {
        hasCap = true;
        ++capCount;
      }
      if (element->getTag() == TAG_PageLine) {
        EXPECT_LE(element->yPos + GLYPH_HEIGHT, parser.viewportHeight);
        if (element->xPos > 0) ++besideCap;
      }
    }
    if (hasCap) {
      EXPECT_GT(index, 0u);
      EXPECT_EQ(besideCap, 2u);
    } else {
      EXPECT_EQ(besideCap, 0u);
    }
  }
  EXPECT_EQ(capCount, 1u);
}

TEST_F(ChapterTightSpacingTest, TextAfterBoxStartsBelowItsFrame) {
  parser.viewportHeight = 400;
  parser.extraParagraphSpacing = false;
  open("div", "border: 1px solid black");
  open("p", nullptr);
  text("Framed");
  close("p");
  close("div");
  open("p", nullptr);
  text("Outside");
  close("p");
  ASSERT_EQ(elementsWithTag(TAG_PageBorderBox).size(), 1u);
  const auto lines = elementsWithTag(TAG_PageLine);
  ASSERT_EQ(lines.size(), 2u);
  EXPECT_EQ(lines[1]->yPos, lines[0]->yPos + GLYPH_HEIGHT + 5);  // 4 px gap + 1 px border
}

TEST_F(ChapterTightSpacingTest, BoxFrameStartsBelowPreviousLineGlyphs) {
  parser.viewportHeight = 400;
  open("p", nullptr);
  text("Before");
  close("p");
  open("div", "border: 1px solid black");
  open("p", nullptr);
  text("Framed");
  close("p");
  close("div");
  const auto boxes = elementsWithTag(TAG_PageBorderBox);
  ASSERT_EQ(boxes.size(), 1u);
  const auto lines = elementsWithTag(TAG_PageLine);
  ASSERT_EQ(lines.size(), 2u);
  EXPECT_EQ(boxes[0]->yPos, lines[0]->yPos + GLYPH_HEIGHT);
}

TEST_F(ChapterTightSpacingTest, BorderedTableStartsBelowPreviousLineGlyphs) {
  parser.viewportHeight = 400;
  open("p", nullptr);
  text("Before");
  close("p");
  const XML_Char* bordered[] = {"border", "1", nullptr};
  ChapterHtmlSlimParser::startElement(&parser, "table", bordered);
  parser.tableColumnWidths = {240, 240};
  parser.tableColumnCount = 2;
  open("tr", nullptr);
  for (const char* cell : {"alpha", "beta"}) {
    open("td", nullptr);
    text(cell);
    close("td");
  }
  ASSERT_FALSE(parser.tableRowStacked);
  close("tr");
  close("table");
  const auto boxes = elementsWithTag(TAG_PageBorderBox);
  ASSERT_EQ(boxes.size(), 2u);
  const auto lines = elementsWithTag(TAG_PageLine);
  ASSERT_GE(lines.size(), 1u);
  EXPECT_EQ(boxes[0]->yPos, lines[0]->yPos + GLYPH_HEIGHT);
}

TEST_F(ChapterTightSpacingTest, BorderedTableRowMovesWholeWhenRaisedRowDoesNotFit) {
  parser.viewportHeight = 66;  // the row fits below the line's spacing, not below its glyphs
  open("p", nullptr);
  text("Before");
  close("p");
  const XML_Char* bordered[] = {"border", "1", nullptr};
  ChapterHtmlSlimParser::startElement(&parser, "table", bordered);
  parser.tableColumnWidths = {240, 240};
  parser.tableColumnCount = 2;
  open("tr", nullptr);
  for (const char* cell : {"alpha", "beta"}) {
    open("td", nullptr);
    text(cell);
    close("td");
  }
  close("tr");
  close("table");
  ASSERT_TRUE(parser.finishParse());
  ASSERT_EQ(pages.size(), 2u);
  std::map<PageElementTag, std::vector<int>> secondPage;
  for (const auto& element : pages[1]->elements) secondPage[element->getTag()].push_back(element->yPos);
  ASSERT_EQ(secondPage[TAG_PageLine].size(), 2u);
  EXPECT_EQ(secondPage[TAG_PageLine][0], 3);  // 1 px border + 2 px gap
  EXPECT_EQ(secondPage[TAG_PageLine][1], 3);
  ASSERT_EQ(secondPage[TAG_PageBorderBox].size(), 2u);
  EXPECT_EQ(secondPage[TAG_PageBorderBox][0], 0);
  for (const auto& element : pages[0]->elements) EXPECT_NE(element->getTag(), TAG_PageBorderBox);
}

TEST_F(ChapterTightSpacingTest, StackedTableRuleStartsBelowRowGlyphs) {
  parser.viewportHeight = 400;
  open("table", nullptr);
  open("tr", nullptr);
  open("td", nullptr);
  text("Only cell");
  close("td");
  close("tr");
  close("table");
  const auto rules = elementsWithTag(TAG_PageHorizontalRule);
  ASSERT_EQ(rules.size(), 1u);
  const auto lines = elementsWithTag(TAG_PageLine);
  ASSERT_EQ(lines.size(), 1u);
  EXPECT_EQ(rules[0]->yPos, lines[0]->yPos + GLYPH_HEIGHT + 1);
}

TEST_F(ChapterTightSpacingTest, HorizontalRuleStartsBelowPreviousLineGlyphs) {
  parser.viewportHeight = 400;
  open("p", nullptr);
  text("Before");
  close("p");
  open("hr", "margin-top: 1px");
  close("hr");
  const auto rules = elementsWithTag(TAG_PageHorizontalRule);
  ASSERT_EQ(rules.size(), 1u);
  const auto lines = elementsWithTag(TAG_PageLine);
  ASSERT_EQ(lines.size(), 1u);
  EXPECT_EQ(rules[0]->yPos, lines[0]->yPos + GLYPH_HEIGHT);
}

TEST_F(ChapterBlockDecorationTest, MultiWordSpanStaysText) {
  open("p", nullptr);
  open("span", "float: left");
  text("Once upon");
  close("span");
  text(" a time");
  close("p");
  EXPECT_TRUE(elementsWithTag(TAG_PageDropCap).empty());
  const auto lines = elementsWithTag(TAG_PageLine);
  ASSERT_EQ(lines.size(), 1u);
  EXPECT_STREQ(static_cast<const PageLine*>(lines[0])->getBlock()->wordText(0), "Once");
}

TEST_F(ChapterBlockDecorationTest, FirstLetterRuleCapturesQuoteAndLetter) {
  const ScopedTempDir tempDir;
  const auto cssPath = tempDir.path() / "first-letter.css";
  {
    HalFile output;
    ASSERT_TRUE(output.open(cssPath.c_str(), "wb"));
    const std::string css = "p.opening::first-letter { initial-letter: 2; }";
    output.write(css.data(), css.size());
  }
  HalFile input;
  ASSERT_TRUE(input.open(cssPath.c_str(), "rb"));
  ASSERT_EQ(cssParser.loadFromStream(input), CssParser::ParseResult::Complete);

  const XML_Char* attributes[] = {"class", "opening", nullptr};
  ChapterHtmlSlimParser::startElement(&parser, "p", attributes);
  text("\xe2\x80\x9cIt was " + words(40));
  close("p");
  open("p", nullptr);
  text("Next paragraph");
  close("p");

  const auto caps = elementsWithTag(TAG_PageDropCap);
  ASSERT_EQ(caps.size(), 1u);
  EXPECT_STREQ(static_cast<const PageDropCap*>(caps[0])->getText(), "\xe2\x80\x9cI");
}

TEST_F(ChapterBlockDecorationTest, FirstLineRuleSetsOnlyTheFirstLineInSmallCaps) {
  const ScopedTempDir tempDir;
  const auto cssPath = tempDir.path() / "first-line.css";
  {
    HalFile output;
    ASSERT_TRUE(output.open(cssPath.c_str(), "wb"));
    const std::string css = "p.lead:first-line { font-variant: small-caps; }";
    output.write(css.data(), css.size());
  }
  HalFile input;
  ASSERT_TRUE(input.open(cssPath.c_str(), "rb"));
  ASSERT_EQ(cssParser.loadFromStream(input), CssParser::ParseResult::Complete);

  const XML_Char* attributes[] = {"class", "lead", nullptr};
  ChapterHtmlSlimParser::startElement(&parser, "p", attributes);
  text(words(40));
  close("p");
  open("p", nullptr);
  text(words(40));
  close("p");

  const auto lines = elementsWithTag(TAG_PageLine);
  ASSERT_GE(lines.size(), 4u);
  const auto smallCaps = [](const PageElement* line, const size_t word) {
    return (static_cast<const PageLine*>(line)->getBlock()->wordStyle(word) & EpdFontFamily::SMALL_CAPS) != 0;
  };
  const auto& first = *static_cast<const PageLine*>(lines[0])->getBlock();
  for (size_t i = 0; i < first.wordCount(); ++i) EXPECT_TRUE(smallCaps(lines[0], i)) << i;
  for (size_t line = 1; line < lines.size(); ++line) EXPECT_FALSE(smallCaps(lines[line], 0)) << line;
}

TEST_F(ChapterBlockDecorationTest, EmptyFirstLineElementDoesNotStyleTheNextParagraph) {
  const ScopedTempDir tempDir;
  const auto cssPath = tempDir.path() / "first-line.css";
  {
    HalFile output;
    ASSERT_TRUE(output.open(cssPath.c_str(), "wb"));
    const std::string css = "p.lead:first-line { font-variant: small-caps; }";
    output.write(css.data(), css.size());
  }
  HalFile input;
  ASSERT_TRUE(input.open(cssPath.c_str(), "rb"));
  ASSERT_EQ(cssParser.loadFromStream(input), CssParser::ParseResult::Complete);

  const XML_Char* attributes[] = {"class", "lead", nullptr};
  ChapterHtmlSlimParser::startElement(&parser, "p", attributes);
  close("p");
  open("p", nullptr);
  text(words(40));
  close("p");

  const auto lines = elementsWithTag(TAG_PageLine);
  ASSERT_FALSE(lines.empty());
  const auto& first = *static_cast<const PageLine*>(lines[0])->getBlock();
  EXPECT_EQ(first.wordStyle(0) & EpdFontFamily::SMALL_CAPS, 0);
}

TEST_F(ChapterBlockDecorationTest, FirstLineBreaksWithCompanionFontWidths) {
  renderer.smallCapsCompanion = 77;
  renderer.smallCapsAdvance = 12;
  loadFirstLineCss("p.lead:first-line { font-variant: small-caps; }");

  const XML_Char* attributes[] = {"class", "lead", nullptr};
  ChapterHtmlSlimParser::startElement(&parser, "p", attributes);
  text(words(40));
  close("p");

  const auto lines = elementsWithTag(TAG_PageLine);
  ASSERT_GE(lines.size(), 3u);
  // 480 px: "word" is 48 px in small caps (9 fit with 4 px spaces) and 32 px unstyled (13 fit).
  const auto& first = *static_cast<const PageLine*>(lines[0])->getBlock();
  const auto& second = *static_cast<const PageLine*>(lines[1])->getBlock();
  EXPECT_EQ(first.wordCount(), 9);
  for (size_t i = 0; i < first.wordCount(); ++i) EXPECT_NE(first.wordStyle(i) & EpdFontFamily::SMALL_CAPS, 0) << i;
  EXPECT_EQ(second.wordCount(), 13);
  for (size_t i = 0; i < second.wordCount(); ++i) EXPECT_EQ(second.wordStyle(i) & EpdFontFamily::SMALL_CAPS, 0) << i;
}

TEST_F(ChapterBlockDecorationTest, FirstLineVariantNormalOverridesContainer) {
  loadFirstLineCss(
      "div.lead:first-line { font-variant: small-caps; }\n"
      "p.plain:first-line { font-variant: normal; }");

  const XML_Char* lead[] = {"class", "lead", nullptr};
  const XML_Char* plain[] = {"class", "plain", nullptr};
  ChapterHtmlSlimParser::startElement(&parser, "div", lead);
  ChapterHtmlSlimParser::startElement(&parser, "p", plain);
  text(words(4));
  close("p");
  close("div");
  ChapterHtmlSlimParser::startElement(&parser, "div", lead);
  open("p", nullptr);
  text(words(4));
  close("p");
  close("div");

  const auto lines = elementsWithTag(TAG_PageLine);
  ASSERT_EQ(lines.size(), 2u);
  // An explicit normal clears the container's small caps; without one they carry through.
  EXPECT_EQ(static_cast<const PageLine*>(lines[0])->getBlock()->wordStyle(0) & EpdFontFamily::SMALL_CAPS, 0);
  EXPECT_NE(static_cast<const PageLine*>(lines[1])->getBlock()->wordStyle(0) & EpdFontFamily::SMALL_CAPS, 0);
}

// A drop cap draws codepoints one by one; Indic text must shape as a whole word.
TEST_F(ChapterBlockDecorationTest, IndicFloatedSpanStaysText) {
  open("p", nullptr);
  open("span", "float: left; font-size: 3em");
  text("\xe0\xa6\x95\xe0\xa6\xbf");  // কি: the pre-base vowel sign draws before its consonant
  close("span");
  text("\xe0\xa6\x9b\xe0\xa7\x81 " + words(40));  // ছু
  close("p");

  EXPECT_TRUE(elementsWithTag(TAG_PageDropCap).empty());
  const auto lines = elementsWithTag(TAG_PageLine);
  ASSERT_FALSE(lines.empty());
  EXPECT_EQ(lines[0]->xPos, 0);
  EXPECT_STREQ(static_cast<const PageLine*>(lines[0])->getBlock()->wordText(0), "\xe0\xa6\x95\xe0\xa6\xbf");
}

TEST_F(ChapterBlockDecorationTest, IndicFirstLetterRuleKeepsQuoteAndClusterInWord) {
  const ScopedTempDir tempDir;
  const auto cssPath = tempDir.path() / "first-letter-indic.css";
  {
    HalFile output;
    ASSERT_TRUE(output.open(cssPath.c_str(), "wb"));
    const std::string css = "p.opening::first-letter { initial-letter: 2; }";
    output.write(css.data(), css.size());
  }
  HalFile input;
  ASSERT_TRUE(input.open(cssPath.c_str(), "rb"));
  ASSERT_EQ(cssParser.loadFromStream(input), CssParser::ParseResult::Complete);

  open("body", nullptr);
  open("p", nullptr);
  text("Before here");
  close("p");
  const XML_Char* attributes[] = {"class", "opening", nullptr};
  ChapterHtmlSlimParser::startElement(&parser, "p", attributes);
  text("\xe2\x80\x9c\xe0\xa6\x95\xe0\xa6\xbf " + words(40));  // “কি
  close("p");

  EXPECT_TRUE(elementsWithTag(TAG_PageDropCap).empty());
  const auto lines = elementsWithTag(TAG_PageLine);
  ASSERT_GE(lines.size(), 2u);
  const auto& before = *static_cast<const PageLine*>(lines[0])->getBlock();
  const auto& opening = *static_cast<const PageLine*>(lines[1])->getBlock();
  EXPECT_STREQ(opening.wordText(0), "\xe2\x80\x9c\xe0\xa6\x95\xe0\xa6\xbf");
  // The restored quote keeps its own source offset, right after "Before here", not the previous word's.
  EXPECT_EQ(opening.wordSourceRange(0).start, before.wordSourceRange(before.wordCount() - 1).end);
}

TEST_F(ChapterBlockDecorationTest, BorderedBlockFramesItsTextAndInsetsIt) {
  open("div", "border: 2px solid black");
  open("p", nullptr);
  text("Framed text");
  close("p");
  close("div");
  open("p", nullptr);
  text("Outside");
  close("p");

  const auto boxes = elementsWithTag(TAG_PageBorderBox);
  ASSERT_EQ(boxes.size(), 1u);
  const auto lines = elementsWithTag(TAG_PageLine);
  ASSERT_EQ(lines.size(), 2u);
  EXPECT_GE(lines[0]->xPos, 6);  // 2 px border + 4 px gap
  EXPECT_GT(lines[0]->yPos, boxes[0]->yPos);
  EXPECT_EQ(lines[1]->xPos, 0);
}

TEST_F(ChapterBlockDecorationTest, BoxBottomPaddingSitsInsideItsFrame) {
  open("div", "border: 1px solid black");
  open("p", nullptr);
  text("X");
  close("p");
  close("div");
  for (const char* word : {"Y", "Z"}) {
    open("p", nullptr);
    text(word);
    close("p");
  }
  const auto lines = elementsWithTag(TAG_PageLine);
  ASSERT_EQ(lines.size(), 3u);
  EXPECT_EQ(lines[1]->yPos, lines[0]->yPos + 16 + 5);  // 4 px gap + 1 px border
  EXPECT_EQ(lines[2]->yPos, lines[1]->yPos + 16);
}

TEST_F(ChapterBlockDecorationTest, BoxFrameUsesOnlyThePaddingItNeeds) {
  open("div", "border: 1px solid black");
  open("p", "margin-bottom: 2px");
  text("X");
  close("p");
  close("div");
  for (const char* word : {"Y", "Z"}) {
    open("p", nullptr);
    text(word);
    close("p");
  }
  const auto lines = elementsWithTag(TAG_PageLine);
  ASSERT_EQ(lines.size(), 3u);
  EXPECT_EQ(lines[1]->yPos, lines[0]->yPos + 16 + 5);
  EXPECT_EQ(lines[2]->yPos, lines[1]->yPos + 16);  // no frame spacing left over for later paragraphs
}

TEST_F(ChapterBlockDecorationTest, EmptyBorderedBlockDrawsARule) {
  open("p", nullptr);
  text("Above");
  close("p");
  open("div", "border-top: 1px solid");
  close("div");
  open("p", nullptr);
  text("Below");
  close("p");
  const auto boxes = elementsWithTag(TAG_PageBorderBox);
  ASSERT_EQ(boxes.size(), 1u);
  const auto lines = elementsWithTag(TAG_PageLine);
  ASSERT_EQ(lines.size(), 2u);
  EXPECT_GT(boxes[0]->yPos, lines[0]->yPos);
  EXPECT_GT(lines[1]->yPos, boxes[0]->yPos);
}

TEST_F(ChapterBlockDecorationTest, ShadedBoxSplitsAcrossPages) {
  parser.viewportHeight = 100;
  open("div", "background-color: #ddd");
  for (int i = 0; i < 12; ++i) {
    open("p", nullptr);
    text("line");
    close("p");
  }
  close("div");
  EXPECT_GE(pages.size(), 1u);
  EXPECT_GE(elementsWithTag(TAG_PageBorderBox).size(), 2u);
}

class ChapterTableBorderTest : public ChapterBlockDecorationTest {
 protected:
  void table(const XML_Char** tableAttributes, const char* cellStyle) {
    ChapterHtmlSlimParser::startElement(&parser, "table", tableAttributes);
    ChapterHtmlSlimParser::startElement(&parser, "tr", nullptr);
    for (const char* cell : {"alpha", "beta"}) {
      open("td", cellStyle);
      text(cell);
      close("td");
    }
    close("tr");
    close("table");
  }
};

TEST_F(ChapterTableBorderTest, BorderAttributeFramesEveryCell) {
  const XML_Char* attributes[] = {"border", "1", nullptr};
  table(attributes, nullptr);
  EXPECT_EQ(elementsWithTag(TAG_PageBorderBox).size(), 2u);
  EXPECT_TRUE(elementsWithTag(TAG_PageHorizontalRule).empty());
}

TEST_F(ChapterTableBorderTest, CellCssBorderFramesEveryCell) {
  table(nullptr, "border: 1px solid black");
  const auto boxes = elementsWithTag(TAG_PageBorderBox);
  ASSERT_EQ(boxes.size(), 2u);
  EXPECT_EQ(boxes[0]->yPos, boxes[1]->yPos);
  EXPECT_LT(boxes[0]->xPos, boxes[1]->xPos);
}

TEST_F(ChapterTableBorderTest, UnborderedTableKeepsRowRule) {
  table(nullptr, nullptr);
  EXPECT_TRUE(elementsWithTag(TAG_PageBorderBox).empty());
  EXPECT_EQ(elementsWithTag(TAG_PageHorizontalRule).size(), 1u);
}

TEST_F(ChapterTableBorderTest, RichCellsPreserveParagraphStylesAndFollowingFlow) {
  parser.paragraphAlignment = static_cast<uint8_t>(CssTextAlign::None);  // Book's Style honors CSS alignment.
  const size_t initialDepth = parser.blockStyleStack.size();
  open("table", nullptr);
  open("tr", nullptr);
  open("td", nullptr);
  text("Firstcell");
  close("td");
  open("td", nullptr);
  open("p", "margin-left: 24px; font-style: italic; font-size: 0.75em");
  EXPECT_TRUE(parser.tableRowStacked);
  EXPECT_TRUE(parser.effectiveItalic);
  EXPECT_FLOAT_EQ(parser.currentTextBlock->getBlockStyle().fontScale, 0.75f);
  text("Entryone");
  close("p");
  open("p", "text-align: right");
  EXPECT_FALSE(parser.effectiveItalic);
  text("Entrytwo");
  close("p");
  close("td");
  close("tr");
  close("table");
  EXPECT_EQ(parser.blockStyleStack.size(), initialDepth);
  open("p", nullptr);
  text("Outside");
  close("p");

  const auto lines = elementsWithTag(TAG_PageLine);
  ASSERT_EQ(lines.size(), 4u);
  const char* expected[] = {"Firstcell", "Entryone", "Entrytwo", "Outside"};
  for (size_t i = 0; i < lines.size(); ++i) {
    EXPECT_STREQ(static_cast<const PageLine*>(lines[i])->getBlock()->wordText(0), expected[i]);
    if (i > 0) EXPECT_GT(lines[i]->yPos, lines[i - 1]->yPos);
  }
  EXPECT_GE(lines[1]->xPos, 24);
  const auto& left = *static_cast<const PageLine*>(lines[1])->getBlock();
  const auto& right = *static_cast<const PageLine*>(lines[2])->getBlock();
  EXPECT_GT(lines[2]->xPos + right.wordXpos(0), lines[1]->xPos + left.wordXpos(0));
  EXPECT_EQ(lines[3]->xPos, 0);
}

TEST_F(ChapterTableBorderTest, CellImagesUseNormalImageHandlingAndRespectDisplayNone) {
  parser.imageRendering = 1;  // Exercise the shared image fallback without a decoder.
  open("table", nullptr);
  open("tr", nullptr);
  open("td", nullptr);
  const XML_Char* hidden[] = {"style", "display:none", "alt", "hidden", nullptr};
  ChapterHtmlSlimParser::startElement(&parser, "img", hidden);
  close("img");
  EXPECT_FALSE(parser.tableRowStacked);
  const XML_Char* visible[] = {"alt", "skull", nullptr};
  ChapterHtmlSlimParser::startElement(&parser, "img", visible);
  close("img");
  EXPECT_TRUE(parser.tableRowStacked);
  close("td");
  close("tr");
  close("table");

  const auto lines = elementsWithTag(TAG_PageLine);
  ASSERT_EQ(lines.size(), 1u);
  const auto* block = static_cast<const PageLine*>(lines[0])->getBlock();
  ASSERT_EQ(block->wordCount(), 2u);
  EXPECT_STREQ(block->wordText(0), "[Image:");
  EXPECT_STREQ(block->wordText(1), "skull]");
}

class ChapterInlineSizeTest : public ChapterBlockDecorationTest {
 protected:
  void SetUp() override {
    ChapterBlockDecorationTest::SetUp();
    installBuiltinVariants(renderer);
    for (const int id : {NOTOSANS_12_FONT_ID, NOTOSANS_14_FONT_ID, NOTOSANS_16_FONT_ID, NOTOSANS_18_FONT_ID}) {
      renderer.fontMap.emplace(id, EpdFontFamily(12, nullptr));
    }
    parser.fontId = NOTOSANS_14_FONT_ID;
  }
  int firstLineFontId() {
    const auto lines = elementsWithTag(TAG_PageLine);
    return lines.empty() ? -1 : static_cast<const PageLine*>(lines[0])->getBlock()->getBlockStyle().fontId;
  }
};

TEST_F(ChapterInlineSizeTest, SpanHoldingWholeBlockSizesIt) {
  open("p", nullptr);
  open("span", "font-size: 2em");
  text("Chapter One");
  close("span");
  text(" ");
  close("p");
  EXPECT_EQ(firstLineFontId(), NOTOSANS_18_FONT_ID);
}

TEST_F(ChapterInlineSizeTest, ShortSizedHeadingSpanFallsBackToStyledText) {
  open("h1", "font-size: 1em; font-style: italic");
  open("span", "font-size: 2em");
  text("II");
  close("span");
  close("h1");
  open("p", nullptr);
  text("After");
  close("p");

  EXPECT_TRUE(elementsWithTag(TAG_PageDropCap).empty());
  const auto lines = elementsWithTag(TAG_PageLine);
  ASSERT_EQ(lines.size(), 2u);
  const auto& heading = *static_cast<const PageLine*>(lines[0])->getBlock();
  ASSERT_EQ(heading.wordCount(), 1u);
  EXPECT_STREQ(heading.wordText(0), "II");
  EXPECT_EQ(heading.getBlockStyle().fontId, NOTOSANS_18_FONT_ID);
  EXPECT_EQ(heading.wordStyle(0), EpdFontFamily::BOLD | EpdFontFamily::ITALIC);
  const auto& following = *static_cast<const PageLine*>(lines[1])->getBlock();
  ASSERT_EQ(following.wordCount(), 1u);
  EXPECT_STREQ(following.wordText(0), "After");
  EXPECT_EQ(following.wordStyle(0), EpdFontFamily::REGULAR);
  EXPECT_EQ(following.wordFontId(0, NOTOSANS_14_FONT_ID), NOTOSANS_14_FONT_ID);
}

TEST_F(ChapterInlineSizeTest, NestedSpansCompoundTheirSizes) {
  open("p", nullptr);
  open("span", "font-size: 0.9em");
  open("span", "font-size: 0.9em");
  text("small print");
  close("span");
  close("span");
  close("p");
  EXPECT_EQ(firstLineFontId(), NOTOSANS_12_FONT_ID);
}

TEST_F(ChapterInlineSizeTest, TextAfterTheSpanKeepsBodySize) {
  open("p", nullptr);
  open("span", "font-size: 2em");
  text("Lead");
  close("span");
  text(" and the rest of the paragraph");
  close("p");
  EXPECT_EQ(firstLineFontId(), 0);
  // The lead words keep their own size inline.
  const auto& block = *static_cast<const PageLine*>(elementsWithTag(TAG_PageLine)[0])->getBlock();
  EXPECT_EQ(block.wordFontId(0, NOTOSANS_14_FONT_ID), NOTOSANS_18_FONT_ID);
  EXPECT_EQ(block.wordFontId(1, NOTOSANS_14_FONT_ID), NOTOSANS_14_FONT_ID);
}

TEST_F(ChapterInlineSizeTest, MixedSizesWithinALineSurviveTheCache) {
  open("p", nullptr);
  text("Normal ");
  open("span", "font-size: 0.8em");
  text("small");
  close("span");
  text(" then ");
  open("big", nullptr);
  text("big");
  close("big");
  close("p");
  const auto lines = elementsWithTag(TAG_PageLine);
  ASSERT_EQ(lines.size(), 1u);
  const auto& block = *static_cast<const PageLine*>(lines[0])->getBlock();
  ASSERT_EQ(block.wordCount(), 4);
  EXPECT_EQ(block.wordFontId(0, NOTOSANS_14_FONT_ID), NOTOSANS_14_FONT_ID);
  EXPECT_EQ(block.wordFontId(1, NOTOSANS_14_FONT_ID), NOTOSANS_12_FONT_ID);
  EXPECT_EQ(block.wordFontId(3, NOTOSANS_14_FONT_ID), NOTOSANS_16_FONT_ID);

  const ScopedTempDir tempDir;
  const auto path = tempDir.path() / "word-fonts.bin";
  {
    HalFile output;
    ASSERT_TRUE(output.open(path.c_str(), "wb"));
    serialization::BufferedFileWriter buffered(output, 512);
    ASSERT_TRUE(block.serialize(buffered));
    ASSERT_TRUE(buffered.flush());
  }
  HalFile input;
  ASSERT_TRUE(input.open(path.c_str(), "rb"));
  const auto cached = TextBlock::deserialize(input);
  ASSERT_NE(cached, nullptr);
  for (uint16_t i = 0; i < block.wordCount(); ++i) {
    EXPECT_EQ(cached->wordFontId(i, NOTOSANS_14_FONT_ID), block.wordFontId(i, NOTOSANS_14_FONT_ID));
  }
}

TEST_F(ChapterBlockDecorationTest, SdAndVectorFontsSizeThroughTheVariantProvider) {
  constexpr int SD_FONT = 7;  // not a built-in ladder font
  parser.fontId = SD_FONT;
  installSyntheticVariants(renderer);
  open("h1", nullptr);
  text("Title");
  close("h1");
  open("p", nullptr);
  text("Body ");
  open("span", "font-size: 0.8em");
  text("small");
  close("span");
  close("p");

  const auto lines = elementsWithTag(TAG_PageLine);
  ASSERT_EQ(lines.size(), 2u);
  EXPECT_EQ(static_cast<const PageLine*>(lines[0])->getBlock()->getBlockStyle().fontId, SD_FONT * 1000 + 200);
  const auto& body = *static_cast<const PageLine*>(lines[1])->getBlock();
  EXPECT_EQ(body.wordFontId(0, SD_FONT), SD_FONT);
  EXPECT_EQ(body.wordFontId(1, SD_FONT), SD_FONT * 1000 + 80);
}

TEST_F(ChapterBlockDecorationTest, EmbeddedFamiliesFollowPublisherFontsMode) {
  const uint32_t body = CssParser::hashFontFamily("Garamond");
  const uint32_t hand = CssParser::hashFontFamily("Handscript");
  renderer.embeddedFamilies = {body, hand};
  constexpr int BODY_FONT = 900100;
  constexpr int HAND_FONT = 901100;
  const auto parse = [this] {
    open("body", "font-family: Garamond, serif");
    open("p", nullptr);
    text("Plain ");
    open("span", "font-family: 'handscript'");
    text("inked");
    close("span");
    close("p");
    open("p", "font-family: \"Handscript\"");
    text("Letter");
    close("p");
    close("body");
  };

  parser.setPublisherFonts(PublisherFonts::Accents);
  parse();
  auto lines = elementsWithTag(TAG_PageLine);
  ASSERT_EQ(lines.size(), 2u);
  const auto& mixed = *static_cast<const PageLine*>(lines[0])->getBlock();
  EXPECT_EQ(mixed.getBlockStyle().fontId, 0);  // the body family stays in the reader font
  EXPECT_EQ(mixed.wordFontId(0, NOTOSANS_14_FONT_ID), NOTOSANS_14_FONT_ID);
  EXPECT_EQ(mixed.wordFontId(1, NOTOSANS_14_FONT_ID), HAND_FONT);
  EXPECT_EQ(static_cast<const PageLine*>(lines[1])->getBlock()->getBlockStyle().fontId, HAND_FONT);

  pages.clear();
  parser.beginParse();
  parser.setPublisherFonts(PublisherFonts::All);
  parse();
  lines = elementsWithTag(TAG_PageLine);
  ASSERT_EQ(lines.size(), 2u);
  const auto& all = *static_cast<const PageLine*>(lines[0])->getBlock();
  EXPECT_EQ(all.getBlockStyle().fontId, BODY_FONT);
  EXPECT_EQ(all.wordFontId(0, NOTOSANS_14_FONT_ID), BODY_FONT);
  EXPECT_EQ(all.wordFontId(1, NOTOSANS_14_FONT_ID), HAND_FONT);

  pages.clear();
  parser.beginParse();
  parser.setPublisherFonts(PublisherFonts::Off);
  parse();
  lines = elementsWithTag(TAG_PageLine);
  ASSERT_EQ(lines.size(), 2u);
  EXPECT_EQ(static_cast<const PageLine*>(lines[1])->getBlock()->getBlockStyle().fontId, 0);
}

class PublisherBodyFontTest : public ChapterBlockDecorationTest {
 protected:
  std::filesystem::path directory;
  void SetUp() override {
    ChapterBlockDecorationTest::SetUp();
    parser.fontId = NOTOSANS_14_FONT_ID;
    directory = std::filesystem::temp_directory_path() / "crosspoint_body_font_test" /
                ::testing::UnitTest::GetInstance()->current_test_info()->name();
    std::filesystem::create_directories(directory);
    filepath = (directory / "chapter.xhtml").string();
    renderer.embeddedFamilies = {CssParser::hashFontFamily("EBGaramond"), CssParser::hashFontFamily("YatraOne"),
                                 CssParser::hashFontFamily("Roboto")};
    std::ofstream cssFile(directory / "style.css");
    cssFile << ".indent, .noindent { font-family: EBGaramond, serif; }"
               ".date, h1 { font-family: YatraOne, sans-serif; }"
               ".block { font-family: Roboto, sans-serif; }";
    cssFile.close();
    HalFile source;
    ASSERT_TRUE(Storage.openFileForRead("TST", (directory / "style.css").string(), source));
    ASSERT_EQ(cssParser.loadFromStream(source), CssParser::ParseResult::Complete);
  }
  void TearDown() override {
    parser.abortParse();
    std::filesystem::remove_all(directory);
  }
  void parse(const std::string& html, PublisherFonts mode = PublisherFonts::Accents) {
    std::ofstream output(filepath);
    output << html;
    output.close();
    parser.setPublisherFonts(mode);
    ASSERT_TRUE(parser.parseAndBuildPages());
  }
  int fontFor(const char* word) {
    for (const auto& page : pages) {
      for (const auto& element : page->elements) {
        if (element->getTag() != TAG_PageLine) continue;
        const auto& block = *static_cast<const PageLine*>(element.get())->getBlock();
        for (uint16_t i = 0; i < block.wordCount(); ++i) {
          if (strcmp(block.wordText(i), word) == 0) {
            const int font = block.wordFontId(i, parser.fontId);
            return font == parser.fontId ? 0 : font;
          }
        }
      }
    }
    ADD_FAILURE() << "Missing word: " << word;
    return -1;
  }
};

TEST_F(PublisherBodyFontTest, ParagraphBodyFontDoesNotComeFromLeadingDateOrHeading) {
  parse(
      "<html><body><h1>Heading</h1><p class='date'>Date</p>"
      "<p class='noindent'>Ordinary body paragraph with enough narrative text.</p>"
      "<p class='indent'>More narrative with an <span class='block'>inline</span> accent.</p>"
      "<p class='block'>Quotation</p></body></html>");
  EXPECT_EQ(fontFor("Ordinary"), 0);
  EXPECT_EQ(fontFor("More"), 0);
  EXPECT_EQ(fontFor("Heading"), 901200);
  EXPECT_EQ(fontFor("Date"), 901100);
  EXPECT_EQ(fontFor("inline"), 902100);
  EXPECT_EQ(fontFor("Quotation"), 902100);
}

TEST_F(PublisherBodyFontTest, ExplicitRootFontTakesPriorityOverParagraphUsage) {
  parse(
      "<html><body style='font-family: EBGaramond'><p>Body</p>"
      "<p class='block'>A much longer paragraph in an intentionally different publisher font.</p></body></html>");
  EXPECT_EQ(fontFor("Body"), 0);
  EXPECT_EQ(fontFor("longer"), 902100);
}

TEST_F(PublisherBodyFontTest, HiddenAndDecorativeTextDoesNotChooseTheBodyFont) {
  const std::string decoration(512, 'X');
  parse(
      "<html><head><title>Title</title></head><body>"
      "<p class='date' hidden='hidden'>" +
      decoration +
      "</p>"
      "<blockquote><p class='block'>" +
      decoration +
      "</p></blockquote>"
      "<p class='date' style='text-align: center'>" +
      decoration +
      "</p>"
      "<p class='noindent'>Ordinary prose</p></body></html>");
  EXPECT_EQ(parser.bodyFontFamily, CssParser::hashFontFamily("EBGaramond"));
  EXPECT_EQ(fontFor("Ordinary"), 0);
}

TEST_F(PublisherBodyFontTest, InlineAccentDoesNotChooseTheParagraphFamily) {
  parse(
      "<html><body><p class='indent'>"
      "<span class='block'>A much longer inline accent</span> Body</p></body></html>");
  EXPECT_EQ(parser.bodyFontFamily, CssParser::hashFontFamily("EBGaramond"));
  EXPECT_EQ(fontFor("Body"), 0);
  EXPECT_EQ(fontFor("accent"), 902100);
}

TEST_F(PublisherBodyFontTest, ReaderFontParagraphsKeepMinorityEmbeddedAccents) {
  parse(
      "<html><body><p>Ordinary prose stays in the selected reader font without an embedded family.</p>"
      "<p class='block'>Quotation</p></body></html>");
  EXPECT_EQ(fontFor("Ordinary"), 0);
  EXPECT_EQ(fontFor("Quotation"), 902100);
}

TEST_F(PublisherBodyFontTest, NoOrdinaryParagraphsPreservesDecorativeFonts) {
  parse("<html><body><h1>Heading</h1><p class='date' style='text-align: center'>Dedication</p></body></html>");
  EXPECT_EQ(fontFor("Heading"), 901200);
  EXPECT_EQ(fontFor("Dedication"), 901100);
}

TEST_F(PublisherBodyFontTest, AllTextStillUsesThePublisherBodyFont) {
  parse("<html><body><p class='indent'>Body</p></body></html>", PublisherFonts::All);
  EXPECT_EQ(fontFor("Body"), 900100);
  EXPECT_FALSE(parser.bodyFontDetected);
}

TEST_F(PublisherBodyFontTest, OffStillUsesTheReaderFontEverywhere) {
  parse("<html><body><h1>Heading</h1><p class='indent'>Body</p></body></html>", PublisherFonts::Off);
  EXPECT_EQ(fontFor("Body"), 0);
  EXPECT_EQ(fontFor("Heading"), 0);
  EXPECT_FALSE(parser.bodyFontDetected);
}

TEST_F(PublisherBodyFontTest, InheritedContainerFamilyKeepsInlineAccent) {
  parse(
      "<html><body><div style='font-family: EBGaramond'><p>Body narrative</p>"
      "<p><span style='font-family: YatraOne'>Accent</span></p></div></body></html>");
  EXPECT_EQ(fontFor("Body"), 0);
  EXPECT_EQ(fontFor("Accent"), 901100);
}

TEST_F(PublisherBodyFontTest, LongChapterRewindsBeforeLayingOutTheFirstPage) {
  std::string html = "<html><body><p class='indent'>First ";
  for (size_t i = 0; i < 12000; ++i) html += "prose ";
  html += "</p><p class='block'>Lastaccent</p></body></html>";
  parse(html);
  EXPECT_EQ(parser.bodyFontFamily, CssParser::hashFontFamily("EBGaramond"));
  EXPECT_EQ(fontFor("First"), 0);
  EXPECT_EQ(fontFor("Lastaccent"), 902100);
}

TEST_F(ChapterBlockDecorationTest, UnloadableVariantFallsBackToSectionFont) {
  EXPECT_EQ(TextBlock::renderFontId(renderer, 12345, 7), 7);
  installSyntheticVariants(renderer);
  EXPECT_EQ(TextBlock::renderFontId(renderer, 12345, 7), 12345);
}

TEST_F(ChapterInlineSizeTest, UniformLinesCarryNoWordFonts) {
  open("p", nullptr);
  text("Plain text only");
  close("p");
  const auto& block = *static_cast<const PageLine*>(elementsWithTag(TAG_PageLine)[0])->getBlock();
  EXPECT_EQ(block.wordFontId(1, NOTOSANS_14_FONT_ID), NOTOSANS_14_FONT_ID);
  EXPECT_EQ(block.extraAscent(renderer, NOTOSANS_14_FONT_ID), 0);
}

TEST_F(ChapterTableBorderTest, ScansColumnWidthsFromMarkup) {
  renderer.sdFont = true;
  const ScopedTempDir tempDir;
  const auto path = tempDir.path() / "table-scan.xhtml";
  {
    HalFile output;
    ASSERT_TRUE(output.open(path.c_str(), "wb"));
    const std::string html =
        "<table class=\"t\"><tr><th>ID</th><td>A much longer description of the item</td></tr>"
        "<tr><td colspan=\"2\">Spanning note that must not widen anything at all</td></tr>"
        "<tr><td>7</td><td>short<br/>lines &amp; more</td></tr></table><p>after</p>";
    output.write(html.data(), html.size());
  }
  HalFile input;
  ASSERT_TRUE(input.open(path.c_str(), "rb"));
  ChapterHtmlSlimParser::TableColumnMeasure measure;
  ASSERT_TRUE(parser.measureTableColumns(input, measure));
  EXPECT_EQ(renderer.coldMeasurements, 0u);
  EXPECT_EQ(measure.columns, 2);
  EXPECT_EQ(measure.minWidth[0], 16);  // "ID"
  EXPECT_EQ(measure.minWidth[1], 88);  // "description"
  EXPECT_EQ(measure.prefWidth[1], 31 * 8 + 6 * 4);

  parser.planTableColumns(measure);
  ASSERT_EQ(parser.tableColumnCount, 2);
  EXPECT_EQ(parser.tableColumnWidths[0] + parser.tableColumnWidths[1], parser.viewportWidth);
  EXPECT_LT(parser.tableColumnWidths[0], parser.tableColumnWidths[1]);

  parser.viewportWidth = 200;  // too narrow for natural widths: column 0 keeps its word
  parser.planTableColumns(measure);
  EXPECT_EQ(parser.tableColumnWidths[0], 16 + 8);
  EXPECT_EQ(parser.tableColumnWidths[1], 200 - 24);
}

TEST_F(ChapterTableBorderTest, RowsUsePlannedColumnWidths) {
  ChapterHtmlSlimParser::startElement(&parser, "table", nullptr);
  parser.tableColumnWidths = {100, 380};
  parser.tableColumnCount = 2;
  ChapterHtmlSlimParser::startElement(&parser, "tr", nullptr);
  for (const char* cell : {"alpha", "beta"}) {
    open("td", nullptr);
    text(cell);
    close("td");
  }
  close("tr");
  close("table");
  const auto lines = elementsWithTag(TAG_PageLine);
  ASSERT_EQ(lines.size(), 2u);
  EXPECT_EQ(lines[0]->xPos, 4);
  EXPECT_EQ(lines[1]->xPos, 104);
}

TEST_F(ChapterTableBorderTest, CssCellPaddingInsetsContentAndReservesRowHeight) {
  open("table", nullptr);
  parser.tableColumnWidths = {100, 380};
  parser.tableColumnCount = 2;
  open("tr", nullptr);
  open("td", "padding: 9px 17px 13px 11px; text-align: right");
  text("alpha");
  close("td");
  open("td", "padding: 3px 0 5px");
  text("beta");
  close("td");
  close("tr");
  close("table");
  const int rowBottom = parser.currentPageNextY;
  const auto lines = elementsWithTag(TAG_PageLine);
  ASSERT_EQ(lines.size(), 2u);
  EXPECT_EQ(lines[0]->xPos, 11);
  EXPECT_EQ(lines[1]->xPos, 100);
  EXPECT_EQ(lines[0]->yPos, 9);
  EXPECT_EQ(lines[1]->yPos, 3);
  const auto& first = *static_cast<const PageLine*>(lines[0])->getBlock();
  EXPECT_EQ(lines[0]->xPos + first.wordXpos(0) + renderer.getTextAdvanceX(0, "alpha", EpdFontFamily::REGULAR), 83);
  EXPECT_GE(rowBottom, 9 + renderer.getLineHeight(0) + 13);
}

TEST_F(ChapterTableBorderTest, PaddedRowsBreakBeforeTheBottomPaddingOverflows) {
  parser.viewportHeight = 48;
  table(nullptr, "padding: 8px");
  table(nullptr, "padding: 8px");
  const auto lines = elementsWithTag(TAG_PageLine);
  ASSERT_EQ(lines.size(), 4u);
  ASSERT_EQ(pages.size(), 2u);
  for (const auto* line : lines) {
    EXPECT_EQ(line->yPos, 8);
    EXPECT_LE(line->yPos + renderer.getLineHeight(0) + 8, parser.viewportHeight);
  }
}

TEST_F(ChapterTableBorderTest, StackedCellPaddingSurroundsChildParagraphs) {
  const size_t initialDepth = parser.blockStyleStack.size();
  open("table", nullptr);
  open("tr", nullptr);
  open("td", "padding: 7px 8px 9px 10px");
  open("p", nullptr);
  text("Inside");
  close("p");
  close("td");
  close("tr");
  close("table");
  EXPECT_EQ(parser.blockStyleStack.size(), initialDepth);
  const int rowBottom = parser.currentPageNextY;
  open("p", nullptr);
  text("Outside");
  close("p");
  const auto lines = elementsWithTag(TAG_PageLine);
  ASSERT_EQ(lines.size(), 2u);
  EXPECT_EQ(lines[0]->xPos, 10);
  EXPECT_EQ(lines[0]->yPos, 7);
  EXPECT_GE(rowBottom, 7 + renderer.getLineHeight(0) + 9);
  EXPECT_EQ(lines[1]->xPos, 0);
}

TEST_F(ChapterTableBorderTest, LongTwoColumnFixtureKeepsColumnsAcrossPages) {
  parser.viewportWidth = 480;
  parser.viewportHeight = 64;
  const char* cells[] = {
      "This is one very long sentence. It is part of the first cell of this table. It is quite nice.",
      "This is the second cell. It will probably overflow into the next page. Lorem ipsum dolor sit amet, consetetur "
      "sadipscing elitr, sed diam nonumy eirmod tempor invidunt ut labore et dolore magna aliquyam erat, sed diam "
      "voluptua. At vero eos et accusam et justo duo dolores et ea rebum. Stet clita kasd gubergren, no sea takimata "
      "sanctus est Lorem ipsum dolor sit amet. Lorem ipsum dolor sit amet, consetetur sadipscing elitr, sed diam "
      "nonumy eirmod tempor invidunt ut labore et dolore magna aliquyam erat, sed diam voluptua. At vero eos et "
      "accusam et justo duo dolores et ea rebum. Stet clita kasd gubergren, no sea takimata sanctus est Lorem ipsum "
      "dolor sit amet."};
  std::multiset<std::string> expected[2];
  open("table", nullptr);
  parser.tableColumnWidths = {160, 320};
  parser.tableColumnCount = 2;
  open("tr", nullptr);
  for (size_t column = 0; column < 2; ++column) {
    open("td", "padding: 3px 6px");
    std::istringstream input(cells[column]);
    for (std::string word; input >> word;) expected[column].insert(word);
    // XML can split a cell across arbitrary character-data callbacks.
    const std::string content(cells[column]);
    for (size_t offset = 0; offset < content.size(); offset += 17) text(content.substr(offset, 17));
    close("td");
    EXPECT_FALSE(parser.tableRowStacked);
  }
  close("tr");
  close("table");
  const auto lines = elementsWithTag(TAG_PageLine);
  ASSERT_GT(pages.size(), 1u);
  std::multiset<std::string> actual[2];
  for (const auto* element : lines) {
    const auto& line = *static_cast<const PageLine*>(element);
    const size_t column = line.xPos == 6 ? 0 : 1;
    EXPECT_EQ(line.xPos, column == 0 ? 6 : 166);
    EXPECT_LE(line.yPos + renderer.getLineHeight(0), parser.viewportHeight);
    for (uint16_t i = 0; i < line.getBlock()->wordCount(); ++i) {
      actual[column].insert(line.getBlock()->wordText(i));
    }
  }
  EXPECT_EQ(actual[0], expected[0]);
  EXPECT_EQ(actual[1], expected[1]);
}

TEST_F(ChapterTableBorderTest, RowBudgetFallsBackAndResetsForTheNextRow) {
  open("table", nullptr);
  open("tr", nullptr);
  for (int column = 0; column < 2; ++column) {
    open("td", nullptr);
    text(words(100));
    close("td");
  }
  EXPECT_TRUE(parser.tableRowStacked);
  close("tr");
  open("tr", nullptr);
  EXPECT_EQ(parser.tableRowTextBytes, 0u);
  for (int column = 0; column < 2; ++column) {
    open("td", nullptr);
    text(words(70));
    close("td");
    EXPECT_FALSE(parser.tableRowStacked);
  }
  close("tr");
  close("table");
  size_t count = 0;
  for (const auto* element : elementsWithTag(TAG_PageLine)) {
    count += static_cast<const PageLine*>(element)->getBlock()->wordCount();
  }
  EXPECT_EQ(count, 340u);
}

class ChapterWidowOrphanTest : public ChapterBlockDecorationTest {
 protected:
  void SetUp() override {
    ChapterBlockDecorationTest::SetUp();
    parser.viewportHeight = 5 * 16;  // five fixture lines per page
  }
  void paragraph(int wordCount) {
    open("p", nullptr);
    text(words(wordCount));
    close("p");
  }
  size_t linesOnPage(size_t index) {
    size_t count = 0;
    for (const auto& element : pages[index]->elements) count += element->getTag() == TAG_PageLine;
    return count;
  }
};

TEST_F(ChapterWidowOrphanTest, LoneFirstLineMovesToNextPage) {
  paragraph(13 * 4);  // four full lines
  paragraph(13 * 3);  // its first line would be alone at the page bottom
  ASSERT_GE(pages.size(), 1u);
  EXPECT_EQ(linesOnPage(0), 4u);
}

TEST_F(ChapterWidowOrphanTest, LoneLastLineTakesALineAlong) {
  paragraph(13 * 5 + 3);  // six lines: the sixth would open page two alone
  paragraph(13);
  ASSERT_GE(pages.size(), 1u);
  EXPECT_EQ(linesOnPage(0), 4u);
  const auto& firstOnNext = *parser.currentPage->elements.front();
  EXPECT_EQ(firstOnNext.yPos, 0);
}

TEST_F(ChapterWidowOrphanTest, HeadingMovesWithTheParagraphAfterIt) {
  paragraph(13 * 4);  // four lines
  open("h2", nullptr);
  text("Heading");
  close("h2");        // fits as the page's fifth line
  paragraph(13 * 3);  // cannot start on this page
  ASSERT_GE(pages.size(), 1u);
  EXPECT_EQ(linesOnPage(0), 4u);
  const auto& first = *static_cast<const PageLine&>(*parser.currentPage->elements.front()).getBlock();
  EXPECT_STREQ(first.wordText(0), "Heading");
}

TEST_F(ChapterWidowOrphanTest, HeadingStaysWhenFollowedOnItsPage) {
  paragraph(13 * 2);
  open("h2", nullptr);
  text("Heading");
  close("h2");
  paragraph(13 * 4);  // two of its four lines fit below the heading, two follow
  ASSERT_GE(pages.size(), 1u);
  EXPECT_EQ(linesOnPage(0), 5u);
}

TEST_F(ChapterWidowOrphanTest, TwoLineParagraphMovesWhole) {
  paragraph(13 * 4);
  paragraph(13 * 2);  // one line fits: moving just one would orphan, so both move
  ASSERT_GE(pages.size(), 1u);
  EXPECT_EQ(linesOnPage(0), 4u);
}

TEST_F(ChapterHtmlSlimParserTest, PassesIndentSettingsToNewTextBlock) {
  for (bool extraSpacing : {false, true}) {
    parser.extraParagraphSpacing = extraSpacing;
    parser.currentTextBlock.reset();
    parser.setParagraphIndentSpaces(5);
    parser.startNewTextBlock(BlockStyle());
    ASSERT_NE(parser.currentTextBlock, nullptr);
    EXPECT_EQ(parser.currentTextBlock->paragraphIndentSpaces, 5);
  }
}

TEST_F(ChapterWidowOrphanTest, CarriedReferenceKeepsItsFootnote) {
  for (const bool repeated : {false, true}) {
    SCOPED_TRACE(repeated);
    pages.clear();
    parser.currentPage.reset();
    paragraph(1);
    paragraph(1);
    parser.currentPageNextY = 32;
    parser.recentLineCount = 2;
    parser.recentLineOffsets[0] = 0;
    parser.recentLineOffsets[1] = 10;
    if (repeated) parser.currentPage->addFootnote("3", "#note", 0);
    parser.currentPage->addFootnote("2", "#other", 0);
    parser.currentPage->addFootnote("1", "#note", 16);
    parser.currentPage->addLink("#note", 0, 16, 8, 16);
    parser.currentPage->addLink("#other", 8, 0, 8, 16);
    if (repeated) parser.currentPage->addLink("#note", 0, 0, 8, 16);
    ASSERT_TRUE(parser.canCarry(1));
    parser.breakPageCarryingLines(1, 1, 20);
    ASSERT_EQ(pages.size(), 1u);
    ASSERT_EQ(parser.currentPage->footnotes.size(), 1u);
    EXPECT_STREQ(parser.currentPage->footnotes[0].href, "#note");
    EXPECT_STREQ(parser.currentPage->footnotes[0].number, "1");
    EXPECT_EQ(pages[0]->footnotes.size(), repeated ? 2u : 1u);
    EXPECT_TRUE(std::any_of(pages[0]->footnotes.begin(), pages[0]->footnotes.end(),
                            [](const auto& note) { return strcmp(note.href, "#other") == 0; }));
    EXPECT_EQ(parser.currentPage->links[0].y, 0);
  }
}

// Words divided at a line end used to push a footnote to the page before its reference.
TEST_F(ChapterWidowOrphanTest, FootnoteIsOnThePageOfItsReference) {
  parser.hyphenationEnabled = true;
  const XML_Char* link[] = {"href", "#note", nullptr};
  for (int count = 20; count < 80; ++count) {
    SCOPED_TRACE(count);
    pages.clear();
    parser.currentPage.reset();
    parser.currentPageNextY = 0;
    open("p", nullptr);
    for (int i = 0; i < count; ++i) text("abcdef\xC2\xADghilmn ");
    text("word");
    ChapterHtmlSlimParser::startElement(&parser, "a", link);
    text("1");
    close("a");
    text(" " + words(30));
    close("p");
    paragraph(1);
    int found = 0;
    const auto check = [&found](const Page& page) {
      EXPECT_EQ(page.footnotes.size(), page.links.size());
      found += static_cast<int>(page.footnotes.size());
    };
    for (const auto& page : pages) check(*page);
    if (parser.currentPage) check(*parser.currentPage);
    EXPECT_EQ(found, 1);
  }
}

// The second line of the first link used to take the entry of the second one.
TEST_F(ChapterWidowOrphanTest, LinksToTheSameNoteKeepTheirOwnFootnote) {
  const XML_Char* link[] = {"href", "#note", nullptr};
  open("p", nullptr);
  text(words(12));
  ChapterHtmlSlimParser::startElement(&parser, "a", link);
  text(words(3));  // on the first two lines
  close("a");
  text(" " + words(13 * 6));
  ChapterHtmlSlimParser::startElement(&parser, "a", link);
  text("2");
  close("a");
  text(" " + words(13 * 2));
  close("p");
  ASSERT_EQ(pages.size(), 1u);
  EXPECT_EQ(pages[0]->links.size(), 2u);
  EXPECT_EQ(parser.currentPage->links.size(), 1u);
  ASSERT_EQ(pages[0]->footnotes.size(), 1u);
  EXPECT_STRNE(pages[0]->footnotes[0].number, "2");
  ASSERT_EQ(parser.currentPage->footnotes.size(), 1u);
  EXPECT_STREQ(parser.currentPage->footnotes[0].number, "2");
}

// A long link has one entry, on the page where it starts, also when its last lines are carried.
TEST_F(ChapterWidowOrphanTest, FootnoteStaysWhereItsReferenceStarts) {
  const XML_Char* link[] = {"href", "#note", nullptr};
  open("p", nullptr);
  ChapterHtmlSlimParser::startElement(&parser, "a", link);
  text(words(13 * 5 + 3));  // six lines: the last one takes the fifth along
  close("a");
  close("p");
  ASSERT_EQ(pages.size(), 1u);
  EXPECT_EQ(linesOnPage(0), 4u);
  EXPECT_EQ(parser.currentPage->links.size(), 2u);
  EXPECT_EQ(pages[0]->footnotes.size(), 1u);
  EXPECT_TRUE(parser.currentPage->footnotes.empty());
}

// A break inside the link lays out its first line before </a>; the entry used to wait for the end of the block.
TEST_F(ChapterWidowOrphanTest, BreakInsideLinkKeepsFootnoteOnItsPage) {
  const XML_Char* link[] = {"href", "#note", nullptr};
  for (const char* block : {"p", "h2"}) {
    for (const bool inside : {true, false}) {
      for (int count = 1; count < 13 * 12; count += 5) {
        SCOPED_TRACE(std::string(block) + (inside ? " inside " : " outside ") + std::to_string(count));
        pages.clear();
        parser.currentPage.reset();
        parser.currentPageNextY = 0;
        open(block, nullptr);
        text("See ");
        ChapterHtmlSlimParser::startElement(&parser, "a", link);
        text("1");
        if (inside) {
          open("br", nullptr);
          close("br");
        }
        close("a");
        if (!inside) {
          open("br", nullptr);
          close("br");
        }
        text(words(count));
        close(block);
        paragraph(1);
        int found = 0;
        const auto check = [&found](const Page& page) {
          ASSERT_EQ(page.footnotes.size(), page.links.size());
          for (const auto& note : page.footnotes) {
            EXPECT_STREQ(note.number, "1");
            EXPECT_EQ(note.y, page.links[0].y);
            found++;
          }
        };
        for (const auto& page : pages) check(*page);
        if (parser.currentPage) check(*parser.currentPage);
        EXPECT_EQ(found, 1);
      }
    }
  }
}

TEST_F(ChapterWidowOrphanTest, FootnoteAddedBeforeItsLinkClosesGetsTheWholeLabel) {
  const XML_Char* link[] = {"href", "#note", nullptr};
  open("p", nullptr);
  ChapterHtmlSlimParser::startElement(&parser, "a", link);
  text("1");
  open("br", nullptr);
  close("br");
  text("2");
  close("a");
  close("p");
  ASSERT_EQ(parser.currentPage->footnotes.size(), 1u);
  EXPECT_STREQ(parser.currentPage->footnotes[0].number, "12");
}

// The same with a block inside the link, and with a link that goes on over the page.
TEST_F(ChapterWidowOrphanTest, BlockInsideLinkKeepsFootnoteOnItsPage) {
  const XML_Char* link[] = {"href", "#note", nullptr};
  for (const int count : {1, 13 * 7}) {
    SCOPED_TRACE(count);
    pages.clear();
    parser.currentPage.reset();
    parser.currentPageNextY = 0;
    open("p", nullptr);
    text("See ");
    ChapterHtmlSlimParser::startElement(&parser, "a", link);
    open("p", nullptr);
    text(words(count));
    close("p");
    close("a");
    text(words(13 * 9));
    close("p");
    ASSERT_GE(pages.size(), 1u);
    EXPECT_EQ(pages[0]->footnotes.size(), 1u);
    for (size_t i = 1; i < pages.size(); ++i) EXPECT_TRUE(pages[i]->footnotes.empty());
    EXPECT_TRUE(parser.currentPage->footnotes.empty());
  }
}

TEST_F(ChapterPageBreakTest, TerminalBreakAfterDoesNotCreateEmptyPage) {
  paragraph("only", "page-break-after: always");
  ASSERT_TRUE(parser.finishParse());
  EXPECT_EQ(pages, 1u);
}

TEST_F(ChapterPageBreakTest, EmptyBlockDoesNotConsumePendingBreak) {
  paragraph("before", "page-break-after: always");
  paragraph("", "page-break-before: always");
  EXPECT_EQ(pages, 0u);
  paragraph("after");
  EXPECT_EQ(pages, 1u);
  ASSERT_TRUE(parser.finishParse());
  EXPECT_EQ(pages, 2u);
}

TEST_F(ChapterInlineSizeTest, NestedRemResetKeepsItsFontInsideSizedParagraph) {
  open("p", nullptr);
  open("span", "font-size: 0.8em");
  text("small ");
  open("span", "font-size: 1rem");
  text("normal");
  close("span");
  text(" small");
  close("span");
  close("p");
  const auto lines = elementsWithTag(TAG_PageLine);
  ASSERT_EQ(lines.size(), 1u);
  const auto& block = *static_cast<const PageLine*>(lines[0])->getBlock();
  ASSERT_EQ(block.wordCount(), 3u);
  EXPECT_EQ(block.wordFontId(0, parser.fontId), NOTOSANS_12_FONT_ID);
  EXPECT_EQ(block.wordFontId(1, parser.fontId), NOTOSANS_14_FONT_ID);
  EXPECT_EQ(block.wordFontId(2, parser.fontId), NOTOSANS_12_FONT_ID);
}

TEST_F(ChapterInlineSizeTest, DescendantFontSizeResolvesAfterAncestorSize) {
  open("body", "font-size: 0.8em");
  open("p", "font-size: 1.2rem");
  text("Absolute");
  close("p");
  open("p", "font-size: 1.2em");
  text("Relative");
  close("p");
  open("p", nullptr);
  text("Inherited");
  close("p");
  close("body");
  const auto lines = elementsWithTag(TAG_PageLine);
  ASSERT_EQ(lines.size(), 3u);
  const int expected[] = {NOTOSANS_16_FONT_ID, NOTOSANS_14_FONT_ID, NOTOSANS_12_FONT_ID};
  for (size_t i = 0; i < lines.size(); ++i) {
    const auto& block = *static_cast<const PageLine*>(lines[i])->getBlock();
    EXPECT_EQ(block.wordFontId(0, NOTOSANS_14_FONT_ID), expected[i]);
  }
}

TEST_F(ChapterInlineSizeTest, SpecializedInlineTagsKeepTheirFontSize) {
  for (const char* tag : {"b", "strong", "i", "em", "u", "s", "sup", "sub", "a"}) {
    SCOPED_TRACE(tag);
    open("p", nullptr);
    text("Normal ");
    const XML_Char* attributes[] = {"style", "font-size: 0.8em", "href", "#note", nullptr};
    ChapterHtmlSlimParser::startElement(&parser, tag, attributes);
    text("small");
    close(tag);
    text(" after");
    close("p");
    const auto lines = elementsWithTag(TAG_PageLine);
    const auto& block = *static_cast<const PageLine*>(lines.back())->getBlock();
    ASSERT_EQ(block.wordCount(), 3u);
    EXPECT_EQ(block.wordFontId(1, NOTOSANS_14_FONT_ID), NOTOSANS_12_FONT_ID);
    EXPECT_EQ(block.wordFontId(2, NOTOSANS_14_FONT_ID), NOTOSANS_14_FONT_ID);
  }
}

TEST_F(ChapterInlineSizeTest, EnlargedGridCellsReserveTheirHeightAcrossPages) {
  renderer.fontLineHeights[NOTOSANS_16_FONT_ID] = 32;
  renderer.fontAscenders[NOTOSANS_16_FONT_ID] = 24;
  parser.viewportHeight = 80;
  open("table", nullptr);
  for (const bool inlineSize : {false, true}) {
    open("tr", nullptr);
    open("td", inlineSize ? nullptr : "font-size: 1.2rem");
    if (inlineSize) open("span", "font-size: 1.2rem");
    text(words(18));
    if (inlineSize) close("span");
    close("td");
    open("td", nullptr);
    text("Normal");
    close("td");
    EXPECT_FALSE(parser.tableRowStacked);
    close("tr");
  }
  close("table");
  ASSERT_TRUE(parser.finishParse());
  ASSERT_GE(pages.size(), 2u);
  size_t enlargedLines = 0;
  for (const auto& page : pages) {
    std::map<int, int> bottomByColumn;
    for (const auto& element : page->elements) {
      if (element->getTag() != TAG_PageLine) continue;
      const auto& line = static_cast<const PageLine&>(*element);
      const auto& block = *line.getBlock();
      const int lineFont = block.blockFontId(parser.fontId);
      const int height = renderer.getLineHeight(lineFont, parser.lineCompression) +
                         block.extraAscent(renderer, parser.fontId) +
                         block.getRubyShift(renderer.getFontAscenderSize(lineFont));
      EXPECT_GE(line.yPos, bottomByColumn[line.xPos]);
      EXPECT_LE(line.yPos + height, parser.viewportHeight);
      bottomByColumn[line.xPos] = line.yPos + height;
      if (line.xPos < parser.viewportWidth / 2) {
        ++enlargedLines;
        EXPECT_EQ(block.wordFontId(0, parser.fontId), NOTOSANS_16_FONT_ID);
      }
    }
  }
  EXPECT_GE(enlargedLines, 6u);
}

TEST_F(ChapterInlineSizeTest, GridCellsResolveBlockAndWordFonts) {
  open("table", nullptr);
  open("tr", nullptr);
  open("td", "font-size: 1.2rem");
  text("Large");
  close("td");
  open("td", nullptr);
  open("span", "font-size: 0.8em");
  text("Small");
  close("span");
  close("td");
  close("tr");
  close("table");
  const auto lines = elementsWithTag(TAG_PageLine);
  ASSERT_EQ(lines.size(), 2u);
  const auto& large = *static_cast<const PageLine*>(lines[0])->getBlock();
  const auto& small = *static_cast<const PageLine*>(lines[1])->getBlock();
  EXPECT_EQ(large.wordFontId(0, NOTOSANS_14_FONT_ID), NOTOSANS_16_FONT_ID);
  EXPECT_EQ(small.wordFontId(0, NOTOSANS_14_FONT_ID), NOTOSANS_12_FONT_ID);
}

TEST_F(ChapterBlockDecorationTest, BorderScopeExcludesPrecedingParentText) {
  for (const char* tag : {"div", "h2"}) {
    SCOPED_TRACE(tag);
    open("div", nullptr);
    text("Outside");
    open(tag, "border: 1px solid");
    text("Inside");
    close(tag);
    close("div");
    const auto boxes = elementsWithTag(TAG_PageBorderBox);
    const auto lines = elementsWithTag(TAG_PageLine);
    ASSERT_GE(lines.size(), 2u);
    ASSERT_FALSE(boxes.empty());
    EXPECT_GT(boxes.back()->yPos, lines[lines.size() - 2]->yPos);
    EXPECT_LT(boxes.back()->yPos, lines.back()->yPos);
  }
}

TEST_F(ChapterBlockDecorationTest, AncestorShadePaintsBeforeNestedBorders) {
  open("div", "background: #eee");
  open("p", "border: 1px solid");
  text("Inside");
  close("p");
  close("div");
  ASSERT_NE(parser.currentPage, nullptr);
  for (const bool placeholders : {false, true}) {
    renderer.boxPaints.clear();
    if (placeholders)
      parser.currentPage->renderWithImagePlaceholders(renderer, 0, 0, 0);
    else
      parser.currentPage->render(renderer, 0, 0, 0);
    ASSERT_FALSE(renderer.boxPaints.empty());
    EXPECT_EQ(renderer.boxPaints.front(), 's');
    EXPECT_NE(std::find(renderer.boxPaints.begin(), renderer.boxPaints.end(), 'b'), renderer.boxPaints.end());
    const auto firstBorder = std::find(renderer.boxPaints.begin(), renderer.boxPaints.end(), 'b');
    EXPECT_EQ(std::find(firstBorder, renderer.boxPaints.end(), 's'), renderer.boxPaints.end());
  }
}

TEST_F(ChapterBlockDecorationTest, ShadedBoxSkipsGrayscaleOverlay) {
  open("div", "background: #efeff0");
  text("Inside");
  close("div");
  ASSERT_NE(parser.currentPage, nullptr);

  for (const auto plane : {GfxRenderer::GRAYSCALE_LSB, GfxRenderer::GRAYSCALE_MSB}) {
    SCOPED_TRACE(plane);
    renderer.renderMode = plane;
    renderer.absoluteGrayPlanes = false;
    renderer.boxPaints.clear();
    parser.currentPage->render(renderer, 0, 0, 0);
    EXPECT_TRUE(renderer.boxPaints.empty());

    renderer.absoluteGrayPlanes = true;
    renderer.boxPaints.clear();
    parser.currentPage->render(renderer, 0, 0, 0);
    EXPECT_EQ(renderer.boxPaints, "s");
  }
}

TEST_F(ChapterBlockDecorationTest, UnshadedTextAndBordersRenderInEveryPass) {
  open("p", nullptr);
  text("Plain");
  close("p");
  open("div", "background: #fff; border: 1px solid");
  text("Bordered");
  close("div");
  ASSERT_NE(parser.currentPage, nullptr);

  for (const auto mode : {GfxRenderer::BW, GfxRenderer::GRAYSCALE_LSB, GfxRenderer::GRAYSCALE_MSB}) {
    SCOPED_TRACE(mode);
    renderer.renderMode = mode;
    renderer.boxPaints.clear();
    renderer.textDraws.clear();
    parser.currentPage->render(renderer, 0, 0, 0);

    EXPECT_EQ(renderer.boxPaints, "bbbb");
    ASSERT_EQ(renderer.textDraws.size(), 2u);
    EXPECT_EQ(renderer.textDraws[0].text, "Plain");
    EXPECT_EQ(renderer.textDraws[1].text, "Bordered");
  }
}

}  // namespace

TEST(ParagraphIndentation, OverridesNonnegativeCssAndPreservesHangingIndent) {
  GfxRenderer renderer;
  for (int cssIndent : {-6, 0, 13}) {
    for (uint8_t spaces : {0, 1, 2, 5}) {
      BlockStyle style;
      style.alignment = CssTextAlign::Left;
      style.textIndentDefined = true;
      style.textIndent = cssIndent;
      ParsedText text(false, false, style, spaces);
      text.addWord("word", EpdFontFamily::REGULAR);
      bool sawLine = false;
      text.layoutAndExtractLines(renderer, 0, 200, [&](std::unique_ptr<TextBlock> line, auto) {
        sawLine = true;
        EXPECT_EQ(line->wordXpos(0), cssIndent < 0 ? cssIndent : 4 * spaces);
      });
      EXPECT_TRUE(sawLine);
    }
  }
  for (uint8_t spaces : {0, 2}) {
    BlockStyle style;
    style.alignment = CssTextAlign::Left;
    ParsedText text(false, false, style, spaces);
    text.addWord("word", EpdFontFamily::REGULAR);
    text.layoutAndExtractLines(
        renderer, 0, 200, [&](std::unique_ptr<TextBlock> line, auto) { EXPECT_EQ(line->wordXpos(0), 4 * spaces); });
  }
}

TEST(ParagraphIndentation, PreservesAlignmentEligibilityAndScaledSpaceRounding) {
  GfxRenderer renderer;
  for (const auto alignment : {CssTextAlign::Left, CssTextAlign::Center}) {
    for (uint8_t spaces : {0, 2}) {
      BlockStyle style;
      style.alignment = alignment;
      style.textIndentDefined = true;
      style.textIndent = 0;
      ParsedText text(false, false, style, spaces);
      text.addWord("word", EpdFontFamily::REGULAR);
      text.layoutAndExtractLines(renderer, 0, 200, [&](std::unique_ptr<TextBlock> line, auto) {
        if (alignment == CssTextAlign::Left)
          EXPECT_EQ(line->wordXpos(0), 4 * spaces);
        else
          EXPECT_EQ(line->wordXpos(0), 84);
      });
    }
  }
  BlockStyle style;
  style.alignment = CssTextAlign::Left;
  ParsedText text(false, false, style, 2);
  text.addWord("word", EpdFontFamily::REGULAR);
  text.layoutAndExtractLines(
      renderer, 0, 200, [&](std::unique_ptr<TextBlock> line, auto) { EXPECT_EQ(line->wordXpos(0), 6); }, true, 0, 75);
}

TEST(ParagraphIndentation, ReducesOnlyFirstLineAvailableWidth) {
  GfxRenderer renderer;
  BlockStyle style;
  style.alignment = CssTextAlign::Left;
  for (uint8_t spaces : {1, 2, 5}) {
    ParsedText text(false, false, style, spaces);
    text.addWord("ab", EpdFontFamily::REGULAR);
    text.addWord("cd", EpdFontFamily::REGULAR);
    unsigned lines = 0;
    text.layoutAndExtractLines(renderer, 0, 40, [&](std::unique_ptr<TextBlock>, auto) { ++lines; });
    EXPECT_EQ(lines, spaces == 1 ? 1u : 2u);
  }
}

TEST(ParagraphIndentation, PreviewKeyTracksOffAndWidths) {
  textsettings::PreviewKey off;
  EXPECT_EQ(off.paragraphIndentSpaces, 2);
  off.paragraphIndentSpaces = PARAGRAPH_INDENT_BOOK_STYLE;
  auto on = off;
  on.paragraphIndentSpaces = 0;
  EXPECT_NE(off, on);
  on.paragraphIndentSpaces = 5;
  EXPECT_NE(off, on);
  on.paragraphIndentSpaces = 2;
  EXPECT_NE(off, on);
}

TEST(ParagraphIndentation, MigratesLegacySettingsAndMapsMenuOrder) {
  EXPECT_EQ(migrateParagraphIndentSpaces(false, 0, true), 0);
  EXPECT_EQ(migrateParagraphIndentSpaces(false, 0, false), 2);
  EXPECT_EQ(migrateParagraphIndentSpaces(true, 0, false), 0);
  EXPECT_EQ(migrateParagraphIndentSpaces(true, 2, true), 2);
  EXPECT_EQ(migrateParagraphIndentSpaces(true, 5, false), 5);
  EXPECT_EQ(migrateParagraphIndentSpaces(true, PARAGRAPH_INDENT_BOOK_STYLE, false), PARAGRAPH_INDENT_BOOK_STYLE);
  EXPECT_EQ(migrateParagraphIndentSpaces(true, -1, false), 0);
  EXPECT_EQ(migrateParagraphIndentSpaces(true, 300, false), 5);

  EXPECT_EQ(paragraphIndentToMenuIndex(PARAGRAPH_INDENT_BOOK_STYLE), 0);
  EXPECT_EQ(paragraphIndentFromMenuIndex(0), PARAGRAPH_INDENT_BOOK_STYLE);
  for (uint8_t spaces = 0; spaces <= 5; ++spaces) {
    EXPECT_EQ(paragraphIndentToMenuIndex(spaces), spaces + 1);
    EXPECT_EQ(paragraphIndentFromMenuIndex(spaces + 1), spaces);
  }
}

TEST(ParagraphIndentation, AppliesBookIndentOnlyWithCssEnabledAndBooksStyleSelected) {
  const ScopedTempDir tempDir;
  const std::string htmlPath = (tempDir.path() / "indent.xhtml").string();
  const std::string cssPath = (tempDir.path() / "indent.css").string();
  const std::string html =
      "<html><body><p class='first'>First</p><p>Second</p>"
      "<p style='text-indent: 2em'>Third</p><div>Fourth</div>"
      "<p style='text-indent: -1em; padding-left: 2em'>Fifth</p>"
      "<p style='text-indent: 500px'>Sixth</p><p style='text-indent: 120px'>Seventh</p></body></html>";
  const std::string stylesheet = "p { text-indent: 1.5em } p.first { text-indent: 0 }";
  for (const auto& [path, content] : {std::pair{htmlPath, html}, std::pair{cssPath, stylesheet}}) {
    HalFile file;
    ASSERT_TRUE(file.open(path.c_str(), "wb"));
    ASSERT_EQ(file.write(content.data(), content.size()), content.size());
  }

  CssParser cssParser(tempDir.path().string());
  {
    HalFile file;
    ASSERT_TRUE(file.open(cssPath.c_str(), "rb"));
    ASSERT_EQ(cssParser.loadFromStream(file), CssParser::ParseResult::Complete);
  }
  GfxRenderer renderer;
  for (bool cssEnabled : {false, true}) {
    for (uint8_t menuIdx = 0; menuIdx < 7; ++menuIdx) {
      const uint8_t indent = paragraphIndentFromMenuIndex(menuIdx);
      SCOPED_TRACE(testing::Message() << "cssEnabled=" << cssEnabled << ", indent=" << int(indent));
      ChapterHtmlSlimParser parser(nullptr, htmlPath, renderer, 0, 1.0f, false, 0, 200, 200, false, false, {},
                                   cssEnabled, "", "", 0, {}, nullptr, cssEnabled ? &cssParser : nullptr);
      parser.setParagraphIndentSpaces(indent);
      std::vector<int> offsets;
      parser.completePageFn = [&](std::unique_ptr<Page> page, auto, auto, auto) {
        for (const auto& element : page->elements) {
          if (element->getTag() != TAG_PageLine) continue;
          const auto* block = static_cast<const PageLine&>(*element).getBlock();
          if (block->wordCount() > 0) offsets.push_back(block->wordXpos(0));
        }
      };
      ASSERT_TRUE(parser.parseAndBuildPages());
      if (indent == PARAGRAPH_INDENT_BOOK_STYLE) {
        EXPECT_EQ(offsets, cssEnabled ? (std::vector<int>{0, 18, 24, 0, -12, 500, 120})
                                      : (std::vector<int>{0, 0, 0, 0, 0, 0, 0}));
      } else {
        const int pixels = 4 * indent;
        EXPECT_EQ(offsets,
                  (std::vector<int>{pixels, pixels, pixels, pixels, cssEnabled ? -12 : pixels, pixels, pixels}));
      }
    }
  }
}

TEST(TextSpacingLayout, TrackingSeparatesCjkTokensAndScalesWordSpaces) {
  GfxRenderer renderer;
  for (bool hyphenation : {false, true}) {
    BlockStyle style;
    style.alignment = CssTextAlign::Left;
    style.textIndentDefined = true;
    ParsedText text(hyphenation, false, style, 0);
    text.addWord("一二三", EpdFontFamily::REGULAR);
    text.addWord("四五", EpdFontFamily::REGULAR);
    unsigned lines = 0;
    text.layoutAndExtractLines(
        renderer, 0, 200,
        [&](std::unique_ptr<TextBlock> line, auto) {
          ++lines;
          ASSERT_EQ(line->wordCount(), 5);
          EXPECT_EQ(line->wordXpos(0), 0);
          EXPECT_EQ(line->wordXpos(1), 7);  // 8 px glyph, -1 px tracking
          EXPECT_EQ(line->wordXpos(2), 14);
          EXPECT_EQ(line->wordXpos(3), 28);  // 8 px glyph plus 150% of a 4 px space, no tracking
          EXPECT_EQ(line->wordXpos(4), 35);
        },
        true, -1, 150);
    EXPECT_EQ(lines, 1u);
  }
  EXPECT_EQ(renderer.getTextAdvanceX(0, "ab", EpdFontFamily::REGULAR), 16);
  EXPECT_EQ(renderer.getSpaceWidth(0, EpdFontFamily::REGULAR), 4);
}

TEST(TextSpacingLayout, WordSpacingChangesWrapThreshold) {
  GfxRenderer renderer;
  for (uint8_t percent : {50, 100, 125, 200}) {
    BlockStyle style;
    style.alignment = CssTextAlign::Left;
    style.textIndentDefined = true;
    ParsedText text(false, false, style, 0);
    text.addWord("ab", EpdFontFamily::REGULAR);
    text.addWord("cd", EpdFontFamily::REGULAR);
    unsigned lines = 0;
    text.layoutAndExtractLines(renderer, 0, 36, [&](std::unique_ptr<TextBlock>, auto) { ++lines; }, true, 0, percent);
    EXPECT_EQ(lines, percent > 100 ? 2u : 1u);  // 16 + 16 + scaled 4 px space
  }
}

TEST(TextSpacingLayout, CachedPageRestoresSpacing) {
  GfxRenderer renderer;
  BlockStyle style;
  style.alignment = CssTextAlign::Left;
  style.textIndentDefined = true;
  ParsedText text(false, false, style);
  text.addWord("一二三", EpdFontFamily::REGULAR);
  text.addWord("四五", EpdFontFamily::REGULAR);
  const ScopedTempDir tempDir;
  const auto path = (tempDir.path() / "text-spacing.bin").string();
  unsigned lines = 0;
  text.layoutAndExtractLines(
      renderer, 0, 200,
      [&](std::unique_ptr<TextBlock> line, auto) {
        ++lines;
        Page page;
        page.elements.push_back(std::make_unique<PageLine>(std::move(line), 4, 12));
        const auto* original = static_cast<const PageLine&>(*page.elements[0]).getBlock();
        {
          HalFile file;
          ASSERT_TRUE(file.open(path.c_str(), "wb"));
          ASSERT_TRUE(page.serialize(file));
        }
        HalFile file;
        ASSERT_TRUE(file.open(path.c_str(), "rb"));
        auto cachedPage = Page::deserialize(file);
        ASSERT_NE(cachedPage, nullptr);
        ASSERT_EQ(cachedPage->elements.size(), 1);
        const auto* cached = static_cast<const PageLine&>(*cachedPage->elements[0]).getBlock();
        ASSERT_NE(cached, nullptr);
        EXPECT_EQ(cached->getBlockStyle().characterSpacing, -2);
        ASSERT_EQ(cached->wordCount(), 5);
        EXPECT_EQ(cached->wordXpos(3) - cached->wordXpos(2), 10);  // 8 + half-width space
        EXPECT_EQ(file.position(), file.size());
        ASSERT_EQ(cached->wordCount(), original->wordCount());
        for (uint16_t i = 0; i < original->wordCount(); ++i) EXPECT_EQ(cached->wordXpos(i), original->wordXpos(i));
      },
      true, -2, 50);
  EXPECT_EQ(lines, 1u);
}

TEST_F(ChapterHtmlSlimParserTest, ParserAppliesTextSpacingToParagraphs) {
  parser.setTextSpacing(-1, 150);
  parser.beginParse();
  ChapterHtmlSlimParser::startElement(&parser, "p", nullptr);
  const std::string text = "\xe4\xb8\x80\xe4\xba\x8c\xe4\xb8\x89 \xe5\x9b\x9b\xe4\xba\x94";  // 一二三 四五
  ChapterHtmlSlimParser::characterData(&parser, text.c_str(), static_cast<int>(text.size()));
  ChapterHtmlSlimParser::endElement(&parser, "p");
  parser.makePages();
  ASSERT_NE(parser.currentPage, nullptr);
  unsigned lines = 0;
  for (const auto& element : parser.currentPage->elements) {
    if (element->getTag() != TAG_PageLine) continue;
    const auto& block = *static_cast<const PageLine&>(*element).getBlock();
    ++lines;
    ASSERT_EQ(block.wordCount(), 5);
    EXPECT_EQ(block.getBlockStyle().characterSpacing, -1);
    EXPECT_EQ(block.wordXpos(1) - block.wordXpos(0), 7);   // 8 px glyph, -1 px tracking
    EXPECT_EQ(block.wordXpos(3) - block.wordXpos(2), 14);  // glyph plus 150% of a 4 px space
  }
  EXPECT_EQ(lines, 1u);
}

TEST_F(ChapterHtmlSlimParserTest, NfdWordAcrossInlineStyleKeepsSourceRange) {
  parser.beginParse();
  ChapterHtmlSlimParser::startElement(&parser, "body", nullptr);
  ChapterHtmlSlimParser::startElement(&parser, "p", nullptr);
  const std::string prefix = "Cafe\xCC\x81";
  ChapterHtmlSlimParser::characterData(&parser, prefix.c_str(), static_cast<int>(prefix.size()));
  ChapterHtmlSlimParser::startElement(&parser, "b", nullptr);
  ChapterHtmlSlimParser::characterData(&parser, "s", 1);
  ChapterHtmlSlimParser::endElement(&parser, "b");
  ChapterHtmlSlimParser::endElement(&parser, "p");
  parser.makePages();
  ASSERT_NE(parser.currentPage, nullptr);
  std::string selected;
  uint32_t previousEnd = 0;
  unsigned words = 0;
  for (const auto& element : parser.currentPage->elements) {
    if (element->getTag() != TAG_PageLine) continue;
    const auto& block = *static_cast<const PageLine&>(*element).getBlock();
    for (uint16_t i = 0; i < block.wordCount(); ++i) {
      const auto range = block.wordSourceRange(i);
      EXPECT_EQ(range.start, words == 0 ? 0u : 5u);
      EXPECT_EQ(range.end, words == 0 ? 5u : 6u);
      ASSERT_TRUE(clippingText::append(selected, block.wordText(i), range.start > previousEnd ? ' ' : '\0', 4096,
                                       block.wordHasDiscretionaryHyphen(i)));
      previousEnd = range.end;
      ++words;
    }
  }
  EXPECT_EQ(words, 2u);
  EXPECT_EQ(selected, "Caf\xC3\xA9s");
}

class ClippingParagraphTest : public ChapterHtmlSlimParserTest {};

TEST_P(ClippingParagraphTest, CachedBlocksSeparateAdjacentParagraphs) {
  EXPECT_EQ(parseToParagraphText(GetParam()), "one\ntwo");
}

TEST_F(ChapterHtmlSlimParserTest, TextBetweenBlocksStaysInItsOwnParagraph) {
  EXPECT_EQ(parseToParagraphText("<p>one</p>two<div>three</div>"), "one\ntwo\nthree");
}

INSTANTIATE_TEST_SUITE_P(ClippingBoundaries, ClippingParagraphTest,
                         ::testing::Values("<p>one</p><p>two</p>", "<p>one</p>\n  <p>two</p>",
                                           "<div>one</div><div>two</div>", "<div>one</div>\n  <div>two</div>",
                                           "<p>one<br/>two</p>", "<p>o<b>ne</b></p><p>two</p>",
                                           "<p>one</p><p>&#160;two</p>", "<p>one</p><p>&#8239;two</p>",
                                           "one<div>two</div>", "<div>one<div>two</div></div>",
                                           "<div>one<p>two</p></div>", "<div>one<h3>two</h3></div>"));

TEST(TextSpacingLayout, ParagraphMarkerSurvivesBidiAndOnlyMarksFirstExtractedLine) {
  GfxRenderer renderer;
  for (const bool focus : {false, true}) {
    BlockStyle style;
    style.isRtl = true;
    style.directionDefined = true;
    style.alignment = CssTextAlign::Right;
    ParsedText text(false, focus, style, 0);
    text.addWord("אחד", EpdFontFamily::REGULAR);
    text.addWord("alpha", EpdFontFamily::REGULAR);
    text.addWord("beta", EpdFontFamily::REGULAR);
    text.addWord("שני", EpdFontFamily::REGULAR);
    unsigned lines = 0;
    unsigned starts = 0;
    auto inspect = [&](std::unique_ptr<TextBlock> block, auto) {
      for (uint16_t i = 0; i < block->wordCount(); ++i) {
        if (!block->wordStartsParagraph(i)) continue;
        EXPECT_EQ(lines, 0u);
        EXPECT_STREQ(block->wordText(i), "אחד");
        ++starts;
      }
      ++lines;
    };
    text.layoutAndExtractLines(renderer, 0, 100, inspect, false);
    ASSERT_GT(lines, 0u);
    ASSERT_GT(text.size(), 0u);
    text.layoutAndExtractLines(renderer, 0, 100, inspect);
    EXPECT_EQ(starts, 1u);
    EXPECT_GT(lines, 1u);
  }
}

TEST(KoreanLayout, HangulWordsStayWholeAndWrapAtSpaces) {
  GfxRenderer renderer;
  {
    BlockStyle style;
    style.alignment = CssTextAlign::Left;
    style.textIndentDefined = true;
    ParsedText text(false, false, style, 0);
    text.addWord("가나다", EpdFontFamily::REGULAR);
    text.addWord("라마", EpdFontFamily::REGULAR);
    text.addWord("3개를", EpdFontFamily::REGULAR);
    text.addWord("iPhone을", EpdFontFamily::REGULAR);
    std::vector<std::vector<std::string>> lines;
    text.layoutAndExtractLines(renderer, 0, 60, [&](std::unique_ptr<TextBlock> line, auto) {
      auto& words = lines.emplace_back();
      for (uint16_t i = 0; i < line->wordCount(); ++i) words.emplace_back(line->wordText(i));
    });
    // 가나다 라마 is 24 + 4 + 16 px; adding 3개를 would need 72 px, and no break exists inside it.
    const std::vector<std::vector<std::string>> expected{{"가나다", "라마"}, {"3개를"}, {"iPhone을"}};
    EXPECT_EQ(lines, expected);
  }
}

TEST(KoreanLayout, JustifiedHangulStretchesOnlyWordSpaces) {
  GfxRenderer renderer;
  BlockStyle style;
  style.alignment = CssTextAlign::Justify;
  style.textIndentDefined = true;
  ParsedText text(false, false, style, 0);
  for (const char* word : {"가나", "다라", "마바", "사아"}) text.addWord(word, EpdFontFamily::REGULAR);
  unsigned lines = 0;
  text.layoutAndExtractLines(renderer, 0, 60, [&](std::unique_ptr<TextBlock> line, auto) {
    if (lines++ != 0) return;
    // 3 x 16 px words + 2 x 4 px spaces leave 4 px, split across the two spaces only.
    ASSERT_EQ(line->wordCount(), 3);
    EXPECT_EQ(line->wordXpos(0), 0);
    EXPECT_EQ(line->wordXpos(1), 22);
    EXPECT_EQ(line->wordXpos(2), 44);
  });
  EXPECT_EQ(lines, 2u);
}

TEST(KoreanLayout, HangulGluedAcrossInlineStyleIsUnbreakable) {
  GfxRenderer renderer;
  BlockStyle style;
  style.alignment = CssTextAlign::Justify;
  style.textIndentDefined = true;
  ParsedText text(false, false, style);
  text.addWord("가나", EpdFontFamily::REGULAR);
  text.addWord("한국", EpdFontFamily::REGULAR);
  text.addWord("어", EpdFontFamily::BOLD, false, /*attachToPrevious=*/true);
  std::vector<std::vector<std::string>> lines;
  text.layoutAndExtractLines(renderer, 0, 40, [&](std::unique_ptr<TextBlock> line, auto) {
    auto& words = lines.emplace_back();
    for (uint16_t i = 0; i < line->wordCount(); ++i) words.emplace_back(line->wordText(i));
  });
  // 가나 한국 fits in 36 px, but 어 is glued to 한국, so the whole word moves down.
  const std::vector<std::vector<std::string>> expected{{"가나"}, {"한국", "어"}};
  EXPECT_EQ(lines, expected);
}

TEST(TextDecorationPosition, StrikeUsesGlyphBodyAndFollowsScriptScaling) {
  GfxRenderer renderer;
  constexpr int top = 20;
  for (const auto script : {EpdFontFamily::REGULAR, EpdFontFamily::SUP, EpdFontFamily::SUB}) {
    ParsedText text(false, false, BlockStyle{}, 0);
    text.addWord("example", static_cast<EpdFontFamily::Style>(EpdFontFamily::STRIKETHROUGH | script));
    text.layoutAndExtractLines(renderer, 0, 200, [&](std::unique_ptr<TextBlock> line, uint32_t) {
      renderer.drawnLineCount = 0;
      line->render(renderer, 0, 0, top);
      ASSERT_EQ(renderer.drawnLineCount, 1);
      // Fixture baseline is top + 12; glyph body is 10 pixels, halved for scripts.
      const int expected = script == EpdFontFamily::SUP ? 26 : script == EpdFontFamily::SUB ? 33 : 27;
      EXPECT_EQ(renderer.lastLineY, expected);
    });
  }
}

TEST(TextDecorationPosition, UnderlineStaysBelowBaseline) {
  GfxRenderer renderer;
  ParsedText text(false, false, BlockStyle{}, 0);
  text.addWord("example", EpdFontFamily::UNDERLINE);
  text.layoutAndExtractLines(renderer, 0, 200, [&](std::unique_ptr<TextBlock> line, uint32_t) {
    line->render(renderer, 0, 0, 20);
    EXPECT_EQ(renderer.lastLineY, 34);
  });
}

TEST(TextSpacingLayout, UsesShapingMemoOnlyForParagraphsWithIndicText) {
  GfxRenderer renderer;
  for (const char* word : {"office", "שָׁלוֹם", "कि", "漢कि"}) {
    ParsedText text;
    text.addWord(word, EpdFontFamily::REGULAR);
    const unsigned before = GfxRenderer::shapingMemoStarts;
    unsigned lines = 0;
    text.layoutAndExtractLines(renderer, 0, 200, [&](std::unique_ptr<TextBlock> block, auto) {
      EXPECT_TRUE(block->valid());
      ++lines;
    });
    EXPECT_GT(lines, 0u);
    const bool indic = std::strstr(word, "कि") != nullptr;
    EXPECT_EQ(GfxRenderer::shapingMemoStarts - before, indic ? 1u : 0u) << word;
  }
}

namespace {
using RectFills = std::vector<GfxRenderer::RectFill>;

// Guides of every line, drawn as if the lines were one page with the body at (0, 0).
RectFills guidelinesOf(const GfxRenderer& renderer, const std::vector<std::unique_ptr<Page>>& pages, const int width) {
  renderer.lines.clear();
  for (const auto& page : pages) page->renderGuidelines(renderer, 0, 0, 0, width);
  return renderer.lines;
}
}  // namespace

TEST(ReadingGuidelines, SitAQuarterEmBelowTheBaselineWhateverTheLetters) {
  GfxRenderer renderer;
  Page page;
  const auto addLine = [&page](const std::vector<std::string>& words, const int16_t y, const BlockStyle& style = {}) {
    auto block = std::make_unique<TextBlock>(words, std::vector<int16_t>(words.size()),
                                             std::vector<EpdFontFamily::Style>(words.size()), std::vector<uint8_t>{},
                                             std::vector<uint16_t>{}, style);
    page.elements.push_back(std::make_unique<PageLine>(std::move(block), style.leftInset(), y));
  };
  BlockStyle heading;
  heading.isHeading = true;
  BlockStyle quote;
  quote.marginLeft = 20;
  quote.paddingRight = 30;
  addLine({"Title"}, 0, heading);
  addLine({"aaa"}, 20);
  addLine({" ", "\u2003", "\u3000"}, 40);  // blank paragraph
  addLine({"gjp", "\u00c9"}, 60);
  addLine({" ", "a"}, 80, quote);

  page.renderGuidelines(renderer, 0, 10, 100, 200);
  // Fixture font: ascender 12, em 16.
  EXPECT_EQ(renderer.lines, (RectFills{{10, 136, 200, 1}, {10, 176, 200, 1}, {30, 196, 150, 1}}));
}

TEST(ReadingGuidelines, StopAtTheScreenEdge) {
  GfxRenderer renderer;
  Page page;
  BlockStyle wide;
  wide.marginRight = -50;
  auto block = std::make_unique<TextBlock>(std::vector<std::string>{"aaa"}, std::vector<int16_t>(1),
                                           std::vector<EpdFontFamily::Style>(1), std::vector<uint8_t>{},
                                           std::vector<uint16_t>{}, wide);
  page.elements.push_back(std::make_unique<PageLine>(std::move(block), 0, 0));
  page.renderGuidelines(renderer, 0, 10, 0, renderer.getScreenWidth() - 20);
  ASSERT_EQ(renderer.lines.size(), 1u);
  EXPECT_EQ(renderer.lines[0].x + renderer.lines[0].width, renderer.getScreenWidth());
}

TEST(ReadingGuidelines, FollowTheBaselineOfRubyAndLargerWords) {
  GfxRenderer renderer;
  renderer.fontMap.emplace(7, EpdFontFamily(12, nullptr));
  renderer.fontAscenders[7] = 20;
  const std::vector<std::string> words{"word"};
  const std::vector<EpdFontFamily::Style> styles{EpdFontFamily::REGULAR};
  const TextBlock ruby(words, {0}, styles, {}, {}, BlockStyle(), {"ruby"});
  EXPECT_EQ(ruby.guidelineOffset(renderer, 0), 6 + 12 + 4);
  TextBlock larger(words, {0}, styles, {}, {});
  const uint8_t slots[] = {1};
  ASSERT_TRUE(larger.setWordFonts(slots, {7, 0, 0}));
  EXPECT_EQ(larger.guidelineOffset(renderer, 0), 20 + 4);
}

TEST_F(ChapterBlockDecorationTest, GuidelinesSkipEveryHeadingLine) {
  for (const char* tag : {"h1", "h2", "h3", "h4", "h5", "h6"}) {
    open(tag, nullptr);
    text("Title");
    open("br", nullptr);
    close("br");
    text("subtitle");
    open("div", nullptr);
    text("nested");
    close("div");
    close(tag);
  }
  EXPECT_EQ(elementsWithTag(TAG_PageLine).size(), 18u);
  EXPECT_TRUE(guidelinesOf(renderer, pages, parser.viewportWidth).empty());
  open("p", nullptr);
  text("body");
  close("p");
  EXPECT_EQ(elementsWithTag(TAG_PageLine).size(), 19u);
  EXPECT_EQ(guidelinesOf(renderer, pages, parser.viewportWidth).size(), 1u);
}

TEST_F(ChapterBlockDecorationTest, GuidelinesSkipHeadingTextAfterAnImage) {
  parser.epub = std::make_shared<Epub>();
  parser.epub->imageBytes = {'G', 'I', 'F', '8', '9', 'a', 1, 0, 1, 0};
  parser.imageRendering = 0;
  const ScopedTempDir tempDir;
  parser.imageBasePath = (tempDir.path() / "heading-").string();
  Epub::enableGifProbeForTest = true;
  const XML_Char* image[] = {"src", "ornament.gif", nullptr};
  open("h1", nullptr);
  ChapterHtmlSlimParser::startElement(&parser, "img", image);
  close("img");
  text("Title");
  close("h1");
  EXPECT_EQ(elementsWithTag(TAG_PageImage).size(), 1u);
  EXPECT_EQ(elementsWithTag(TAG_PageLine).size(), 1u);
  EXPECT_TRUE(guidelinesOf(renderer, pages, parser.viewportWidth).empty());
}

TEST_F(ChapterBlockDecorationTest, GuidelinesStartBesideADropCap) {
  open("p", nullptr);
  open("span", "float: left; font-size: 3em");
  text("T");
  close("span");
  text("he " + words(60));
  close("p");
  const auto lines = elementsWithTag(TAG_PageLine);
  const auto guides = guidelinesOf(renderer, pages, parser.viewportWidth);
  ASSERT_EQ(guides.size(), lines.size());
  ASSERT_GT(guides.size(), 4u);
  EXPECT_GT(guides[2].x, 0);
  EXPECT_EQ(guides[3].x, 0);
  for (const auto& guide : guides) EXPECT_EQ(guide.x + guide.width, parser.viewportWidth);
}

TEST_F(ChapterTableBorderTest, GuidelinesStayInsideTheirCell) {
  const XML_Char* attributes[] = {"border", "1", nullptr};
  table(attributes, nullptr);
  const auto boxes = elementsWithTag(TAG_PageBorderBox);
  const auto guides = guidelinesOf(renderer, pages, parser.viewportWidth);
  ASSERT_EQ(boxes.size(), 2u);
  ASSERT_EQ(guides.size(), 2u);
  EXPECT_EQ(guides[0].y, guides[1].y);
  EXPECT_GT(guides[0].y, boxes[0]->yPos);
  EXPECT_GT(guides[0].x, boxes[0]->xPos);
  EXPECT_LT(guides[0].x + guides[0].width, boxes[1]->xPos);
  EXPECT_GT(guides[1].x, boxes[1]->xPos);
  EXPECT_LT(guides[1].x + guides[1].width, parser.viewportWidth);
}

TEST_F(ChapterHtmlSlimParserTest, SpanFootnoteTargetsResolveToTheirPage) {
  constexpr int NOTES = 40;
  std::string html = "<html><head><title>Notes</title></head><body>";
  for (int i = 0; i < NOTES; ++i) {
    const auto n = std::to_string(i);
    html +=
        "<span id=\"id" + n + "\">\n  <div><p>NOTE" + n + "</p></div>\r\n  <p>caf\u00e9 &#233; &amp; text</p></span>\n";
  }
  html += "<span id=\"end\"/></body></html>";
  const ScopedTempDir tempDir;
  filepath = (tempDir.path() / "span-notes.xhtml").string();
  {
    HalFile file;
    ASSERT_TRUE(file.open(filepath.c_str(), "wb"));
    ASSERT_EQ(file.write(html.data(), html.size()), html.size());
  }
  parser.viewportWidth = 160;
  parser.viewportHeight = 60;
  std::vector<uint32_t> pageStarts;
  std::vector<std::string> pageWords;
  parser.completePageFn = [&](std::unique_ptr<Page> page, auto, auto, const uint32_t offset) {
    pageStarts.push_back(offset);
    auto& words = pageWords.emplace_back(" ");
    for (const auto& element : page->elements) {
      if (element->getTag() != TAG_PageLine) continue;
      const auto& block = *static_cast<const PageLine&>(*element).getBlock();
      for (uint16_t i = 0; i < block.wordCount(); ++i) words += std::string(block.wordText(i)) + " ";
    }
  };
  ASSERT_TRUE(parser.parseAndBuildPages());
  ASSERT_GT(pageStarts.size(), 10u);
  EXPECT_TRUE(parser.getAnchors().empty());
  for (int i = 0; i < NOTES; ++i) {
    const auto n = std::to_string(i);
    const auto offset = findAnchorTextOffset(filepath, "id" + n);
    ASSERT_TRUE(offset.has_value()) << n;
    const size_t page = std::upper_bound(pageStarts.begin(), pageStarts.end(), *offset) - pageStarts.begin() - 1;
    EXPECT_NE(pageWords[page].find(" NOTE" + n + " "), std::string::npos) << n << " -> page " << page;
  }
  EXPECT_FALSE(findAnchorTextOffset(filepath, "missing").has_value());
  EXPECT_FALSE(findAnchorTextOffset(filepath, "end").has_value());
}

TEST_F(ChapterHtmlSlimParserTest, AnchorBeforeByteOrderMarkResolvesToItsPage) {
  const std::string html =
      "<html><body><p>Before</p>"
      "<p style=\"page-break-before:always\"><span id=\"fn\">&#xfeff;NOTE</span></p></body></html>";
  const ScopedTempDir tempDir;
  filepath = (tempDir.path() / "bom-note.xhtml").string();
  {
    HalFile file;
    ASSERT_TRUE(file.open(filepath.c_str(), "wb"));
    ASSERT_EQ(file.write(html.data(), html.size()), html.size());
  }
  std::vector<uint32_t> pageStarts;
  parser.completePageFn = [&](auto, auto, auto, const uint32_t offset) { pageStarts.push_back(offset); };
  ASSERT_TRUE(parser.parseAndBuildPages());
  ASSERT_EQ(pageStarts.size(), 2u);
  const auto offset = findAnchorTextOffset(filepath, "fn");
  ASSERT_TRUE(offset.has_value());
  EXPECT_EQ(*offset, pageStarts[1]);
}

namespace {

std::vector<std::string> parseHtmlToPageWords(ChapterHtmlSlimParser& parser, std::string& filepath,
                                              const std::string& html, const uint16_t width, const uint16_t height) {
  const ScopedTempDir tempDir;
  filepath = (tempDir.path() / "anchors.xhtml").string();
  HalFile file;
  EXPECT_TRUE(file.open(filepath.c_str(), "wb"));
  EXPECT_EQ(file.write(html.data(), html.size()), html.size());
  file.close();

  parser.viewportWidth = width;
  parser.viewportHeight = height;
  std::vector<std::string> pageWords;
  parser.completePageFn = [&](std::unique_ptr<Page> page, auto, auto, auto) {
    auto& words = pageWords.emplace_back(" ");
    for (const auto& element : page->elements) {
      if (element->getTag() != TAG_PageLine) continue;
      const auto& block = *static_cast<const PageLine&>(*element).getBlock();
      for (uint16_t i = 0; i < block.wordCount(); ++i) words += std::string(block.wordText(i)) + " ";
    }
  };
  EXPECT_TRUE(parser.parseAndBuildPages());
  return pageWords;
}

std::optional<uint16_t> findRecordedAnchor(const ChapterHtmlSlimParser& parser, const std::string& id) {
  for (const auto& [key, page] : parser.getAnchors()) {
    if (key == id) return page;
  }
  return std::nullopt;
}

}  // namespace

TEST_F(ChapterHtmlSlimParserTest, InlineFootnoteAnchorsInMultiPageParagraphResolveToExactPage) {
  std::string body = "<p>Intro <a id=\"ref0\" href=\"#fn0\">[0]</a> ";
  for (int i = 0; i < 30; ++i) body += "word" + std::to_string(i) + " ";
  body += "<a id=\"ref1\" href=\"#fn1\">[1]</a> ";
  for (int i = 30; i < 60; ++i) body += "word" + std::to_string(i) + " ";
  body += "<a id=\"ref2\" href=\"#fn2\">[2]</a> tail.</p>";

  const auto pageWords = parseHtmlToPageWords(parser, filepath, "<html><body>" + body + "</body></html>", 160, 60);
  ASSERT_GE(pageWords.size(), 3u);
  for (int n = 0; n < 3; ++n) {
    const auto recorded = findRecordedAnchor(parser, "ref" + std::to_string(n));
    ASSERT_TRUE(recorded.has_value());
    ASSERT_LT(*recorded, pageWords.size());
    EXPECT_NE(pageWords[*recorded].find(" [" + std::to_string(n) + "] "), std::string::npos);
  }
}

TEST_F(ChapterHtmlSlimParserTest, BlockAnchorPushedToNextPageAndCarriedHeadingResolveToActualPage) {
  const std::string html =
      "<html><body>"
      "<p>Alpha beta gamma delta epsilon zeta eta theta iota kappa lambda mu</p>"
      "<h2 id=\"carried-h2\">Heading</h2>"
      "<p id=\"pushed-p\">Body one two three four five six seven eight</p>"
      "<p id=\"forced-p\" style=\"page-break-before:always\">Forced page text</p>"
      "</body></html>";
  const auto pageWords = parseHtmlToPageWords(parser, filepath, html, 160, 72);
  ASSERT_GE(pageWords.size(), 3u);

  const auto h2Page = findRecordedAnchor(parser, "carried-h2");
  const auto pushedPage = findRecordedAnchor(parser, "pushed-p");
  const auto forcedPage = findRecordedAnchor(parser, "forced-p");
  ASSERT_TRUE(h2Page && pushedPage && forcedPage);
  ASSERT_LT(*h2Page, pageWords.size());
  ASSERT_LT(*pushedPage, pageWords.size());
  ASSERT_LT(*forcedPage, pageWords.size());
  EXPECT_GT(*h2Page, 0u);
  EXPECT_EQ(*pushedPage, *h2Page);
  EXPECT_GT(*forcedPage, *pushedPage);
  EXPECT_NE(pageWords[*h2Page].find(" Heading "), std::string::npos);
  EXPECT_NE(pageWords[*pushedPage].find(" Body "), std::string::npos);
  EXPECT_NE(pageWords[*forcedPage].find(" Forced "), std::string::npos);
}

TEST_F(ChapterHtmlSlimParserTest, BareBodyTocAnchorDoesNotEmitTrailingBlankPage) {
  parser.tocAnchors = {"chapter"};
  const auto pageWords =
      parseHtmlToPageWords(parser, filepath, "<html><body id=\"chapter\">Chapter text</body></html>", 160, 60);
  ASSERT_EQ(pageWords.size(), 1u);
  EXPECT_NE(pageWords[0].find(" Chapter "), std::string::npos);
  EXPECT_EQ(findRecordedAnchor(parser, "chapter"), std::optional<uint16_t>(0));
}

TEST_F(ChapterHtmlSlimParserTest, InlineTocAnchorWithSiblingIdStaysOnItsContentPage) {
  parser.tocAnchors = {"target"};
  const auto pageWords = parseHtmlToPageWords(
      parser, filepath, "<html><body><p><a id=\"target\">MARK</a> chapter <a id=\"note\">note</a></p></body></html>",
      160, 60);
  ASSERT_EQ(pageWords.size(), 1u);
  EXPECT_NE(pageWords[0].find(" MARK "), std::string::npos);
  EXPECT_EQ(findRecordedAnchor(parser, "target"), std::optional<uint16_t>(0));
  EXPECT_EQ(findRecordedAnchor(parser, "note"), std::optional<uint16_t>(0));
}

TEST_F(ChapterHtmlSlimParserTest, TerminalEmptyInlineTocAnchorDoesNotEmitTrailingBlankPage) {
  parser.tocAnchors = {"target"};
  const auto pageWords =
      parseHtmlToPageWords(parser, filepath, "<html><body><p>Text</p><a id=\"target\"/></body></html>", 160, 60);
  ASSERT_EQ(pageWords.size(), 1u);
  EXPECT_NE(pageWords[0].find(" Text "), std::string::npos);
  EXPECT_EQ(findRecordedAnchor(parser, "target"), std::optional<uint16_t>(0));
}

TEST_F(ChapterHtmlSlimParserTest, StackedTableFallbackRetainsPerClosedCellAnchors) {
  std::string cell0;
  for (int i = 0; i < 40; ++i) cell0 += "alpha" + std::to_string(i) + " ";
  const std::string html =
      "<html><body><table><tr><td>a</td><td>b</td><td>c</td></tr>"
      "<tr><td>" +
      cell0 + "</td><td>Before <a id=\"cell2-anchor\">TARGET</a> after</td></tr></table></body></html>";
  // Unplanned 2-cell row in a narrow viewport falls back to stacked layout after both cells close.
  const auto pageWords = parseHtmlToPageWords(parser, filepath, html, 60, 60);
  ASSERT_GE(pageWords.size(), 2u);
  const auto recorded = findRecordedAnchor(parser, "cell2-anchor");
  ASSERT_TRUE(recorded.has_value());
  ASSERT_LT(*recorded, pageWords.size());
  EXPECT_GT(*recorded, 0u);
  EXPECT_NE(pageWords[*recorded].find(" TARGET "), std::string::npos);
}

TEST_F(ChapterHtmlSlimParserTest, InlineAnchorWithLeadingSpaceAfterBufferedWordResolvesToLinkPage) {
  std::string html = "<html><body><p>";
  for (int i = 0; i < 40; ++i) {
    html += "word" + std::to_string(i) + "<a id=\"ref" + std::to_string(i) + "\" href=\"#fn" + std::to_string(i) +
            "\"> [N" + std::to_string(i) + "]</a> ";
  }
  html += "tail1 tail2 tail3 tail4 tail5 tail6 tail7 tail8.</p></body></html>";

  const auto pageWords = parseHtmlToPageWords(parser, filepath, html, 140, 60);
  ASSERT_GE(pageWords.size(), 4u);
  int crossPageSplits = 0;
  for (int i = 0; i < 40; ++i) {
    const auto recorded = findRecordedAnchor(parser, "ref" + std::to_string(i));
    ASSERT_TRUE(recorded.has_value());
    ASSERT_LT(*recorded, pageWords.size());
    EXPECT_NE(pageWords[*recorded].find(" [N" + std::to_string(i) + "] "), std::string::npos);
    if (*recorded > 0 && pageWords[*recorded - 1].find(" word" + std::to_string(i) + " ") != std::string::npos) {
      ++crossPageSplits;
    }
  }
  EXPECT_GT(crossPageSplits, 0);
}

TEST_F(ChapterHtmlSlimParserTest, OversizedSplitWordBeforeInlineAnchorResolvesToMarkerPage) {
  const std::string html =
      "<html><body><p>"
      "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA "
      "BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB "
      "<a id=\"after-split\" href=\"#fn\">[MARK]</a> "
      "follow1 follow2 follow3 follow4 follow5 follow6</p></body></html>";
  const auto pageWords = parseHtmlToPageWords(parser, filepath, html, 64, 36);
  ASSERT_GE(pageWords.size(), 2u);
  const auto recorded = findRecordedAnchor(parser, "after-split");
  ASSERT_TRUE(recorded.has_value());
  ASSERT_LT(*recorded, pageWords.size());
  EXPECT_GT(*recorded, 0u);
  EXPECT_NE(pageWords[*recorded].find(" [MARK] "), std::string::npos);
}

TEST_F(ChapterHtmlSlimParserTest, AnchorOnDropCapParagraphResolvesToDropCapPage) {
  parser.embeddedStyle = true;
  const std::string html =
      "<html><body>"
      "<p>Before one two three four five six seven eight nine ten eleven twelve</p>"
      "<p id=\"dropcap-anchor\"><span style=\"float:left;font-size:3em\">T</span>he "
      "drop cap paragraph wraps beside the large initial letter on the next page.</p>"
      "</body></html>";
  const auto pageWords = parseHtmlToPageWords(parser, filepath, html, 140, 60);
  ASSERT_GE(pageWords.size(), 2u);
  const auto recorded = findRecordedAnchor(parser, "dropcap-anchor");
  ASSERT_TRUE(recorded.has_value());
  ASSERT_LT(*recorded, pageWords.size());
  EXPECT_GT(*recorded, 0u);
  EXPECT_NE(pageWords[*recorded].find(" he "), std::string::npos);
}

TEST_F(ChapterHtmlSlimParserTest, EmptyBorderedTocBlockBreaksBeforeBorder) {
  parser.embeddedStyle = true;
  parser.tocAnchors = {"chapter"};
  const std::string html =
      "<html><body><p>Before</p>"
      "<div id=\"chapter\" style=\"border-top:1px solid;padding-top:4px\"></div>"
      "<p>After</p></body></html>";
  const ScopedTempDir tempDir;
  filepath = (tempDir.path() / "bordered-toc.xhtml").string();
  HalFile file;
  ASSERT_TRUE(file.open(filepath.c_str(), "wb"));
  ASSERT_EQ(file.write(html.data(), html.size()), html.size());
  file.close();

  parser.viewportWidth = 160;
  parser.viewportHeight = 80;
  std::vector<bool> pageHasBorder;
  std::vector<std::string> pageWords;
  parser.completePageFn = [&](std::unique_ptr<Page> page, auto, auto, auto) {
    bool hasBorder = false;
    auto& words = pageWords.emplace_back(" ");
    for (const auto& element : page->elements) {
      if (element->getTag() == TAG_PageBorderBox) hasBorder = true;
      if (element->getTag() != TAG_PageLine) continue;
      const auto& block = *static_cast<const PageLine&>(*element).getBlock();
      for (uint16_t i = 0; i < block.wordCount(); ++i) words += std::string(block.wordText(i)) + " ";
    }
    pageHasBorder.push_back(hasBorder);
  };
  ASSERT_TRUE(parser.parseAndBuildPages());
  ASSERT_EQ(pageWords.size(), 2u);
  EXPECT_FALSE(pageHasBorder[0]);
  EXPECT_TRUE(pageHasBorder[1]);
  EXPECT_NE(pageWords[1].find(" After "), std::string::npos);
  EXPECT_EQ(findRecordedAnchor(parser, "chapter"), std::optional<uint16_t>(1));
}

TEST_F(ChapterHtmlSlimParserTest, AnchoredTextBeforeOverflowingEmptyBorderedBlocksKeepsItsPage) {
  parser.embeddedStyle = true;
  const std::string html =
      "<html><body><p><a id=\"text-anchor\">Lead</a></p>"
      "<div style=\"border:1px solid;padding-top:20px;padding-bottom:20px\"></div>"
      "<div style=\"border:1px solid;padding-top:20px;padding-bottom:20px\"></div>"
      "<p>Tail</p></body></html>";
  const auto pageWords = parseHtmlToPageWords(parser, filepath, html, 160, 50);
  ASSERT_GE(pageWords.size(), 3u);
  const auto recorded = findRecordedAnchor(parser, "text-anchor");
  ASSERT_TRUE(recorded.has_value());
  EXPECT_EQ(*recorded, 0u);
  EXPECT_NE(pageWords[0].find(" Lead "), std::string::npos);
}

namespace {

// Larger than the page write buffer, with every record type that follows the lines.
void fillLargePage(Page& page, const std::string& prefix) {
  for (int16_t line = 0; line < 60; ++line) {
    std::vector<std::string> words;
    std::vector<int16_t> positions;
    for (int16_t i = 0; i < 12; ++i) {
      words.push_back(prefix + std::to_string(line * 12 + i));
      positions.push_back(i * 40);
    }
    const std::vector<EpdFontFamily::Style> styles(words.size(), EpdFontFamily::REGULAR);
    auto block = std::make_unique<TextBlock>(words, positions, styles, std::vector<uint8_t>{}, std::vector<uint16_t>{});
    page.elements.push_back(std::make_unique<PageLine>(std::move(block), 0, line * 12));
  }
  page.addFootnote("1", (prefix + "note").c_str());
  ASSERT_TRUE(page.addLink((prefix + "link").c_str(), 1, 2, 3, 4));
}

void expectLargePage(const Page& page, const std::string& prefix) {
  ASSERT_EQ(page.elements.size(), 60u);
  for (int line = 0; line < 60; ++line) {
    const auto& block = *static_cast<const PageLine&>(*page.elements[line]).getBlock();
    ASSERT_EQ(block.wordCount(), 12);
    for (int i = 0; i < 12; ++i) EXPECT_EQ(block.wordText(i), prefix + std::to_string(line * 12 + i));
  }
  ASSERT_EQ(page.footnotes.size(), 1u);
  EXPECT_EQ(page.footnotes[0].href, prefix + "note");
  ASSERT_EQ(page.links.size(), 1u);
  EXPECT_EQ(page.links[0].href, prefix + "link");
  EXPECT_EQ(page.links[0].height, 4);
}

}  // namespace

TEST(PageSerialization, ConsecutiveLargePagesKeepTheirFileOffsets) {
  const ScopedTempDir tempDir;
  const auto path = tempDir.path() / "pages.bin";
  size_t secondPage = 0;
  {
    HalFile file;
    ASSERT_TRUE(file.open(path.c_str(), "wb"));
    Page first, second;
    fillLargePage(first, "first");
    fillLargePage(second, "second");
    ASSERT_TRUE(first.serialize(file));
    // Section stores this position in its page table right after each page.
    secondPage = file.position();
    ASSERT_GT(secondPage, 2 * 4096u);
    ASSERT_TRUE(second.serialize(file));
  }
  HalFile file;
  ASSERT_TRUE(file.open(path.c_str(), "rb"));
  ASSERT_TRUE(file.seek(secondPage));
  const auto second = Page::deserialize(file);
  ASSERT_NE(second, nullptr);
  expectLargePage(*second, "second");
  ASSERT_TRUE(file.seek(0));
  const auto first = Page::deserialize(file);
  ASSERT_NE(first, nullptr);
  expectLargePage(*first, "first");
}

TEST(PageSerialization, ReportsAWriteThatStopsPartway) {
  const ScopedTempDir tempDir;
  const auto path = tempDir.path() / "short.bin";
  Page page;
  fillLargePage(page, "word");
  size_t size = 0;
  {
    HalFile file;
    ASSERT_TRUE(file.open(path.c_str(), "wb"));
    ASSERT_TRUE(page.serialize(file));
    size = file.position();
  }
  for (const size_t limit : {size_t{0}, size_t{5000}, size - 1}) {
    HalFile file;
    ASSERT_TRUE(file.open(path.c_str(), "wb"));
    file.limitWritesTo(limit);
    EXPECT_FALSE(page.serialize(file)) << limit;
  }
}

TEST(PageSerialization, RejectsATruncatedPage) {
  const ScopedTempDir tempDir;
  const auto path = tempDir.path() / "truncated.bin";
  {
    HalFile file;
    ASSERT_TRUE(file.open(path.c_str(), "wb"));
    Page page;
    page.addFootnote("1", "note");
    ASSERT_TRUE(page.serialize(file));
  }
  std::filesystem::resize_file(path, std::filesystem::file_size(path) - 10);
  HalFile file;
  ASSERT_TRUE(file.open(path.c_str(), "rb"));
  // The link count is missing and the footnote is cut short.
  EXPECT_EQ(Page::deserialize(file), nullptr);
}
