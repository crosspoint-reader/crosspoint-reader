#include <expat.h>
#include <gtest/gtest.h>

#include <string>
#include <string_view>
#include <vector>

#include "MarkdownToHtml.h"
#include "Print.h"

namespace {

class StringPrint : public Print {
 public:
  std::string str;
  size_t write(uint8_t b) override {
    str.push_back(static_cast<char>(b));
    return 1;
  }
  size_t write(const uint8_t* buffer, size_t size) override {
    str.append(reinterpret_cast<const char*>(buffer), size);
    return size;
  }
};

// The chapter parser reads this output with expat; anything expat rejects
// would fail the section build on the device.
std::string xmlError(const std::string& doc) {
  XML_Parser p = XML_ParserCreate(nullptr);
  const bool ok = XML_Parse(p, doc.data(), static_cast<int>(doc.size()), XML_TRUE) == XML_STATUS_OK;
  std::string err = ok ? ""
                       : std::string(XML_ErrorString(XML_GetErrorCode(p))) + " at line " +
                             std::to_string(XML_GetCurrentLineNumber(p));
  XML_ParserFree(p);
  return err;
}

std::string fullDoc(std::string_view md, std::string_view folder = "/notes") {
  StringPrint out;
  const auto result = MarkdownToHtml::render(md, "Doc", folder, out);
  EXPECT_TRUE(result.started);
  EXPECT_TRUE(result.written);
  EXPECT_TRUE(result.parsed);
  EXPECT_EQ(xmlError(out.str), "") << out.str;
  return out.str;
}

// Body only, with block-separating newlines removed for compact expectations.
std::string body(std::string_view md, std::string_view folder = "/notes") {
  const std::string doc = fullDoc(md, folder);
  const size_t start = doc.find("<body>\n") + 7;
  const size_t end = doc.rfind("\n</body>");
  std::string b = doc.substr(start, end - start);
  std::string out;
  for (const char c : b) {
    if (c != '\n') out.push_back(c);
  }
  return out;
}

TEST(MarkdownToHtml, DocumentFrame) {
  const std::string doc = fullDoc("x");
  EXPECT_EQ(doc.rfind("<?xml version=\"1.0\" encoding=\"utf-8\"?>\n", 0), 0u);
  EXPECT_NE(doc.find(MarkdownToHtml::CACHE_VERSION_TAG), std::string::npos);
  EXPECT_LT(doc.find(MarkdownToHtml::CACHE_VERSION_TAG), 80u);  // Txt::validateCache reads 80 bytes
  EXPECT_NE(doc.find("<title>Doc</title>"), std::string::npos);
}

TEST(MarkdownToHtml, HeadingsCarryGitHubAnchors) {
  EXPECT_EQ(body("# One\n\ntext\n\n## Getting Started!\n\nSetext\n======"),
            "<h1 id=\"one\">One</h1><p>text</p><h2 id=\"getting-started\">Getting Started!</h2>"
            "<h1 id=\"setext\">Setext</h1>");
  // Repeats get GitHub's suffixes; a heading with no slug falls back to its position.
  EXPECT_EQ(body("# Intro\n# Intro\n# Intro-1\n# !!!"),
            "<h1 id=\"intro\">Intro</h1><h1 id=\"intro-1\">Intro</h1><h1 id=\"intro-1-1\">Intro-1</h1>"
            "<h1 id=\"md-h4\">!!!</h1>");
  EXPECT_EQ(body("## Café — “quoted” `x_y`"), "<h2 id=\"café--quoted-x_y\">Café — “quoted” <code>x_y</code></h2>");
}

TEST(MarkdownToHtml, InPageLinksReachHeadingsAndRawAnchors) {
  const std::string b = body("[Go](#usage)\n\n## Usage\n\n<a name=\"old\"></a>\n\n<span id=\"x\">t</span>");
  EXPECT_NE(b.find("<a href=\"#usage\">Go</a>"), std::string::npos) << b;
  EXPECT_NE(b.find("<h2 id=\"usage\">"), std::string::npos) << b;
  // ChapterHtmlSlimParser ignores ids on <span>, so anchors are put on <a>.
  EXPECT_NE(b.find("<a id=\"old\"></a>"), std::string::npos) << b;
  EXPECT_NE(b.find("<a id=\"x\">t</a>"), std::string::npos) << b;
  EXPECT_EQ(body("<small>s</small> <a href=\"x.md\">f</a>"), "<p><span>s</span> <span>f</span></p>");
}

TEST(MarkdownToHtml, SlugsLowerCaseBeyondAscii) {
  EXPECT_EQ(body("# \xC3\x9C"
                 "ber \xC3\x84rger"),
            "<h1 id=\"\xC3\xBC"
            "ber-\xC3\xA4rger\">\xC3\x9C"
            "ber \xC3\x84rger</h1>");
  EXPECT_EQ(body("# \xCE\xA9\xD0\x96"), "<h1 id=\"\xCF\x89\xD0\xB6\">\xCE\xA9\xD0\x96</h1>");
}

TEST(MarkdownToHtml, SlugsDropCjkAndFullWidthPunctuation) {
  // "Ni hao" with a full-width exclamation mark, and an ideographic full stop.
  EXPECT_EQ(body("# \xE4\xBD\xA0\xE5\xA5\xBD\xEF\xBC\x81"),
            "<h1 id=\"\xE4\xBD\xA0\xE5\xA5\xBD\">\xE4\xBD\xA0\xE5\xA5\xBD\xEF\xBC\x81</h1>");
  EXPECT_EQ(body("# a\xE3\x80\x82"
                 "b"),
            "<h1 id=\"ab\">a\xE3\x80\x82"
            "b</h1>");
  // Capital I with dot above lower-cases to i plus a combining dot, as in JavaScript.
  EXPECT_EQ(body("# \xC4\xB0STANBUL"), "<h1 id=\"i\xCC\x87stanbul\">\xC4\xB0STANBUL</h1>");
}

TEST(MarkdownToHtml, LongHeadingsAreCappedForTitlesAndSlugs) {
  const std::string md = "# " + std::string(50000, 'x');
  std::string title;
  MarkdownToHtml::forEachHeading(
      md, [](void* ctx, const MarkdownToHtml::Heading& h) { *static_cast<std::string*>(ctx) = std::string(h.text); },
      &title);
  EXPECT_EQ(title.size(), 256u);
  // The heading itself is still shown in full.
  EXPECT_NE(fullDoc(md).find(std::string(50000, 'x')), std::string::npos);
}

TEST(MarkdownToHtml, OnlyTheFirst512HeadingsGetAnchors) {
  std::string md;
  for (int i = 0; i < 600; i++) md += "# h\n";
  struct Count {
    int anchored = 0, total = 0;
  } c;
  MarkdownToHtml::forEachHeading(
      md,
      [](void* ctx, const MarkdownToHtml::Heading& h) {
        auto* n = static_cast<Count*>(ctx);
        n->total++;
        if (!h.anchor.empty()) n->anchored++;
      },
      &c);
  EXPECT_EQ(c.total, 600);
  EXPECT_EQ(c.anchored, 512);
  EXPECT_NE(body(md).find("<h1 id=\"h-511\">h</h1><h1>h</h1>"), std::string::npos);
}

TEST(MarkdownToHtml, RawClosesAreIgnoredWhileFlattened) {
  std::string md;
  for (int i = 0; i < 70; i++) md += "<div>";
  md += "\n\npara </div> *x* tail\n\nafter";
  const std::string doc = fullDoc(md);
  // Emphasis opened past the cap must not stay open into later text.
  EXPECT_EQ(doc.find("<em>"), std::string::npos) << doc;
  EXPECT_NE(doc.find("after"), std::string::npos);
}

TEST(MarkdownToHtml, ByteOrderMarkIsSkipped) {
  EXPECT_EQ(body("\xEF\xBB\xBF# Title\n\n- a"), "<h1 id=\"title\">Title</h1><ul><li>a</li></ul>");
}

TEST(MarkdownToHtml, BadEncodingIsRepaired) {
  // Windows-1252 bytes, a stray continuation byte, a truncated sequence, an
  // overlong form and an encoded surrogate all become U+FFFD.
  EXPECT_EQ(body("caf\xE9 \x80 \xE2\x82 \xC0\xAF \xED\xA0\x80 ok \xE2\x82\xAC"),
            "<p>caf\xEF\xBF\xBD \xEF\xBF\xBD \xEF\xBF\xBD\xEF\xBF\xBD \xEF\xBF\xBD\xEF\xBF\xBD "
            "\xEF\xBF\xBD\xEF\xBF\xBD\xEF\xBF\xBD ok \xE2\x82\xAC</p>");
  // XML excludes U+FFFE and U+FFFF, written raw or as references.
  EXPECT_EQ(body("\xEF\xBF\xBE &#xFFFF; &#65534;"), "<p>\xEF\xBF\xBD \xEF\xBF\xBD \xEF\xBF\xBD</p>");
  EXPECT_EQ(body("# caf\xE9"), "<h1 id=\"caf\xEF\xBF\xBD\">caf\xEF\xBF\xBD</h1>");
}

TEST(MarkdownToHtml, ScriptAndStyleBodiesAreHidden) {
  EXPECT_EQ(body("<style>\np { color: red }\n</style>\n\nafter"), "<p>after</p>");
  EXPECT_EQ(body("<script>\nalert(1)\n</script>\n\nafter"), "<p>after</p>");
  // CommonMark runs a <script> block to its closing tag, so one that never
  // closes takes the rest of the document with it, as on GitHub.
  EXPECT_EQ(body("<script>\nx\n\nafter"), "");
  // Inline, the hiding stops with the HTML span.
  EXPECT_EQ(body("a <style>b"), "<p>a b</p>");
}

TEST(MarkdownToHtml, TagsSplitAcrossLinesOfAnHtmlBlock) {
  EXPECT_EQ(body("<div\nalign=\"center\">\n<img\nsrc=\"a.png\">\n</div>"),
            "<div style=\"text-align: center\"><img src=\"/notes/a.png\" alt=\"\"/></div>");
  EXPECT_EQ(body("<div>\n<!-- one\ntwo -->\nshown\n</div>"), "<div>shown</div>");
}

TEST(MarkdownToHtml, DeepNestingIsFlattened) {
  std::string md(5000, '>');
  md += " deep";
  const std::string doc = fullDoc(md);
  EXPECT_NE(doc.find("deep"), std::string::npos);
  std::string html;
  for (int i = 0; i < 5000; i++) html += "<div>";
  fullDoc(html + "\n\nafter");
  std::string list;
  for (int i = 0; i < 300; i++) list += std::string(static_cast<size_t>(i) * 2, ' ') + "- x\n";
  fullDoc(list);
}

TEST(MarkdownToHtml, InlineFormatting) {
  EXPECT_EQ(body("*a* **b** ~~c~~ `d < e`"), "<p><em>a</em> <strong>b</strong> <del>c</del> <code>d &lt; e</code></p>");
}

TEST(MarkdownToHtml, CodeBlockKeepsLinesAndEscapes) {
  EXPECT_EQ(fullDoc("```cpp\nif (a < b && c)\n  x();\n```")
                    .find("<pre><code>if (a &lt; b &amp;&amp; c)\n  x();\n</code></pre>") != std::string::npos,
            true);
}

TEST(MarkdownToHtml, Lists) {
  EXPECT_EQ(body("- a\n- b"), "<ul><li>a</li><li>b</li></ul>");
  EXPECT_EQ(body("3. c\n4. d"), "<ol start=\"3\"><li>c</li><li>d</li></ol>");
  EXPECT_EQ(body("- [ ] todo\n- [x] done"), "<ul><li>[ ] todo</li><li>[x] done</li></ul>");
}

TEST(MarkdownToHtml, Tables) {
  EXPECT_EQ(body("| a | b |\n|:--|--:|\n| 1 | 2 |"),
            "<table><thead><tr><th style=\"text-align: left\">a</th><th style=\"text-align: right\">b</th></tr>"
            "</thead><tbody><tr><td style=\"text-align: left\">1</td><td style=\"text-align: right\">2</td></tr>"
            "</tbody></table>");
}

TEST(MarkdownToHtml, QuotesRulesAndBreaks) {
  EXPECT_EQ(body("> q"), "<blockquote><p>q</p></blockquote>");
  EXPECT_EQ(body("a\n\n---\n\nb"), "<p>a</p><hr/><p>b</p>");
  EXPECT_EQ(body("a  \nb"), "<p>a<br/>b</p>");
}

TEST(MarkdownToHtml, Links) {
  EXPECT_EQ(body("[in](#top) [web](https://example.com/?a=1&b=2) [file](other.md) <https://x.org>"),
            "<p><a href=\"#top\">in</a> <a href=\"https://example.com/?a=1&amp;b=2\">web</a> file "
            "<a href=\"https://x.org\">https://x.org</a></p>");
  EXPECT_EQ(body("www.example.com"), "<p><a href=\"http://www.example.com\">www.example.com</a></p>");
}

TEST(MarkdownToHtml, ReferenceLinks) {
  EXPECT_EQ(body("[a][r]\n\n[r]: https://e.com"), "<p><a href=\"https://e.com\">a</a></p>");
}

TEST(MarkdownToHtml, ImagesResolveAgainstTheFileFolder) {
  EXPECT_EQ(body("![cat](img/cat.png)"), "<p><img src=\"/notes/img/cat.png\" alt=\"cat\"/></p>");
  EXPECT_EQ(body("![up](../pics/a.jpg)"), "<p><img src=\"/notes/../pics/a.jpg\" alt=\"up\"/></p>");
  EXPECT_EQ(body("![abs](/pics/a.jpg)"), "<p><img src=\"/pics/a.jpg\" alt=\"abs\"/></p>");
  EXPECT_EQ(body("![root](a.png)", "/"), "<p><img src=\"/a.png\" alt=\"root\"/></p>");
  EXPECT_EQ(body("![a *b* & c](x.png)"), "<p><img src=\"/notes/x.png\" alt=\"a b &amp; c\"/></p>");
  // Web images cannot be fetched; their description stays.
  EXPECT_EQ(body("![logo](https://e.com/l.png)"), "<p>[logo]</p>");
  EXPECT_EQ(body("[![badge](https://e.com/b.svg)](https://e.com)"), "<p><a href=\"https://e.com\">[badge]</a></p>");
}

TEST(MarkdownToHtml, Footnotes) {
  const std::string b = body("Text[^n].\n\n[^n]: The note.");
  EXPECT_NE(b.find("<sup><a href=\"#fn-1\">1</a></sup>"), std::string::npos) << b;
  EXPECT_NE(b.find("<hr/><ol><li id=\"fn-1\">The note.</li></ol>"), std::string::npos) << b;
}

TEST(MarkdownToHtml, Alerts) {
  EXPECT_EQ(body("> [!WARNING]\n> Careful."), "<blockquote><p><b>Warning</b></p><p>Careful.</p></blockquote>");
}

TEST(MarkdownToHtml, EntitiesDecodeToText) {
  // The output has no DTD: named entities beyond XML's five must not appear.
  EXPECT_EQ(body("&copy; &mdash; &#169; &#x2014; &amp; &bogus; AT&T"),
            "<p>\xC2\xA9 \xE2\x80\x94 \xC2\xA9 \xE2\x80\x94 &amp; &amp;bogus; AT&amp;T</p>");
  EXPECT_EQ(body("`&copy;`"), "<p><code>&amp;copy;</code></p>");
}

TEST(MarkdownToHtml, RawHtmlIsReducedToWellFormedTags) {
  EXPECT_EQ(body("a<br>b"), "<p>a<br/>b</p>");
  EXPECT_EQ(body("<kbd>Ctrl</kbd> <blink>x</blink>"), "<p><code>Ctrl</code> x</p>");
  EXPECT_EQ(body("<b>never closed"), "<p><b>never closed</b></p>");
  EXPECT_EQ(body("stray </b> close"), "<p>stray  close</p>");
  EXPECT_EQ(body("a <!-- hidden --> b"), "<p>a  b</p>");
  // Alone on a line this is an HTML block, so no paragraph wraps it.
  EXPECT_EQ(body("<img src=\"pic.png\" alt=\"P &amp; Q\">"), "<img src=\"/notes/pic.png\" alt=\"P &amp; Q\"/>");
  EXPECT_EQ(body("see <img src=\"pic.png\">"), "<p>see <img src=\"/notes/pic.png\" alt=\"\"/></p>");
  EXPECT_EQ(body("<p align=\"center\">\n<b>Title</b>\n</p>"), "<p style=\"text-align: center\"><b>Title</b></p>");
  EXPECT_EQ(body("x < y and a <b"), "<p>x &lt; y and a &lt;b</p>");
  EXPECT_EQ(body("<a href=\"https://e.com\">w</a> <a href=\"x.md\">f</a>"),
            "<p><a href=\"https://e.com\">w</a> <span>f</span></p>");
}

TEST(MarkdownToHtml, RawHtmlBlocksAroundMarkdown) {
  EXPECT_EQ(body("<details>\n<summary>More</summary>\n\nHidden **text**.\n\n</details>"),
            "<div><p>More</p><p>Hidden <strong>text</strong>.</p></div>");
  // An element opened in one block and never closed ends with the document.
  EXPECT_EQ(body("<div>\n\npara\n"), "<div><p>para</p></div>");
}

TEST(MarkdownToHtml, ControlCharactersBecomeSpaces) {
  EXPECT_EQ(body(std::string_view("a\x01"
                                  "b\0c",
                                  5)),
            "<p>a b\xEF\xBF\xBD"
            "c</p>");
}

TEST(MarkdownToHtml, TitleIsEscaped) {
  StringPrint out;
  MarkdownToHtml::render("x", "R&D <notes>", "/", out);
  EXPECT_NE(out.str.find("<title>R&amp;D &lt;notes&gt;</title>"), std::string::npos);
  EXPECT_EQ(xmlError(out.str), "");
}

TEST(MarkdownToHtml, HeadingScanMatchesRenderedAnchors) {
  struct Seen {
    std::vector<std::string> lines;
  } seen;
  const char* md = "## Intro &amp; *setup*\n\ntext\n\n### Step `one`\n\n# Last";
  ASSERT_TRUE(MarkdownToHtml::forEachHeading(
      md,
      [](void* ctx, const MarkdownToHtml::Heading& h) {
        static_cast<Seen*>(ctx)->lines.push_back(std::to_string(h.level) + "|" + std::string(h.text) + "|" +
                                                 std::string(h.anchor));
      },
      &seen));
  EXPECT_EQ(seen.lines,
            (std::vector<std::string>{"2|Intro & setup|intro--setup", "3|Step one|step-one", "1|Last|last"}));
  const std::string b = body(md);
  EXPECT_NE(b.find("<h2 id=\"intro--setup\">"), std::string::npos);
  EXPECT_NE(b.find("<h3 id=\"step-one\">"), std::string::npos);
  EXPECT_NE(b.find("<h1 id=\"last\">"), std::string::npos);
}

TEST(MarkdownToHtml, HostileInputsStayWellFormed) {
  const char* cases[] = {
      "<div><p><b><i>",
      "</div></p></b>",
      "<table><tr><td>x",
      "- a\n  <b>\n- c</b>",
      "> <b>q\n\nafter",
      "<a href=\"#x\"><a href=\"#y\">",
      "<img src=\"\">",
      "<img src='a\"b.png' alt='<x>'>",
      "<p onclick=\"evil()\">x</p>",
      "<script>alert(1)</script>",
      "<style>p{}</style>text",
      "<!-- unterminated",
      "<![CDATA[ x ]]>",
      "<?php echo 1; ?>",
      "<x-tag a=b>c</x-tag>",
      "<b\nclass=\"y\">split tag</b>",
      "| a |\n|---|\n| <b> |",
      "[^missing]",
      "[^a]: def only",
      "***bold italic*** ~~**mix**~~",
      "``` \n<unclosed fence",
      "&#0; &#xD800; &#1114112;",
      "<a href=\"javascript:alert(1)\">j</a>",
      "<h1>raw <h2>nested</h1>",
      "# <img src=x.png>",
  };
  for (const char* md : cases) {
    SCOPED_TRACE(md);
    fullDoc(md);
  }
}

}  // namespace
