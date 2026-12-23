#include <gtest/gtest.h>

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "ChapterXPathResolver.h"
#include "KOReaderXPath.h"

namespace {
std::shared_ptr<Epub> epubWith(std::string xhtml) {
  std::vector<std::string> spine;
  spine.push_back(std::move(xhtml));
  return std::make_shared<Epub>(std::move(spine));
}

constexpr char kNestedFixture[] = R"(<?xml version="1.0" encoding="UTF-8"?>
<html xmlns="http://www.w3.org/1999/xhtml"><body><div><section><p>Alpha bravo</p><p>Second <em>nested</em> tail</p></section></div></body></html>)";

constexpr char kNonVisibleInlineFixture[] =
    R"(<html><body><p><RP><span>hidden</span></RP>Visible text</p></body></html>)";

constexpr char kCommentBoundaryFixture[] = R"(<html><body><p>before<!--comment-->after</p></body></html>)";
constexpr char kProcessingInstructionBoundaryFixture[] = R"(<html><body><p>before<?marker?>after</p></body></html>)";
constexpr char kCdataBoundaryFixture[] = R"(<html><body><p>before<![CDATA[middle]]>after</p></body></html>)";
constexpr char kHiddenCdataFixture[] = R"(<html><body><p>before<rp><![CDATA[hidden]]></rp>after</p></body></html>)";

// Calibre output from Kindle/MOBI sources may carry body text in <div>/<span> with no <p>
// beyond an empty filepos anchor, when the source MOBI was authored that way (it is not
// universal: a Project Gutenberg MOBI converts back to <p> paragraphs).
// Visible offsets below follow the layout parser: every body codepoint counts, including
// formatting whitespace between blocks.
//   0 "\n"   1 "\n"   2 "3"   3 " "   4 "\n"   5-13 "She drove"   14-26 " back to D.C."
//   27 "\n"  28-33 "\u201cWho?\u201d"   34 "\n"
constexpr char kKindleDivSpanFixture[] =
    "<html xmlns=\"http://www.w3.org/1999/xhtml\"><body class=\"calibre\">\n"
    "<p id=\"filepos1\" class=\"calibre1\"></p>\n"
    "<div class=\"calibre8\"><span class=\"calibre9\">3</span></div><div class=\"calibre10\"> </div>\n"
    "<div class=\"calibre12\"><span class=\"calibre6\"><span class=\"bold\">She drove</span> back to "
    "D.C.</span></div>\n"
    "<div class=\"calibre19\"><span class=\"calibre6\">\xE2\x80\x9CWho?\xE2\x80\x9D</span></div>\n"
    "</body></html>";
}  // namespace

TEST(KOReaderXPathResolver, ResolvesExactOffsetWithFullAncestry) {
  const auto epub = epubWith(kNestedFixture);

  EXPECT_EQ(ChapterXPathResolver::findXPathForVisibleTextOffset(epub, 0, 6),
            "/body/DocFragment[1]/body/div[1]/section[1]/p[1]/text()[1].6");
}

TEST(KOReaderXPathResolver, PreservesNestedInlineTextNode) {
  const auto epub = epubWith(kNestedFixture);

  EXPECT_EQ(ChapterXPathResolver::findXPathForVisibleTextOffset(epub, 0, 26),
            "/body/DocFragment[1]/body/div[1]/section[1]/p[2]/text()[2].2");
}

TEST(KOReaderXPathResolver, EmitsDetailedAnchorForOffsetZero) {
  const auto epub = epubWith(kNestedFixture);

  EXPECT_EQ(ChapterXPathResolver::findXPathForVisibleTextOffset(epub, 0, 0),
            "/body/DocFragment[1]/body/div[1]/section[1]/p[1]/text()[1].0");
}

TEST(KOReaderXPathResolver, IgnoresNestedNonVisibleInlineText) {
  const auto epub = epubWith(kNonVisibleInlineFixture);

  EXPECT_EQ(ChapterXPathResolver::findXPathForVisibleTextOffset(epub, 0, 0),
            "/body/DocFragment[1]/body/p[1]/text()[1].0");
}

