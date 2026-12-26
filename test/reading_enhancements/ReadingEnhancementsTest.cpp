#include <Epub.h>
#include <Epub/EpubSearch.h>
#include <gtest/gtest.h>

#include <string>
#include <vector>

namespace {

bool isValidUtf8(const std::string& s) {
  size_t i = 0;
  while (i < s.size()) {
    const uint8_t b = static_cast<uint8_t>(s[i]);
    size_t len = 0;
    if ((b & 0x80) == 0) {
      len = 1;
    } else if ((b & 0xE0) == 0xC0) {
      len = 2;
    } else if ((b & 0xF0) == 0xE0) {
      len = 3;
    } else if ((b & 0xF8) == 0xF0) {
      len = 4;
    } else {
      return false;
    }
    if (i + len > s.size()) return false;
    for (size_t k = 1; k < len; ++k) {
      if ((static_cast<uint8_t>(s[i + k]) & 0xC0) != 0x80) return false;
    }
    i += len;
  }
  return true;
}

}  // namespace

TEST(InBookSearchTest, StripsTagsAndMatchesText) {
  const std::string html = "<p>The quick <b>brown</b> fox jumps over the lazy dog.</p>";
  std::vector<EpubSearchResult> matches;
  ASSERT_TRUE(EpubSearch::searchHtml(html, "brown", 0, matches));

  ASSERT_EQ(matches.size(), 1u);
  EXPECT_EQ(matches[0].match, "brown");
  EXPECT_EQ(matches[0].visibleTextOffset, 10u);
  EXPECT_EQ(matches[0].preContext, "The quick ");
  EXPECT_EQ(matches[0].postContext, " fox jumps over the lazy");
}

TEST(InBookSearchTest, CaseInsensitiveSearch) {
  const std::string html = "<h1>CHAPTER ONE</h1><p>Captain Nemo looked out the window.</p>";

  std::vector<EpubSearchResult> matches;
  ASSERT_TRUE(EpubSearch::searchHtml(html, "nemo", 0, matches));
  ASSERT_EQ(matches.size(), 1u);
  EXPECT_EQ(matches[0].match, "Nemo");

  std::vector<EpubSearchResult> matches2;
  ASSERT_TRUE(EpubSearch::searchHtml(html, "CAPTAIN", 0, matches2));
  ASSERT_EQ(matches2.size(), 1u);
  EXPECT_EQ(matches2[0].match, "Captain");
}

TEST(InBookSearchTest, DoesNotMatchInsideHtmlTags) {
  const std::string html = "<div class=\"important-class\" id=\"chapter_box\">Normal text here.</div>";

  std::vector<EpubSearchResult> matches;
  EXPECT_FALSE(EpubSearch::searchHtml(html, "important", 0, matches));
  EXPECT_EQ(matches.size(), 0u);

  std::vector<EpubSearchResult> matches2;
  ASSERT_TRUE(EpubSearch::searchHtml(html, "Normal", 0, matches2));
  EXPECT_EQ(matches2.size(), 1u);
}

TEST(InBookSearchTest, MatchesConsecutiveOccurrencesInsideTrailingContext) {
  const std::string html = "<p>cat dog cat.</p>";
  std::vector<EpubSearchResult> matches;
  ASSERT_TRUE(EpubSearch::searchHtml(html, "cat", 0, matches));
  ASSERT_EQ(matches.size(), 2u);
  EXPECT_EQ(matches[0].visibleTextOffset, 0u);
  EXPECT_EQ(matches[1].visibleTextOffset, 8u);
}

TEST(InBookSearchTest, SkipsHeadStyleAndDecodesEntitiesForVisibleOffset) {
  const std::string html =
      "<html><head><meta charset=\"utf-8\"><metadata><dc:title>Hidden margin</dc:title></metadata>"
      "<title>Hidden margin</title><style>p { margin: 0; }</style></head>\r\n"
      "<body><p>Wait&mdash;stop&#x21;<rp><span>(margin)</span></rp> Now margin here.</p></body></html>";

  std::vector<EpubSearchResult> matches;
  ASSERT_TRUE(EpubSearch::searchHtml(html, "margin", 2, matches));
  ASSERT_EQ(matches.size(), 1u);
  // "Wait" (4) + "—" (1) + "stop" (4) + "!" (1) + " Now " (5) = 15 codepoints before "margin"
  EXPECT_EQ(matches[0].visibleTextOffset, 15u);
  EXPECT_EQ(matches[0].preContext, "Wait—stop! Now ");
}