TEST(KOReaderXPathResolver, ResolvesProgressAfterNestedNonVisibleInlineText) {
  const auto epub = epubWith(kNonVisibleInlineFixture);

  EXPECT_EQ(ChapterXPathResolver::findXPathForProgress(epub, 0, 1.0f), "/body/DocFragment[1]/body/p[1]/text()[1].12");
}

TEST(KOReaderXPathResolver, CountsUtf8CodepointsInsteadOfBytes) {
  const auto epub = epubWith(
      "<?xml version=\"1.0\" encoding=\"UTF-8\"?><html><body><p>A\xC3\xA9\xE4\xB8\xAD"
      "B</p></body></html>");

  EXPECT_EQ(ChapterXPathResolver::findXPathForVisibleTextOffset(epub, 0, 3),
            "/body/DocFragment[1]/body/p[1]/text()[1].3");
}

TEST(KOReaderXPathResolver, SplitsTextNodesAroundComments) {
  const auto epub = epubWith(kCommentBoundaryFixture);

  EXPECT_EQ(ChapterXPathResolver::findXPathForVisibleTextOffset(epub, 0, 6),
            "/body/DocFragment[1]/body/p[1]/text()[2].0");
  EXPECT_TRUE(ChapterXPathResolver::findXPathForVisibleTextOffset(epub, 0, 11).empty());
  EXPECT_EQ(ChapterXPathResolver::findXPathForVisibleTextOffset(epub, 0, 7),
            "/body/DocFragment[1]/body/p[1]/text()[2].1");
}

TEST(KOReaderXPathResolver, SplitsTextNodesAroundProcessingInstructions) {
  const auto epub = epubWith(kProcessingInstructionBoundaryFixture);

  EXPECT_EQ(ChapterXPathResolver::findXPathForVisibleTextOffset(epub, 0, 7),
            "/body/DocFragment[1]/body/p[1]/text()[2].1");
}

TEST(KOReaderXPathResolver, SplitsTextNodesAroundCdata) {
  const auto epub = epubWith(kCdataBoundaryFixture);

  EXPECT_EQ(ChapterXPathResolver::findXPathForVisibleTextOffset(epub, 0, 7),
            "/body/DocFragment[1]/body/p[1]/text()[2].1");
  EXPECT_EQ(ChapterXPathResolver::findXPathForVisibleTextOffset(epub, 0, 13),
            "/body/DocFragment[1]/body/p[1]/text()[3].1");
}

TEST(KOReaderXPathResolver, DoesNotCreateNodesBeforeFirstComment) {
  const auto epub = epubWith(R"(<html><body><p><!--comment-->text</p></body></html>)");

  EXPECT_EQ(ChapterXPathResolver::findXPathForVisibleTextOffset(epub, 0, 0),
            "/body/DocFragment[1]/body/p[1]/text()[1].0");
}

TEST(KOReaderXPathResolver, DoesNotCreateNodesBeforeFirstProcessingInstruction) {
  const auto epub = epubWith(R"(<html><body><p><?marker?>text</p></body></html>)");

  EXPECT_EQ(ChapterXPathResolver::findXPathForVisibleTextOffset(epub, 0, 0),
            "/body/DocFragment[1]/body/p[1]/text()[1].0");
}

TEST(KOReaderXPathResolver, DoesNotCreateNodesBeforeFirstCdata) {
  const auto epub = epubWith(R"(<html><body><p><![CDATA[text]]></p></body></html>)");

  EXPECT_EQ(ChapterXPathResolver::findXPathForVisibleTextOffset(epub, 0, 0),
            "/body/DocFragment[1]/body/p[1]/text()[1].0");
}

TEST(KOReaderXPathResolver, CountsVisibleCdataAndIgnoresHiddenCdata) {
  const auto visible = epubWith(kCdataBoundaryFixture);
  const auto hidden = epubWith(kHiddenCdataFixture);

  EXPECT_EQ(ChapterXPathResolver::findXPathForVisibleTextOffset(visible, 0, 7),
            "/body/DocFragment[1]/body/p[1]/text()[2].1");
  EXPECT_EQ(ChapterXPathResolver::findXPathForVisibleTextOffset(hidden, 0, 7),
            "/body/DocFragment[1]/body/p[1]/text()[2].1");
}

TEST(KOReaderXPathResolver, ReturnsEmptyForUnusableContent) {
  EXPECT_TRUE(ChapterXPathResolver::findXPathForVisibleTextOffset(epubWith(""), 0, 0).empty());
  EXPECT_TRUE(ChapterXPathResolver::findXPathForVisibleTextOffset(epubWith("<html><body><p>broken"), 0, 100).empty());
}

TEST(KOReaderXPathResolver, KeepsParagraphOnlyResolutionUnchanged) {
  const auto epub = epubWith(kNestedFixture);

  EXPECT_EQ(ChapterXPathResolver::findXPathForParagraph(epub, 0, 2),
            "/body/DocFragment[1]/body/div[1]/section[1]/p[2].0");
}

TEST(KOReaderXPathResolver, CountsOnlyParagraphElementsLikeTheLayoutParser) {
  const auto epub = epubWith("<html><body><p>One</p><ul><li>a</li><li><p>Two</p></li></ul><p>Three</p></body></html>");

  EXPECT_EQ(ChapterXPathResolver::findXPathForParagraph(epub, 0, 2), "/body/DocFragment[1]/body/ul[1]/li[2]/p[1].0");
  EXPECT_EQ(ChapterXPathResolver::findXPathForParagraph(epub, 0, 3), "/body/DocFragment[1]/body/p[2].0");
  EXPECT_EQ(ChapterXPathResolver::findXPathForParagraph(epub, 0, 4), "");
}

TEST(KOReaderXPathResolver, ResolvesTextOutsideParagraphElements) {
  const auto epub = epubWith(kKindleDivSpanFixture);

  EXPECT_EQ(ChapterXPathResolver::findXPathForVisibleTextOffset(epub, 0, 2),
            "/body/DocFragment[1]/body/div[1]/span[1]/text()[1].0");
  EXPECT_EQ(ChapterXPathResolver::findXPathForVisibleTextOffset(epub, 0, 5),
            "/body/DocFragment[1]/body/div[3]/span[1]/span[1]/text()[1].0");
  EXPECT_EQ(ChapterXPathResolver::findXPathForVisibleTextOffset(epub, 0, 20),
            "/body/DocFragment[1]/body/div[3]/span[1]/text()[1].6");
  EXPECT_EQ(ChapterXPathResolver::findXPathForVisibleTextOffset(epub, 0, 28),
            "/body/DocFragment[1]/body/div[4]/span[1]/text()[1].0");
  EXPECT_EQ(ChapterXPathResolver::findXPathForVisibleTextOffset(
                epubWith("<html><body><div>not a paragraph or list item</div></body></html>"), 0, 0),
            "/body/DocFragment[1]/body/div[1]/text()[1].0");
}

TEST(KOReaderXPathResolver, ResolvesProgressOutsideParagraphElements) {
  const auto epub = epubWith(kKindleDivSpanFixture);

  // Progress spans the text up to the last non-whitespace codepoint (34), so 1.0 lands at the
  // end of the final text node rather than in the trailing formatting newline.
  EXPECT_EQ(ChapterXPathResolver::findXPathForProgress(epub, 0, 1.0f),
            "/body/DocFragment[1]/body/div[4]/span[1]/text()[1].6");
  // ceil(0.5 * 34) = 17 -> " back to D.C." starts at 14 -> offset 3 within the node.
  EXPECT_EQ(ChapterXPathResolver::findXPathForProgress(epub, 0, 0.5f),
            "/body/DocFragment[1]/body/div[3]/span[1]/text()[1].3");
}