TEST(InBookSearchTest, MatchesOverlappingPrefixAndPreservesUtf8Boundaries) {
  const std::string html = "<p>Mississippi river</p>";
  std::vector<EpubSearchResult> matches;
  ASSERT_TRUE(EpubSearch::searchHtml(html, "issip", 0, matches));
  ASSERT_EQ(matches.size(), 1u);
  EXPECT_EQ(matches[0].visibleTextOffset, 4u);

  // Multi-byte UTF-8 characters (3-byte em-dashes) straddling the 24-byte leading/trailing context edges
  const std::string utf8Html = "<p>———————alpha———————</p>";
  std::vector<EpubSearchResult> utf8Matches;
  ASSERT_TRUE(EpubSearch::searchHtml(utf8Html, "alpha", 0, utf8Matches));
  ASSERT_EQ(utf8Matches.size(), 1u);
  EXPECT_EQ(utf8Matches[0].visibleTextOffset, 7u);
  EXPECT_TRUE(isValidUtf8(utf8Matches[0].preContext));
  EXPECT_TRUE(isValidUtf8(utf8Matches[0].postContext));

  // Respects maxResults even when a (maxResults + 1)-th match occurs inside trailing context
  const std::string manyHtml = "<p>cat cat cat.</p>";
  std::vector<EpubSearchResult> cappedMatches;
  ASSERT_TRUE(EpubSearch::searchHtml(manyHtml, "cat", 0, cappedMatches, 2));
  EXPECT_EQ(cappedMatches.size(), 2u);
}

TEST(InBookSearchTest, ExpandsOutwardNearestFirstFromCurrentChapterAndOffset) {
  const Epub epub(
      {
          "<p>ch0 alpha.</p>",
          "<p>ch1 alpha.</p>",
          "<p>before alpha. at-page alpha. after alpha.</p>",
          "<p>ch3 alpha.</p>",
          "<p>ch4 alpha.</p>",
      },
      {"Chapter 0", "Chapter 1", "Chapter 2", "Chapter 3", ""});

  // Start in spine 2 at visible offset 14 ("at-page alpha. after alpha."):
  // Order (nearest-first outward):
  // 1) spine 2 offset >= 14 ("at-page alpha", "after alpha")
  // 2) spine 2 offset < 14 ("before alpha")
  // 3) spine 3 (+1)
  // 4) spine 1 (-1)
  // 5) spine 4 (+2, fallback title "Section 5")
  // 6) spine 0 (-2)
  EpubSearchOutput out;
  ASSERT_TRUE(EpubSearch::search(epub, "alpha", out, /*startSpineIndex=*/2, /*startVisibleTextOffset=*/14));
  EXPECT_FALSE(out.truncated);
  ASSERT_EQ(out.results.size(), 7u);

  EXPECT_EQ(out.results[0].spineIndex, 2);
  EXPECT_EQ(out.results[0].visibleTextOffset, 22u);
  EXPECT_EQ(out.chapterTitles[out.results[0].chapterTitleIndex], "Chapter 2");

  EXPECT_EQ(out.results[1].spineIndex, 2);
  EXPECT_EQ(out.results[1].visibleTextOffset, 35u);
  EXPECT_EQ(out.chapterTitles[out.results[1].chapterTitleIndex], "Chapter 2");

  EXPECT_EQ(out.results[2].spineIndex, 2);
  EXPECT_EQ(out.results[2].visibleTextOffset, 7u);
  EXPECT_EQ(out.chapterTitles[out.results[2].chapterTitleIndex], "Chapter 2");

  EXPECT_EQ(out.results[3].spineIndex, 3);
  EXPECT_EQ(out.results[3].visibleTextOffset, 4u);
  EXPECT_EQ(out.chapterTitles[out.results[3].chapterTitleIndex], "Chapter 3");

  EXPECT_EQ(out.results[4].spineIndex, 1);
  EXPECT_EQ(out.results[4].visibleTextOffset, 4u);
  EXPECT_EQ(out.chapterTitles[out.results[4].chapterTitleIndex], "Chapter 1");

  EXPECT_EQ(out.results[5].spineIndex, 4);
  EXPECT_EQ(out.results[5].visibleTextOffset, 4u);
  EXPECT_EQ(out.chapterTitles[out.results[5].chapterTitleIndex], "Section 5");

  EXPECT_EQ(out.results[6].spineIndex, 0);
  EXPECT_EQ(out.results[6].visibleTextOffset, 4u);
  EXPECT_EQ(out.chapterTitles[out.results[6].chapterTitleIndex], "Chapter 0");

  // Deduplicated chapter titles: "Chapter 2", "Chapter 3", "Chapter 1", "Section 5", "Chapter 0"
  EXPECT_EQ(out.chapterTitles.size(), 5u);
}