TEST(KOReaderXPathResolver, SkipsWhitespaceOnlyTextWhenResolvingOffsets) {
  const auto epub = epubWith(kKindleDivSpanFixture);

  // Formatting whitespace between blocks is never a usable anchor: resolve to the next text.
  EXPECT_EQ(ChapterXPathResolver::findXPathForVisibleTextOffset(epub, 0, 1),
            "/body/DocFragment[1]/body/div[1]/span[1]/text()[1].0");
  EXPECT_EQ(ChapterXPathResolver::findXPathForVisibleTextOffset(epub, 0, 3),
            "/body/DocFragment[1]/body/div[3]/span[1]/span[1]/text()[1].0");
  EXPECT_EQ(ChapterXPathResolver::findXPathForVisibleTextOffset(epub, 0, 4),
            "/body/DocFragment[1]/body/div[3]/span[1]/span[1]/text()[1].0");
  // Trailing whitespace with no text after it cannot be resolved.
  EXPECT_TRUE(ChapterXPathResolver::findXPathForVisibleTextOffset(epub, 0, 34).empty());
}

TEST(KOReaderXPathResolver, ResolvesTextDirectlyInsideBody) {
  const auto bare = epubWith("<html><body>Hello world</body></html>");
  EXPECT_EQ(ChapterXPathResolver::findXPathForVisibleTextOffset(bare, 0, 6), "/body/DocFragment[1]/body/text()[1].6");

  // "\nHello" is one text run after the <p>: text()[1] at offset 1.
  const auto afterBlock = epubWith("<html><body><p>a</p>\nHello</body></html>");
  EXPECT_EQ(ChapterXPathResolver::findXPathForVisibleTextOffset(afterBlock, 0, 2),
            "/body/DocFragment[1]/body/text()[1].1");
}

TEST(KOReaderXPathResolver, ProgressEndExcludesTrailingWhitespaceInsideRun) {
  const auto epub = epubWith("<html><body><p>Text   </p></body></html>");
  EXPECT_EQ(ChapterXPathResolver::findXPathForProgress(epub, 0, 1.0f), "/body/DocFragment[1]/body/p[1]/text()[1].4");
}

TEST(KOReaderXPathResolver, EstimatesProgressByParagraphWithoutText) {
  std::string body;
  for (int i = 0; i < 10; i++) body += "<p><img src=\"i.jpg\"/></p>";
  const auto epub = epubWith("<html><body>" + body + "</body></html>");

  EXPECT_EQ(ChapterXPathResolver::findXPathForProgress(epub, 0, 0.67f), "/body/DocFragment[1]/body/p[7].0");
  EXPECT_EQ(ChapterXPathResolver::findXPathForProgress(epub, 0, 1.0f), "/body/DocFragment[1]/body/p[10].0");
}

TEST(KOReaderXPathResolver, ResolvesProgressBeforeDataAfterHtml) {
  const auto epub = epubWith("<html><body><p>one</p><p>two</p></body></html>\n<junk>");

  EXPECT_EQ(ChapterXPathResolver::findXPathForProgress(epub, 0, 1.0f), "/body/DocFragment[1]/body/p[2]/text()[1].3");
}

TEST(KOReaderXPathResolver, AcceptsPlainAndIndexedBodiesFromSync) {
  for (const auto* root : {"/body", "/body[1]"}) {
    for (const auto* body : {"/body", "/body[1]"}) {
      auto xpath = std::string(root) + "/DocFragment[2]" + body + "/div[1]/p[3]/text()[1].4";
      normalizeEpubBodies(xpath);
      EXPECT_EQ(xpath, "/body/DocFragment[2]/body/div[1]/p[3]/text()[1].4");
    }
  }
}