TEST(InBookSearchTest, HighOccurrenceWordPrioritizesCurrentChapterAndReportsTruncation) {
  std::string ch0 = "<p>";
  for (int i = 0; i < 40; ++i) ch0 += "word ";
  ch0 += "</p>";

  const Epub epub(
      {
          ch0,
          "<p>prev word.</p>",
          "<p>early word. target word here.</p>",
          "<p>next chapter word.</p>",
      },
      {"Prologue", "Chapter 19", "Chapter 20", "Chapter 21"});

  // Even when Prologue has 40 occurrences and maxResults is 4, searching from Chapter 20
  // at offset 12 surfaces Chapter 20 (forward, then earlier), Chapter 21 (+1), and Chapter 19 (-1)
  // before ever reaching Prologue.
  EpubSearchOutput out;
  ASSERT_TRUE(EpubSearch::search(epub, "word", out, /*startSpineIndex=*/2, /*startVisibleTextOffset=*/12,
                                 /*maxResults=*/4));
  EXPECT_TRUE(out.truncated);
  ASSERT_EQ(out.results.size(), 4u);
  EXPECT_EQ(out.results[0].spineIndex, 2);
  EXPECT_EQ(out.results[0].visibleTextOffset, 19u);
  EXPECT_EQ(out.results[1].spineIndex, 2);
  EXPECT_EQ(out.results[1].visibleTextOffset, 6u);
  EXPECT_EQ(out.results[2].spineIndex, 3);
  EXPECT_EQ(out.results[3].spineIndex, 1);

  // When a single chapter contains fewer matches than maxResults (or exact matches at EOF),
  // truncated is false; when a single chapter stops mid-stream after hitting maxResults, truncated is true.
  const Epub exactEpub({"<p>rare one. rare two</p>"}, {"Only Chapter"});
  EpubSearchOutput exactOut;
  ASSERT_TRUE(EpubSearch::search(exactEpub, "rare", exactOut, 0, 0, /*maxResults=*/2));
  ASSERT_EQ(exactOut.results.size(), 2u);
  EXPECT_FALSE(exactOut.truncated);

  const Epub midStreamStopEpub({"<p>rare one. rare two. much more chapter text following.</p>"}, {"Only Chapter"});
  EpubSearchOutput midStopOut;
  ASSERT_TRUE(EpubSearch::search(midStreamStopEpub, "rare", midStopOut, 0, 0, /*maxResults=*/2));
  ASSERT_EQ(midStopOut.results.size(), 2u);
  EXPECT_TRUE(midStopOut.truncated);

  // Match #maxResults+1 completing on the exact last byte while match #maxResults is still collectingTrailing.
  const Epub exactBoundaryOverflowEpub({"cat cat cat"}, {"Only Chapter"});
  EpubSearchOutput boundaryOut;
  ASSERT_TRUE(EpubSearch::search(exactBoundaryOverflowEpub, "cat", boundaryOut, 0, 0, /*maxResults=*/2));
  ASSERT_EQ(boundaryOut.results.size(), 2u);
  EXPECT_TRUE(boundaryOut.truncated);
}

TEST(InBookSearchTest, NormalizesNonBreakingSpaceAndPreservesOtherC2Utf8) {
  // Entities &nbsp; and &#160; plus raw UTF-8 \xC2\xA0 match ASCII spaces while keeping offset parity.
  // Guillemets \xC2\xAB / \xC2\xBB (other 0xC2-lead characters) must remain intact.
  const std::string html = "<p>&laquo;&nbsp;Mr.&#160;Nemo\xC2\xA0here&nbsp;&raquo;</p>";
  std::vector<EpubSearchResult> matches;
  ASSERT_TRUE(EpubSearch::searchHtml(html, "mr. nemo here", 0, matches));
  ASSERT_EQ(matches.size(), 1u);
  // "«" (1) + " " (1) = 2 codepoints before "Mr."
  EXPECT_EQ(matches[0].visibleTextOffset, 2u);
  EXPECT_EQ(matches[0].preContext, "« ");
  EXPECT_EQ(matches[0].match, "Mr. Nemo here");
  EXPECT_EQ(matches[0].postContext, " »");
  EXPECT_TRUE(isValidUtf8(matches[0].preContext));
  EXPECT_TRUE(isValidUtf8(matches[0].postContext));

  // Query containing NBSP matches normal ASCII spaces symmetrically.
  std::vector<EpubSearchResult> nbspQueryMatches;
  ASSERT_TRUE(EpubSearch::searchHtml("<p>hello world</p>", "hello\xC2\xA0world", 0, nbspQueryMatches));
  ASSERT_EQ(nbspQueryMatches.size(), 1u);
  EXPECT_EQ(nbspQueryMatches[0].visibleTextOffset, 0u);
  EXPECT_EQ(nbspQueryMatches[0].match, "hello world");

  // Search directly for guillemets preserved after 0xC2 buffering.
  std::vector<EpubSearchResult> guillemetMatches;
  ASSERT_TRUE(EpubSearch::searchHtml(html, "« mr.", 0, guillemetMatches));
  ASSERT_EQ(guillemetMatches.size(), 1u);
  EXPECT_EQ(guillemetMatches[0].visibleTextOffset, 0u);

  // Malformed consecutive 0xC2 bytes followed by 0xA0 still re-arm NBSP normalization.
  std::vector<EpubSearchResult> doubleC2Matches;
  ASSERT_TRUE(EpubSearch::searchHtml("<p>\xC2\xC2\xA0word</p>", " word", 0, doubleC2Matches));
  ASSERT_EQ(doubleC2Matches.size(), 1u);
  EXPECT_EQ(doubleC2Matches[0].visibleTextOffset, 1u);
}