TEST(KOReaderXPathResolver, CountsHtmlEntitiesLikeTheLayoutParser) {
  // Offsets: 0 "a", 1 U+00A0, 2 "b", 3-7 "&zzz;" (unknown, kept as text), 8 "c".
  // A DOCTYPE with an external DTD, where Expat always passed these to the default handler.
  const auto epub = epubWith(
      "<!DOCTYPE html PUBLIC \"-//W3C//DTD XHTML 1.1//EN\" \"http://www.w3.org/TR/xhtml11/DTD/xhtml11.dtd\">"
      "<html><body><p>a&nbsp;b&zzz;c</p></body></html>");

  EXPECT_EQ(ChapterXPathResolver::findXPathForVisibleTextOffset(epub, 0, 2),
            "/body/DocFragment[1]/body/p[1]/text()[1].2");
  EXPECT_EQ(ChapterXPathResolver::findXPathForVisibleTextOffset(epub, 0, 8),
            "/body/DocFragment[1]/body/p[1]/text()[1].8");
  EXPECT_EQ(ChapterXPathResolver::findXPathForProgress(epub, 0, 1.0f), "/body/DocFragment[1]/body/p[1]/text()[1].9");
}

TEST(KOReaderXPathResolver, CountsHtmlEntitiesWithoutDoctype) {
  const auto epub = epubWith("<html><body><p>a&nbsp;b&zzz;c</p></body></html>");

  EXPECT_EQ(ChapterXPathResolver::findXPathForVisibleTextOffset(epub, 0, 8),
            "/body/DocFragment[1]/body/p[1]/text()[1].8");
  EXPECT_EQ(ChapterXPathResolver::findXPathForProgress(epub, 0, 1.0f), "/body/DocFragment[1]/body/p[1]/text()[1].9");
}

TEST(KOReaderXPathResolver, TracksUppercaseBodyLikeTheLayoutParser) {
  const auto epub = epubWith("<html><BODY><p>Hello</p></BODY></html>");

  EXPECT_EQ(ChapterXPathResolver::findXPathForVisibleTextOffset(epub, 0, 2),
            "/body/DocFragment[1]/body/p[1]/text()[1].2");
  EXPECT_EQ(ChapterXPathResolver::findXPathForProgress(epub, 0, 1.0f), "/body/DocFragment[1]/body/p[1]/text()[1].5");
}

namespace {
std::optional<XPathTextPosition> locate(const std::shared_ptr<Epub>& epub, const std::string& xpath) {
  return ChapterXPathResolver::findVisibleTextOffsetForXPath(epub, 0, xpath);
}

// Every offset uploaded as an XPath must read back to the text that XPath names.
void expectRoundTrips(const std::string& xhtml) {
  const auto epub = epubWith(xhtml);
  int resolved = 0;
  for (uint32_t offset = 0; offset < 400; ++offset) {
    const auto xpath = ChapterXPathResolver::findXPathForVisibleTextOffset(epub, 0, offset);
    if (xpath.empty()) continue;
    resolved++;
    const auto position = locate(epub, xpath);
    ASSERT_TRUE(position.has_value()) << xpath;
    EXPECT_GE(position->visibleTextOffset, offset) << xpath;
    EXPECT_EQ(ChapterXPathResolver::findXPathForVisibleTextOffset(epub, 0, position->visibleTextOffset), xpath)
        << "offset " << offset << " -> " << position->visibleTextOffset;
  }
  EXPECT_GT(resolved, 0);
}
}  // namespace

TEST(KOReaderXPathLocator, RoundTripsNestedElements) { expectRoundTrips(kNestedFixture); }

TEST(KOReaderXPathLocator, RoundTripsTextOutsideParagraphs) { expectRoundTrips(kKindleDivSpanFixture); }

TEST(KOReaderXPathLocator, RoundTripsAroundHiddenText) {
  expectRoundTrips("<html><head><title>T</title></head><body><p><rp>(</rp>Base<rp>)</rp> after</p></body></html>");
}

TEST(KOReaderXPathLocator, CountsMixedCaseTagsAsSiblings) {
  const std::string xhtml = "<html><body><p>one</p><P>two</P><p>three</p></body></html>";

  EXPECT_EQ(ChapterXPathResolver::findXPathForVisibleTextOffset(epubWith(xhtml), 0, 3),
            "/body/DocFragment[1]/body/p[2]/text()[1].0");
  expectRoundTrips(xhtml);
}

TEST(KOReaderXPathLocator, RoundTripsLists) {
  expectRoundTrips("<html><body><ul><li>one</li><li>two <b>bold</b> end</li></ul><p>tail</p></body></html>");
}

TEST(KOReaderXPathLocator, RoundTripsEntitiesAndLineEndings) {
  expectRoundTrips(
      "<!DOCTYPE html PUBLIC \"-//W3C//DTD XHTML 1.1//EN\" \"http://www.w3.org/TR/xhtml11/DTD/xhtml11.dtd\">"
      "<html><body><p>a&nbsp;b &#233; &amp;\r\nc&zzz;d</p></body></html>");
}

TEST(KOReaderXPathLocator, RoundTripsTextAfterEmptyAnchor) {
  expectRoundTrips("<html><body><p><a id=\"start\"/>Hello <a id=\"mid\"/>world</p></body></html>");
}

TEST(KOReaderXPathLocator, ReportsParagraphListItemAndAnchor) {
  const auto epub = epubWith(
      "<html><body><p>zero</p><ul><li>a</li><li id=\"item2\">bb</li></ul>"
      "<div><p>x <a id=\"fn3\">1</a> y</p></div></body></html>");

  const auto item = locate(epub, "/body/DocFragment[1]/body/ul[1]/li[2]/text()[1].1");
  ASSERT_TRUE(item.has_value());
  EXPECT_EQ(item->visibleTextOffset, 6u);
  EXPECT_EQ(item->paragraphIndex, 1u);
  EXPECT_EQ(item->listItemIndex, 2u);
  EXPECT_EQ(item->anchorId, "item2");

  const auto note = locate(epub, "/body/DocFragment[1]/body/div[1]/p[1]/text()[1].1");
  ASSERT_TRUE(note.has_value());
  EXPECT_EQ(note->visibleTextOffset, 8u);
  EXPECT_EQ(note->paragraphIndex, 2u);
  EXPECT_EQ(note->listItemIndex, 0u);
  EXPECT_EQ(note->anchorId, "fn3");
}

TEST(KOReaderXPathLocator, RetriesWithoutAnOmittedWrapper) {
  const auto epub = epubWith("<html><body><div><p>first</p><p>second</p></div></body></html>");

  const auto position = locate(epub, "/body/DocFragment[1]/body/p[2]/text()[1].3");
  ASSERT_TRUE(position.has_value());
  EXPECT_EQ(position->visibleTextOffset, 8u);
}

TEST(KOReaderXPathLocator, ResolvesBodyTextAndParagraphOnlyXPaths) {
  const auto epub = epubWith("<html><body>lead<p>one</p><p>two</p></body></html>");

  const auto bodyText = locate(epub, "/body/DocFragment[1]/body/text()[1].2");
  ASSERT_TRUE(bodyText.has_value());
  EXPECT_EQ(bodyText->visibleTextOffset, 2u);

  // A step name too long to parse leaves only the paragraph index to go on.
  const auto paragraph = locate(epub, "/body/DocFragment[1]/body/averyveryverylongtag/p[2]/text()[1].1");
  ASSERT_TRUE(paragraph.has_value());
  EXPECT_EQ(paragraph->visibleTextOffset, 8u);
}

TEST(KOReaderXPathLocator, ResolvesElementXPathsWithoutAnOffset) {
  const auto epub =
      epubWith("<html><body><div><p>one</p><p>two</p></div><div><p>three</p><p>four</p></div></body></html>");

  const std::string uploaded = ChapterXPathResolver::findXPathForParagraph(epub, 0, 4);
  EXPECT_EQ(uploaded, "/body/DocFragment[1]/body/div[2]/p[2].0");
  const auto element = locate(epub, "/body/DocFragment[1]/body/div[2]/p[2]");
  ASSERT_TRUE(element.has_value());
  EXPECT_EQ(element->visibleTextOffset, 11u);

  // A lone p[N] counts paragraphs across the chapter.
  const auto paragraph = locate(epub, "/body/DocFragment[1]/body/p[3]");
  ASSERT_TRUE(paragraph.has_value());
  EXPECT_EQ(paragraph->visibleTextOffset, 6u);
}

TEST(KOReaderXPathLocator, RoundTripsParagraphAfterNestedParagraphs) {
  const auto epub =
      epubWith("<html><body><div><p>one</p><p>two</p></div><p>three</p><p><img src=\"i.jpg\"/></p></body></html>");

  const auto position = locate(epub, ChapterXPathResolver::findXPathForParagraph(epub, 0, 4));
  ASSERT_TRUE(position.has_value());
  EXPECT_EQ(position->visibleTextOffset, 11u);
  EXPECT_EQ(position->paragraphIndex, 4u);
}

TEST(KOReaderXPathLocator, IgnoresListItemXPathsWithoutAnOffset) {
  const auto epub = epubWith("<html><body><ul><li>one</li><li>two</li></ul><p>three</p></body></html>");

  EXPECT_FALSE(locate(epub, "/body/DocFragment[1]/body/ul[1]/li[2]").has_value());
  const auto withOffset = locate(epub, "/body/DocFragment[1]/body/ul[1]/li[2].0");
  ASSERT_TRUE(withOffset.has_value());
  EXPECT_EQ(withOffset->visibleTextOffset, 3u);
}

TEST(KOReaderXPathLocator, ResolvesDeeplyNestedElementXPaths) {
  // 20 wrappers fit the step limit; 40 do not and fall back to the paragraph number.
  for (const int depth : {20, 40}) {
    std::string open, close;
    for (int i = 0; i < depth; i++) {
      open += "<div>";
      close += "</div>";
    }
    const auto epub = epubWith("<html><body>" + open + "lead<p>one</p>" + close + "</body></html>");

    const auto position = locate(epub, ChapterXPathResolver::findXPathForParagraph(epub, 0, 1));
    ASSERT_TRUE(position.has_value()) << depth;
    EXPECT_EQ(position->visibleTextOffset, 4u) << depth;
  }
}

TEST(KOReaderXPathLocator, ReturnsNothingForAMissingTarget) {
  const auto epub = epubWith("<html><body><p>only</p></body></html>");

  EXPECT_FALSE(locate(epub, "/body/DocFragment[1]/body/p[3]/text()[1].0").has_value());
  EXPECT_FALSE(locate(epub, "/body/DocFragment[1]/body").has_value());
}

TEST(KOReaderXPathLocator, ParsesXPathMetadata) {
  EXPECT_EQ(ChapterXPathResolver::spineIndexForXPath("/body/DocFragment[8]/body/p[1]/text()[1].0"), 7);
  EXPECT_EQ(ChapterXPathResolver::spineIndexForXPath("/body/p[1]"), -1);
  EXPECT_TRUE(ChapterXPathResolver::isChapterStart("/body/DocFragment[3]/body"));
  EXPECT_FALSE(ChapterXPathResolver::isChapterStart("/body/DocFragment[3]/body/p[2]/text()[1].0"));
  EXPECT_TRUE(ChapterXPathResolver::targetsImage("/body/DocFragment[3]/body/div[1]/img.0"));
  EXPECT_FALSE(ChapterXPathResolver::targetsImage("/body/DocFragment[3]/body/div[1]/text()[1].0"));
}

TEST(KOReaderXPathLocator, RoundTripsAroundCommentsAndCdata) {
  expectRoundTrips("<html><body><p>a<!-- x > y -->b<![CDATA[c > d]]>e<?pi > ?>f</p></body></html>");
}
