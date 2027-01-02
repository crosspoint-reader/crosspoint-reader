#include <gtest/gtest.h>

#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <string>
#include <vector>

#include "CssParser.h"
#include "test/ScopedTempDir.h"

namespace fs = std::filesystem;

namespace {

constexpr size_t kMaxRules = 1500;
constexpr size_t kMaxUniqueStyles = 256;
constexpr size_t kCacheHeaderBytes = sizeof(uint8_t) * 2 + sizeof(uint16_t);
constexpr size_t kStyleEnumPrefixBytes = 5;
constexpr size_t kStyleLengthFieldCount = 12;
constexpr size_t kStyleLengthBytes = sizeof(decltype(CssLength::value)) + sizeof(uint8_t);

class CssParserTest : public ::testing::Test {
 protected:
  void SetUp() override { Storage.clearFailures(); }
  void TearDown() override { Storage.clearFailures(); }

  std::string cachePath() const { return directory_.path().string(); }
  fs::path cacheFile() const { return directory_.path() / "css_rules.cache"; }
  fs::path cacheTempFile() const { return directory_.path() / "css_rules.cache.tmp"; }
  fs::path cacheBackupFile() const { return directory_.path() / "css_rules.cache.bak"; }

  std::vector<uint8_t> readCache() const {
    std::ifstream input(cacheFile(), std::ios::binary);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
  }

  void writeCache(const std::vector<uint8_t>& bytes) const {
    std::ofstream output(cacheFile(), std::ios::binary | std::ios::trunc);
    output.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
  }

  CssParser::ParseResult loadCss(CssParser& parser, const std::string& css, std::string_view baseDir = {}) const {
    const fs::path sourcePath = directory_.path() / "input.css";
    std::ofstream output(sourcePath, std::ios::binary);
    output.write(css.data(), static_cast<std::streamsize>(css.size()));
    output.close();

    HalFile source;
    EXPECT_TRUE(HalStorage::getInstance().openFileForRead("TST", sourcePath.string(), source));
    return parser.loadFromStream(source, baseDir);
  }

  ScopedTempDir directory_;
};

TEST_F(CssParserTest, ResolvesCaseInsensitiveCascadeAndRepeatedSelectors) {
  CssParser parser(cachePath());
  ASSERT_EQ(loadCss(parser,
                    "P { text-align: center; }\n"
                    ".Note { font-weight: bold; text-align: right; }\n"
                    "p.note { font-style: italic; text-align: justify; }\n"
                    ".note { margin-top: 2em; }\n"),
            CssParser::ParseResult::Complete);

  EXPECT_EQ(parser.ruleCount(), 4u);
  const CssStyle style = parser.resolveStyle("p", "NOTE");
  EXPECT_EQ(style.textAlign, CssTextAlign::Justify);
  EXPECT_EQ(style.fontWeight, CssFontWeight::Bold);
  EXPECT_EQ(style.fontStyle, CssFontStyle::Italic);
  ASSERT_TRUE(style.hasMarginTop());
  EXPECT_FLOAT_EQ(style.marginTop.value, 2.0f);
  EXPECT_EQ(style.marginTop.unit, CssUnit::Em);
}

TEST_F(CssParserTest, DeduplicatedStylesReachTheBoundedRuleCap) {
  CssParser parser(cachePath());
  std::string css;
  for (size_t i = 0; i < kMaxRules + 20; ++i) {
    css += ".class-" + std::to_string(i) + " { font-weight: bold; text-indent: 1.5em; }\n";
  }

  EXPECT_EQ(loadCss(parser, css), CssParser::ParseResult::Partial);
  EXPECT_EQ(parser.ruleCount(), kMaxRules);
  EXPECT_EQ(parser.resolveStyle("div", "class-1499").fontWeight, CssFontWeight::Bold);
  EXPECT_FALSE(parser.resolveStyle("div", "class-1500").hasFontWeight());
}

TEST_F(CssParserTest, CascadeUpdatesContinueAfterRuleCap) {
  CssParser parser(cachePath());
  std::string css;
  for (size_t i = 0; i < kMaxRules + 20; ++i) {
    css += ".class-" + std::to_string(i) + " { font-weight: bold; }\n";
  }
  css += ".class-1499 { font-style: italic; }\n";

  EXPECT_EQ(loadCss(parser, css), CssParser::ParseResult::Partial);
  EXPECT_EQ(parser.ruleCount(), kMaxRules);
  const CssStyle style = parser.resolveStyle("div", "class-1499");
  EXPECT_EQ(style.fontWeight, CssFontWeight::Bold);
  EXPECT_EQ(style.fontStyle, CssFontStyle::Italic);
}

TEST_F(CssParserTest, UniqueStyleCapStopsWithoutCorruptingAcceptedRules) {
  CssParser parser(cachePath());
  std::string css;
  for (size_t i = 0; i < kMaxUniqueStyles + 20; ++i) {
    css += ".unique-" + std::to_string(i) + " { text-indent: " + std::to_string(i + 1) + "px; }\n";
  }

  EXPECT_EQ(loadCss(parser, css), CssParser::ParseResult::Partial);
  EXPECT_EQ(parser.ruleCount(), kMaxUniqueStyles);
  EXPECT_FLOAT_EQ(parser.resolveStyle("p", "unique-255").textIndent.value, 256.0f);
  EXPECT_FALSE(parser.resolveStyle("p", "unique-256").hasTextIndent());
}

TEST_F(CssParserTest, RepeatedOverridesReuseAnUnsharedStyleSlot) {
  CssParser parser(cachePath());
  std::string css;
  for (size_t i = 0; i < kMaxUniqueStyles + 20; ++i) {
    css += ".same { text-indent: " + std::to_string(i + 1) + "px; }\n";
  }

  EXPECT_EQ(loadCss(parser, css), CssParser::ParseResult::Complete);
  EXPECT_EQ(parser.ruleCount(), 1u);
  EXPECT_FLOAT_EQ(parser.resolveStyle("p", "same").textIndent.value, static_cast<float>(kMaxUniqueStyles + 20));
}

TEST_F(CssParserTest, OversizedSelectorGroupMarksParsePartialAndSkipsRule) {
  CssParser parser(cachePath());
  const std::string css = "." + std::string(1100, 'a') +
                          " { font-weight: bold; }\n"
                          ".valid { font-style: italic; }\n";

  EXPECT_EQ(loadCss(parser, css), CssParser::ParseResult::Partial);
  EXPECT_EQ(parser.ruleCount(), 1u);
  EXPECT_EQ(parser.resolveStyle("span", "valid").fontStyle, CssFontStyle::Italic);
}

TEST_F(CssParserTest, OversizedDeclarationMarksParsePartialAndKeepsFollowingDeclarations) {
  CssParser parser(cachePath());
  const std::string css = ".long { font-weight: " + std::string(1100, 'x') + "; font-style: italic; }\n";

  EXPECT_EQ(loadCss(parser, css), CssParser::ParseResult::Partial);
  EXPECT_EQ(parser.ruleCount(), 1u);
  const CssStyle style = parser.resolveStyle("span", "long");
  EXPECT_FALSE(style.hasFontWeight());
  EXPECT_EQ(style.fontStyle, CssFontStyle::Italic);
}

TEST_F(CssParserTest, IncompleteInputMarksParsePartial) {
  for (const char* css : {".a { font-weight: bold;", "@media screen {", "/* unfinished", ".unfinished"}) {
    CssParser parser(cachePath());
    EXPECT_EQ(loadCss(parser, css), CssParser::ParseResult::Partial) << css;
  }
}

TEST_F(CssParserTest, CanonicalCacheRoundTripPreservesStyles) {
  CssParser writer(cachePath());
  ASSERT_EQ(loadCss(writer,
                    "p { text-align: justify; margin-top: 2em; }\n"
                    ".bold { font-weight: bolder; }\n"
                    ".hidden { display: none; }\n"),
            CssParser::ParseResult::Complete);
  ASSERT_TRUE(writer.saveToCache(true));
  EXPECT_EQ(writer.inspectCache(), CssParser::CacheStatus::Complete);

  CssParser reader(cachePath());
  ASSERT_EQ(reader.loadFromCache(), CssParser::CacheLoadResult::Complete);
  EXPECT_EQ(reader.ruleCount(), writer.ruleCount());
  EXPECT_EQ(reader.resolveStyle("span", "bold").fontWeight, CssFontWeight::Bold);
  EXPECT_EQ(reader.resolveStyle("div", "hidden").display, CssDisplay::None);
  const CssStyle paragraph = reader.resolveStyle("p", "");
  EXPECT_EQ(paragraph.textAlign, CssTextAlign::Justify);
  EXPECT_FLOAT_EQ(paragraph.marginTop.value, 2.0f);
}

TEST_F(CssParserTest, DefinedFlagsKeepCacheBitsAndCascade) {
  struct FlagCase {
    uint8_t bit;
    std::string css;
    std::string overridden;
  };
  const std::vector<FlagCase> cases = {
      {0, "text-align:center;", "text-align:right;"},
      {1, "font-style:italic;", "font-style:inherit;"},
      {2, "font-weight:bold;", "font-weight:inherit;"},
      {3, "text-decoration:underline;", "text-decoration:line-through;"},
      {4, "text-indent:1em;", "text-indent:2px;"},
      {5, "margin-top:1em;", "margin-top:2px;"},
      {6, "margin-bottom:1em;", "margin-bottom:2px;"},
      {7, "margin-left:1em;", "margin-left:2px;"},
      {8, "margin-right:1em;", "margin-right:2px;"},
      {9, "padding-top:1em;", "padding-top:2px;"},
      {10, "padding-bottom:1em;", "padding-bottom:2px;"},
      {11, "padding-left:1em;", "padding-left:2px;"},
      {12, "padding-right:1em;", "padding-right:2px;"},
      {13, "height:1em;", "height:2px;"},
      {14, "width:1em;", "width:2px;"},
      {15, "display:none;", "display:block;"},
      {16, "direction:rtl;", "direction:ltr;"},
      {17, "vertical-align:super;", "vertical-align:sub;"},
      {18, "list-style-type:none;", "list-style-type:disc;"},
      {19, "font-size:2em;", "font-size:3em;"},
      {20, "font-variant:small-caps;", "font-variant:normal;"},
      {21, "page-break-before:always;", "page-break-before:auto;"},
      {22, "page-break-after:always;", "page-break-after:auto;"},
      {23, "border-top:1px solid;", "border-top:2px dashed;"},
      {24, "border-right:1px solid;", "border-right:2px dashed;"},
      {25, "border-bottom:1px solid;", "border-bottom:2px dashed;"},
      {26, "border-left:1px solid;", "border-left:2px dashed;"},
      {27, "background-color:silver;", "background-color:white;"},
      {28, "float:left;", "float:none;"},
      {29, "initial-letter:2;", "initial-letter:3;"},
      {30, "white-space:pre;", "white-space:normal;"},
      {31, "font-family:first;", "font-family:second;"},
  };

  const auto cacheOf = [this](const std::string& css) {
    CssParser parser(cachePath());
    EXPECT_EQ(loadCss(parser, css), CssParser::ParseResult::Complete);
    EXPECT_TRUE(parser.saveToCache(true));
    return readCache();
  };
  const auto check = [&](const std::string& css, const std::string& overridden, const uint32_t expectedBits) {
    SCOPED_TRACE(css);
    const auto cache = cacheOf(".a{" + css + "}");
    uint32_t bits = 0;
    ASSERT_GT(cache.size(), sizeof(bits) + sizeof(CssStyle::fontFamily));
    memcpy(&bits, cache.data() + cache.size() - sizeof(CssStyle::fontFamily) - sizeof(bits), sizeof(bits));
    EXPECT_EQ(bits, expectedBits);

    // Adjacent rules with the same selector merge, so the later value must win.
    EXPECT_NE(cacheOf(".a{" + overridden + "}"), cache);
    EXPECT_EQ(cacheOf(".a{" + overridden + "}.a{" + css + "}"), cache);

    writeCache(cache);
    CssParser reader(cachePath());
    ASSERT_EQ(reader.loadFromCache(), CssParser::CacheLoadResult::Complete);
    fs::remove(cacheFile());
    ASSERT_TRUE(reader.saveToCache(true));
    EXPECT_EQ(readCache(), cache);
  };

  std::string allCss;
  std::string allOverridden;
  uint32_t allBits = 0;
  for (const FlagCase& flag : cases) {
    check(flag.css, flag.overridden, 1u << flag.bit);
    allCss += flag.css;
    allOverridden += flag.overridden;
    allBits |= 1u << flag.bit;
  }
  EXPECT_EQ(allBits, 0xffffffffu);
  check(allCss, allOverridden, allBits);
}

TEST_F(CssParserTest, FontInheritanceSurvivesCascadeAndCacheRoundTrip) {
  CssParser writer(cachePath());
  ASSERT_EQ(loadCss(writer,
                    "p { font-weight:bold; font-style:italic; }"
                    "#inherited { font-weight:inherit; font-style:INHERIT; }"
                    ".inherited { font-weight:normal; font-style:normal; }"
                    ".last { font-weight:bold; font-weight:inherit; font-style:italic; font-style:inherit; }"
                    ".normal { font-weight:inherit; font-weight:normal; font-style:inherit; font-style:normal; }"),
            CssParser::ParseResult::Complete);
  ASSERT_TRUE(writer.saveToCache(true));
  CssParser reader(cachePath());
  ASSERT_EQ(reader.loadFromCache(), CssParser::CacheLoadResult::Complete);
  for (const auto* parser : {&writer, &reader}) {
    for (const auto style : {parser->resolveStyle("p", "inherited", "inherited"), parser->resolveStyle("p", "last")}) {
      EXPECT_TRUE(style.hasFontStyle());
      EXPECT_TRUE(style.hasFontWeight());
      EXPECT_EQ(style.fontStyle, CssFontStyle::Inherit);
      EXPECT_EQ(style.fontWeight, CssFontWeight::Inherit);
    }
    const auto normal = parser->resolveStyle("p", "normal");
    EXPECT_EQ(normal.fontStyle, CssFontStyle::Normal);
    EXPECT_EQ(normal.fontWeight, CssFontWeight::Normal);
  }
  const auto inlineStyle = CssParser::parseInlineStyle("font-weight:bold;font-weight:inherit;font-style:inherit");
  EXPECT_EQ(inlineStyle.fontWeight, CssFontWeight::Inherit);
  EXPECT_EQ(inlineStyle.fontStyle, CssFontStyle::Inherit);
}

TEST_F(CssParserTest, FontInheritanceCacheRejectsOldVersion) {
  CssParser writer(cachePath());
  ASSERT_EQ(loadCss(writer, "p{font-weight:inherit;font-style:inherit}"), CssParser::ParseResult::Complete);
  for (const bool complete : {false, true}) {
    ASSERT_TRUE(writer.saveToCache(complete));
    auto bytes = readCache();
    ASSERT_FALSE(bytes.empty());
    bytes[0] = CssParser::CSS_CACHE_VERSION - 1;
    writeCache(bytes);
    CssParser reader(cachePath());
    EXPECT_EQ(reader.inspectCache(), CssParser::CacheStatus::Invalid);
    EXPECT_EQ(reader.loadFromCache(), CssParser::CacheLoadResult::Invalid);
  }
}

TEST_F(CssParserTest, PartialCacheIsValidatedDuringInspection) {
  CssParser writer(cachePath());
  ASSERT_EQ(loadCss(writer, ".a { font-weight: bold; }\n"), CssParser::ParseResult::Complete);
  ASSERT_TRUE(writer.saveToCache(false));
  ASSERT_EQ(writer.inspectCache(), CssParser::CacheStatus::Partial);

  const auto size = fs::file_size(cacheFile());
  fs::resize_file(cacheFile(), size - 1);
  EXPECT_EQ(writer.inspectCache(), CssParser::CacheStatus::Invalid);
}

TEST_F(CssParserTest, CompleteCacheDefersPayloadValidationToHydration) {
  CssParser writer(cachePath());
  ASSERT_EQ(loadCss(writer, ".a { font-weight: bold; }\n"), CssParser::ParseResult::Complete);
  ASSERT_TRUE(writer.saveToCache(true));

  const auto size = fs::file_size(cacheFile());
  fs::resize_file(cacheFile(), size - 1);
  EXPECT_EQ(writer.inspectCache(), CssParser::CacheStatus::Complete);

  CssParser reader(cachePath());
  EXPECT_EQ(reader.loadFromCache(), CssParser::CacheLoadResult::Invalid);
  EXPECT_TRUE(reader.empty());
}

TEST_F(CssParserTest, FailedPromotionRestoresTheOnlyBackupCache) {
  CssParser writer(cachePath());
  ASSERT_EQ(loadCss(writer, ".original { font-weight: bold; }\n"), CssParser::ParseResult::Complete);
  ASSERT_TRUE(writer.saveToCache(true));
  fs::rename(cacheFile(), cacheBackupFile());
  ASSERT_FALSE(fs::exists(cacheFile()));
  ASSERT_EQ(loadCss(writer, ".replacement { font-style: italic; }\n"), CssParser::ParseResult::Complete);

  Storage.failNextRename(cacheTempFile().string(), cacheFile().string());
  EXPECT_FALSE(writer.saveToCache(true));
  EXPECT_TRUE(fs::exists(cacheFile()));
  EXPECT_FALSE(fs::exists(cacheTempFile()));
  EXPECT_FALSE(fs::exists(cacheBackupFile()));

  CssParser reader(cachePath());
  ASSERT_EQ(reader.loadFromCache(), CssParser::CacheLoadResult::Complete);
  EXPECT_EQ(reader.ruleCount(), 1u);
  EXPECT_EQ(reader.resolveStyle("span", "original").fontWeight, CssFontWeight::Bold);
  EXPECT_FALSE(reader.resolveStyle("span", "replacement").hasFontStyle());
}

TEST_F(CssParserTest, CacheHydrationRejectsInvalidStyleEnumBytes) {
  CssParser writer(cachePath());
  ASSERT_EQ(loadCss(writer, ".a { font-weight: bold; margin-top: 2em; }\n"), CssParser::ParseResult::Complete);
  ASSERT_TRUE(writer.saveToCache(true));

  const std::vector<uint8_t> validCache = readCache();
  ASSERT_GE(validCache.size(), kCacheHeaderBytes + sizeof(uint16_t));
  uint16_t selectorLength = 0;
  memcpy(&selectorLength, validCache.data() + kCacheHeaderBytes, sizeof(selectorLength));
  const size_t styleOffset = kCacheHeaderBytes + sizeof(selectorLength) + selectorLength;

  std::vector<size_t> enumOffsets = {0, 1, 2, 3, 4};
  for (size_t i = 0; i < kStyleLengthFieldCount; ++i) {
    enumOffsets.push_back(kStyleEnumPrefixBytes + i * kStyleLengthBytes + sizeof(decltype(CssLength::value)));
  }
  enumOffsets.push_back(kStyleEnumPrefixBytes + kStyleLengthFieldCount * kStyleLengthBytes);
  enumOffsets.push_back(kStyleEnumPrefixBytes + kStyleLengthFieldCount * kStyleLengthBytes + 1);

  for (const size_t enumOffset : enumOffsets) {
    SCOPED_TRACE(enumOffset);
    std::vector<uint8_t> corruptedCache = validCache;
    ASSERT_LT(styleOffset + enumOffset, corruptedCache.size());
    corruptedCache[styleOffset + enumOffset] = 0xff;
    writeCache(corruptedCache);

    CssParser reader(cachePath());
    EXPECT_EQ(reader.loadFromCache(), CssParser::CacheLoadResult::Invalid);
    EXPECT_TRUE(reader.empty());
  }
}

TEST_F(CssParserTest, CacheHydrationAcceptsAutoOnlyForImageSize) {
  CssParser writer(cachePath());
  ASSERT_EQ(loadCss(writer, ".a { margin-top: 2em; }\n"), CssParser::ParseResult::Complete);
  ASSERT_TRUE(writer.saveToCache(true));

  const std::vector<uint8_t> validCache = readCache();
  ASSERT_GE(validCache.size(), kCacheHeaderBytes + sizeof(uint16_t));
  uint16_t selectorLength = 0;
  memcpy(&selectorLength, validCache.data() + kCacheHeaderBytes, sizeof(selectorLength));
  const size_t styleOffset = kCacheHeaderBytes + sizeof(selectorLength) + selectorLength;

  constexpr size_t kImageHeightField = 9;
  constexpr size_t kImageWidthField = 10;
  for (size_t i = 0; i < kStyleLengthFieldCount; ++i) {
    SCOPED_TRACE(i);
    std::vector<uint8_t> cache = validCache;
    const size_t unitOffset =
        styleOffset + kStyleEnumPrefixBytes + i * kStyleLengthBytes + sizeof(decltype(CssLength::value));
    ASSERT_LT(unitOffset, cache.size());
    cache[unitOffset] = static_cast<uint8_t>(CssUnit::Auto);
    writeCache(cache);

    CssParser reader(cachePath());
    const bool isImageSize = i == kImageHeightField || i == kImageWidthField;
    EXPECT_EQ(reader.loadFromCache(),
              isImageSize ? CssParser::CacheLoadResult::Complete : CssParser::CacheLoadResult::Invalid);
  }
}

TEST_F(CssParserTest, ParsesFontSizeUnitsAndKeywords) {
  CssParser parser(cachePath());
  ASSERT_EQ(loadCss(parser,
                    ".em { font-size: 1.5em; }\n"
                    ".pct { font-size: 80%; }\n"
                    ".px { font-size: 24px; }\n"
                    ".pt { font-size: 18pt; }\n"
                    ".kw { font-size: x-large; }\n"
                    ".rel { font-size: smaller; }\n"
                    ".bad { font-size: 2vw; }\n"),
            CssParser::ParseResult::Complete);

  const auto size = [&](const char* cls) { return parser.resolveStyle("p", cls).fontSize; };
  EXPECT_FLOAT_EQ(size("em").value, 1.5f);
  EXPECT_EQ(size("em").unit, CssUnit::Em);
  EXPECT_FLOAT_EQ(size("pct").value, 0.8f);
  EXPECT_EQ(size("pct").unit, CssUnit::Em);
  EXPECT_FLOAT_EQ(size("px").value, 1.5f);
  EXPECT_EQ(size("px").unit, CssUnit::Rem);
  EXPECT_FLOAT_EQ(size("pt").value, 1.5f);
  EXPECT_FLOAT_EQ(size("kw").value, 1.5f);
  EXPECT_EQ(size("kw").unit, CssUnit::Rem);
  EXPECT_FLOAT_EQ(size("rel").value, 0.83f);
  EXPECT_FALSE(parser.resolveStyle("p", "bad").hasFontSize());
}

TEST_F(CssParserTest, MatchesIdAndCompoundClassSelectors) {
  CssParser parser(cachePath());
  ASSERT_EQ(loadCss(parser,
                    "#title { text-align: center; }\n"
                    "h1#title { font-weight: bold; }\n"
                    ".first.noindent { text-indent: 0; }\n"
                    "p.b.a { font-style: italic; }\n"
                    "*.star { text-align: right; }\n"),
            CssParser::ParseResult::Complete);

  const CssStyle title = parser.resolveStyle("h1", "", "Title");
  EXPECT_EQ(title.textAlign, CssTextAlign::Center);
  EXPECT_EQ(title.fontWeight, CssFontWeight::Bold);
  EXPECT_FALSE(parser.resolveStyle("h2", "", "title").hasFontWeight());

  EXPECT_TRUE(parser.resolveStyle("p", "noindent other first").hasTextIndent());
  EXPECT_FALSE(parser.resolveStyle("p", "first").hasTextIndent());
  EXPECT_EQ(parser.resolveStyle("p", "a b").fontStyle, CssFontStyle::Italic);
  EXPECT_FALSE(parser.resolveStyle("div", "a b").hasFontStyle());
  EXPECT_EQ(parser.resolveStyle("div", "star").textAlign, CssTextAlign::Right);
}

TEST_F(CssParserTest, FontWeightFollowsCssMatchingWithTwoFaces) {
  CssParser parser(cachePath());
  ASSERT_EQ(loadCss(parser,
                    ".w500 { font-weight: 500; }\n"
                    ".w600 { font-weight: 600; }\n"
                    ".unset { font-weight: unset; }\n"
                    ".unknown { font-weight: var(--weight); font-style: italic; }\n"
                    ".fallback { font-weight: bold; font-weight: var(--weight); }\n"
                    ".decimal { font-weight: bold; font-weight: 400.0; }\n"
                    ".max { font-weight: 1000; }\n"
                    ".zero { font-weight: 0; font-style: italic; }\n"
                    ".negative { font-weight: bold; font-weight: -1; }\n"
                    ".too-large { font-weight: normal; font-weight: 1001; }\n"),
            CssParser::ParseResult::Complete);
  EXPECT_EQ(parser.resolveStyle("h2", "w500").fontWeight, CssFontWeight::Normal);
  EXPECT_EQ(parser.resolveStyle("h2", "w600").fontWeight, CssFontWeight::Bold);
  EXPECT_EQ(parser.resolveStyle("h2", "unset").fontWeight, CssFontWeight::Inherit);
  EXPECT_FALSE(parser.resolveStyle("h2", "unknown").hasFontWeight());
  EXPECT_EQ(parser.resolveStyle("h2", "fallback").fontWeight, CssFontWeight::Bold);
  EXPECT_EQ(parser.resolveStyle("h2", "decimal").fontWeight, CssFontWeight::Normal);
  EXPECT_EQ(parser.resolveStyle("h2", "max").fontWeight, CssFontWeight::Bold);
  EXPECT_FALSE(parser.resolveStyle("h2", "zero").hasFontWeight());
  EXPECT_EQ(parser.resolveStyle("h2", "negative").fontWeight, CssFontWeight::Bold);
  EXPECT_EQ(parser.resolveStyle("h2", "too-large").fontWeight, CssFontWeight::Normal);
}

TEST_F(CssParserTest, MatchesDescendantAndChildSelectorsAgainstAncestors) {
  CssParser parser(cachePath());
  ASSERT_EQ(loadCss(parser,
                    "p { text-align: justify; }\n"
                    ".poem p { text-align: left; }\n"
                    "blockquote > p { font-style: italic; }\n"
                    "p + p { font-weight: bold; }\n"
                    "a:hover { font-weight: bold; }\n"),
            CssParser::ParseResult::Complete);
  EXPECT_EQ(parser.ruleCount(), 3u);

  const CssAncestor body = CssParser::makeAncestor("body", "", "");
  const CssAncestor poem = CssParser::makeAncestor("div", "Poem stanza", "");
  const CssAncestor quote = CssParser::makeAncestor("blockquote", "", "");

  const CssAncestor inPoem[] = {body, poem, CssParser::makeAncestor("div", "", "")};
  EXPECT_EQ(parser.resolveStyle("p", "", "", inPoem, 3).textAlign, CssTextAlign::Left);

  const CssAncestor plain[] = {body};
  EXPECT_EQ(parser.resolveStyle("p", "", "", plain, 1).textAlign, CssTextAlign::Justify);
  EXPECT_EQ(parser.resolveStyle("p", "").textAlign, CssTextAlign::Justify);

  const CssAncestor directQuote[] = {body, quote};
  EXPECT_EQ(parser.resolveStyle("p", "", "", directQuote, 2).fontStyle, CssFontStyle::Italic);
  const CssAncestor nestedQuote[] = {body, quote, poem};
  EXPECT_FALSE(parser.resolveStyle("p", "", "", nestedQuote, 3).hasFontStyle());
  EXPECT_FALSE(parser.resolveStyle("p", "", "", nestedQuote, 3).hasFontWeight());
}

TEST_F(CssParserTest, AppliesRulesInSpecificityOrder) {
  CssParser parser(cachePath());
  ASSERT_EQ(loadCss(parser,
                    "#x { text-align: right; }\n"
                    ".c { text-align: center; }\n"
                    "div p { text-align: left; }\n"
                    "p { text-align: justify; }\n"),
            CssParser::ParseResult::Complete);
  const CssAncestor ancestors[] = {CssParser::makeAncestor("div", "", "")};
  EXPECT_EQ(parser.resolveStyle("p", "", "", ancestors, 1).textAlign, CssTextAlign::Left);
  EXPECT_EQ(parser.resolveStyle("p", "c", "", ancestors, 1).textAlign, CssTextAlign::Center);
  EXPECT_EQ(parser.resolveStyle("p", "c", "x", ancestors, 1).textAlign, CssTextAlign::Right);
}

TEST_F(CssParserTest, EqualSpecificityUsesSourceOrderAcrossStylesheetsAndCache) {
  CssParser writer(cachePath());
  ASSERT_EQ(loadCss(writer, ".z { font-weight: bold; } .a { font-weight: normal; }"), CssParser::ParseResult::Complete);
  for (const char* classes : {"z a", "a z"}) {
    EXPECT_EQ(writer.resolveStyle("p", classes).fontWeight, CssFontWeight::Normal);
  }
  // A later rule for .z must not move its earlier font-weight declaration past .a.
  ASSERT_EQ(loadCss(writer, ".z { font-style: italic; } div p { text-align: right; } body p { text-align: left; }"),
            CssParser::ParseResult::Complete);
  ASSERT_TRUE(writer.saveToCache(true));
  CssParser reader(cachePath());
  ASSERT_EQ(reader.loadFromCache(), CssParser::CacheLoadResult::Complete);
  const CssAncestor ancestors[] = {CssParser::makeAncestor("body", "", ""), CssParser::makeAncestor("div", "", "")};
  for (const CssParser* parser : {&writer, &reader}) {
    for (const char* classes : {"z a", "a z"}) {
      const auto style = parser->resolveStyle("p", classes, "", ancestors, 2);
      EXPECT_EQ(style.fontWeight, CssFontWeight::Normal);
      EXPECT_EQ(style.fontStyle, CssFontStyle::Italic);
      EXPECT_EQ(style.textAlign, CssTextAlign::Left);
    }
  }
  ASSERT_EQ(loadCss(reader, ".z { font-weight: bold; }"), CssParser::ParseResult::Complete);
  for (const char* classes : {"z a", "a z"}) {
    EXPECT_EQ(reader.resolveStyle("p", classes).fontWeight, CssFontWeight::Bold);
  }
}

TEST_F(CssParserTest, RepeatedRulesBeyondOneMatchBatchKeepEarlierProperties) {
  CssParser writer(cachePath());
  std::string css = ".z { font-style: italic; }";
  for (int i = 0; i < 20; ++i) {
    css += ".z { font-weight: bold; } .a { font-weight: normal; }";
  }
  ASSERT_EQ(loadCss(writer, css), CssParser::ParseResult::Complete);
  ASSERT_TRUE(writer.saveToCache(true));
  CssParser reader(cachePath());
  ASSERT_EQ(reader.loadFromCache(), CssParser::CacheLoadResult::Complete);
  for (const CssParser* parser : {&writer, &reader}) {
    for (const char* classes : {"z a", "a z"}) {
      const auto style = parser->resolveStyle("p", classes);
      EXPECT_EQ(style.fontWeight, CssFontWeight::Normal);
      EXPECT_EQ(style.fontStyle, CssFontStyle::Italic);
    }
  }
}

TEST_F(CssParserTest, CacheRoundTripsContextualAndFontSizeRules) {
  CssParser writer(cachePath());
  ASSERT_EQ(loadCss(writer, ".poem p { font-size: 0.9em; }\n#t.a.b { font-weight: bold; }\n"),
            CssParser::ParseResult::Complete);
  ASSERT_TRUE(writer.saveToCache(true));

  CssParser reader(cachePath());
  ASSERT_EQ(reader.loadFromCache(), CssParser::CacheLoadResult::Complete);
  const CssAncestor ancestors[] = {CssParser::makeAncestor("div", "poem", "")};
  const CssStyle style = reader.resolveStyle("p", "", "", ancestors, 1);
  EXPECT_TRUE(style.hasFontSize());
  EXPECT_FLOAT_EQ(style.fontSize.value, 0.9f);
  EXPECT_EQ(reader.resolveStyle("span", "b a", "t").fontWeight, CssFontWeight::Bold);
}

TEST_F(CssParserTest, ParsesTextTransformThroughCache) {
  CssParser writer(cachePath());
  ASSERT_EQ(loadCss(writer,
                    ".up { text-transform: uppercase; }\n"
                    ".low { text-transform: LOWERCASE; }\n"
                    ".cap { text-transform: capitalize; }\n"
                    ".none { text-transform: none; }\n"
                    ".bogus { text-transform: uppercase; text-transform: full-width; }\n"),
            CssParser::ParseResult::Complete);
  ASSERT_TRUE(writer.saveToCache(true));

  CssParser reader(cachePath());
  ASSERT_EQ(reader.loadFromCache(), CssParser::CacheLoadResult::Complete);
  EXPECT_EQ(reader.resolveStyle("span", "up").textTransform, CssTextTransform::Uppercase);
  EXPECT_EQ(reader.resolveStyle("span", "low").textTransform, CssTextTransform::Lowercase);
  EXPECT_EQ(reader.resolveStyle("span", "cap").textTransform, CssTextTransform::Capitalize);
  const CssStyle none = reader.resolveStyle("span", "none");
  EXPECT_TRUE(none.hasTextTransform());
  EXPECT_EQ(none.textTransform, CssTextTransform::None);
  EXPECT_FALSE(reader.resolveStyle("span", "other").hasTextTransform());
  // An unsupported value leaves the earlier declaration in place.
  EXPECT_EQ(reader.resolveStyle("span", "bogus").textTransform, CssTextTransform::Uppercase);
}

TEST_F(CssParserTest, ParsesSmallCapsAndForcedPageBreaks) {
  CssParser writer(cachePath());
  ASSERT_EQ(loadCss(writer,
                    ".sc { font-variant: small-caps; }\n"
                    ".asc { font-variant-caps: all-small-caps; }\n"
                    ".normal { font-variant: normal; }\n"
                    ".before { page-break-before: always; }\n"
                    ".after { break-after: right; }\n"
                    ".avoid { page-break-before: avoid; }\n"),
            CssParser::ParseResult::Complete);
  ASSERT_TRUE(writer.saveToCache(true));

  CssParser reader(cachePath());
  ASSERT_EQ(reader.loadFromCache(), CssParser::CacheLoadResult::Complete);
  EXPECT_TRUE(reader.resolveStyle("span", "sc").smallCaps);
  EXPECT_TRUE(reader.resolveStyle("span", "asc").smallCaps);
  const CssStyle normal = reader.resolveStyle("span", "normal");
  EXPECT_TRUE(normal.hasSmallCaps());
  EXPECT_FALSE(normal.smallCaps);
  EXPECT_TRUE(reader.resolveStyle("div", "before").pageBreakBefore);
  EXPECT_TRUE(reader.resolveStyle("div", "after").pageBreakAfter);
  const CssStyle avoid = reader.resolveStyle("div", "avoid");
  EXPECT_TRUE(avoid.hasPageBreakBefore());
  EXPECT_FALSE(avoid.pageBreakBefore);
}

TEST_F(CssParserTest, ParsesBordersAndBackgroundShade) {
  CssParser writer(cachePath());
  ASSERT_EQ(loadCss(writer,
                    ".all { border: 1px solid #000; }\n"
                    ".top { border-top: thick double; }\n"
                    ".edges { border-width: 2px 0; border-style: solid; }\n"
                    ".nostyle { border-bottom: 1px; }\n"
                    ".long { border-left-width: 3pt; border-left-style: dashed; }\n"
                    ".gray { background-color: #eee; }\n"
                    ".white { background-color: #fff; }\n"
                    ".dark { background: black; }\n"
                    ".rgb { background: rgb(200, 200, 200) url(x.png) no-repeat; }\n"),
            CssParser::ParseResult::Complete);
  ASSERT_TRUE(writer.saveToCache(true));

  CssParser reader(cachePath());
  ASSERT_EQ(reader.loadFromCache(), CssParser::CacheLoadResult::Complete);
  const CssStyle all = reader.resolveStyle("div", "all");
  EXPECT_TRUE(all.borderTop.visible() && all.borderRight.visible() && all.borderBottom.visible() &&
              all.borderLeft.visible());
  EXPECT_EQ(all.borderLeft.width, 1);
  EXPECT_EQ(all.borderLeft.style, CssBorderStyle::Solid);

  const CssStyle top = reader.resolveStyle("div", "top");
  EXPECT_EQ(top.borderTop.width, 3);
  EXPECT_EQ(top.borderTop.style, CssBorderStyle::Double);
  EXPECT_FALSE(top.borderBottom.visible());

  const CssStyle edges = reader.resolveStyle("div", "edges");
  EXPECT_TRUE(edges.borderTop.visible());
  EXPECT_TRUE(edges.borderBottom.visible());
  EXPECT_FALSE(edges.borderLeft.visible());

  EXPECT_FALSE(reader.resolveStyle("div", "nostyle").hasVisibleBorder());
  const CssStyle dashed = reader.resolveStyle("div", "long");
  EXPECT_EQ(dashed.borderLeft.width, 4);
  EXPECT_EQ(dashed.borderLeft.style, CssBorderStyle::Dashed);

  EXPECT_TRUE(reader.resolveStyle("div", "gray").shaded);
  EXPECT_FALSE(reader.resolveStyle("div", "white").shaded);
  EXPECT_FALSE(reader.resolveStyle("div", "dark").shaded);
  EXPECT_TRUE(reader.resolveStyle("div", "rgb").shaded);
}

TEST_F(CssParserTest, StoresFirstLetterRulesSeparately) {
  CssParser writer(cachePath());
  ASSERT_EQ(loadCss(writer,
                    "p::first-letter { font-size: 3em; float: left; }\n"
                    ".chapter p:first-letter { initial-letter: 4 3; }\n"
                    "p { text-indent: 1em; }\n"
                    "p::before { content: 'x'; font-weight: bold; }\n"),
            CssParser::ParseResult::Complete);
  EXPECT_TRUE(writer.hasPseudoElementRules());
  ASSERT_TRUE(writer.saveToCache(true));

  CssParser reader(cachePath());
  ASSERT_EQ(reader.loadFromCache(), CssParser::CacheLoadResult::Complete);
  EXPECT_TRUE(reader.hasPseudoElementRules());
  const CssStyle paragraph = reader.resolveStyle("p", "");
  EXPECT_TRUE(paragraph.hasTextIndent());
  EXPECT_FALSE(paragraph.hasFontSize());
  EXPECT_FALSE(paragraph.hasFontWeight());

  const CssStyle letter = reader.resolveStyle("p", "", "", nullptr, 0, CssPseudo::FirstLetter);
  EXPECT_TRUE(letter.floatLeft);
  EXPECT_FLOAT_EQ(letter.fontSize.value, 3.0f);
  EXPECT_FALSE(letter.hasTextIndent());
  EXPECT_EQ(letter.initialLetter, 0);

  const CssAncestor chapter[] = {CssParser::makeAncestor("div", "chapter", "")};
  EXPECT_EQ(reader.resolveStyle("p", "", "", chapter, 1, CssPseudo::FirstLetter).initialLetter, 4);
}

TEST_F(CssParserTest, StoresFirstLineRulesApartFromFirstLetter) {
  CssParser writer(cachePath());
  ASSERT_EQ(loadCss(writer,
                    ".lead:first-line { font-variant: small-caps; }\n"
                    ".lead::first-letter { font-weight: bold; }\n"),
            CssParser::ParseResult::Complete);
  ASSERT_TRUE(writer.saveToCache(true));

  CssParser reader(cachePath());
  ASSERT_EQ(reader.loadFromCache(), CssParser::CacheLoadResult::Complete);
  EXPECT_FALSE(reader.resolveStyle("p", "lead").hasSmallCaps());
  const CssStyle line = reader.resolveStyle("p", "lead", "", nullptr, 0, CssPseudo::FirstLine);
  EXPECT_TRUE(line.hasSmallCaps() && line.smallCaps);
  EXPECT_FALSE(line.hasFontWeight());
  EXPECT_FALSE(reader.resolveStyle("p", "lead", "", nullptr, 0, CssPseudo::FirstLetter).hasSmallCaps());
}

TEST_F(CssParserTest, CacheHydrationRejectsNonFiniteStyleLengths) {
  CssParser writer(cachePath());
  ASSERT_EQ(loadCss(writer, ".a { margin-top: 2em; }\n"), CssParser::ParseResult::Complete);
  ASSERT_TRUE(writer.saveToCache(true));

  const std::vector<uint8_t> validCache = readCache();
  ASSERT_GE(validCache.size(), kCacheHeaderBytes + sizeof(uint16_t));
  uint16_t selectorLength = 0;
  memcpy(&selectorLength, validCache.data() + kCacheHeaderBytes, sizeof(selectorLength));
  const size_t firstLengthOffset = kCacheHeaderBytes + sizeof(selectorLength) + selectorLength + kStyleEnumPrefixBytes;

  using LengthValue = decltype(CssLength::value);
  for (const LengthValue invalidValue :
       {std::numeric_limits<LengthValue>::quiet_NaN(), std::numeric_limits<LengthValue>::infinity(),
        -std::numeric_limits<LengthValue>::infinity()}) {
    std::vector<uint8_t> corruptedCache = validCache;
    ASSERT_LE(firstLengthOffset + sizeof(invalidValue), corruptedCache.size());
    memcpy(corruptedCache.data() + firstLengthOffset, &invalidValue, sizeof(invalidValue));
    writeCache(corruptedCache);

    CssParser reader(cachePath());
    EXPECT_EQ(reader.loadFromCache(), CssParser::CacheLoadResult::Invalid);
    EXPECT_TRUE(reader.empty());
  }
}

// Section caches store styles already resolved against a CSS rule set, and their header
// carries no CSS identity. sectionCacheIsStale() is the single place that decides whether
// they survive an EPUB open, so every combination of the three inputs is pinned here.

using CacheStatus = CssParser::CacheStatus;
using CacheLoadResult = CssParser::CacheLoadResult;
using ParseResult = CssParser::ParseResult;

TEST(CssSectionCacheInvalidation, HydratedCompleteCacheKeepsSections) {
  for (const CacheStatus status :
       {CacheStatus::Missing, CacheStatus::Complete, CacheStatus::Partial, CacheStatus::Invalid}) {
    SCOPED_TRACE(static_cast<int>(status));
    EXPECT_FALSE(CssParser::sectionCacheIsStale(status, CacheLoadResult::Complete, ParseResult::Error));
    EXPECT_FALSE(CssParser::sectionCacheIsStale(status, CacheLoadResult::Complete, ParseResult::Complete));
  }
}

TEST(CssSectionCacheInvalidation, LowMemoryRetryKeepsSections) {
  // The cache file is left untouched for a later retry, so the sections built from it
  // are still consistent with what is on disk.
  for (const CacheStatus status :
       {CacheStatus::Missing, CacheStatus::Complete, CacheStatus::Partial, CacheStatus::Invalid}) {
    SCOPED_TRACE(static_cast<int>(status));
    EXPECT_FALSE(CssParser::sectionCacheIsStale(status, CacheLoadResult::LowMemory, ParseResult::Error));
  }
}

TEST(CssSectionCacheInvalidation, CompleteReparseDropsSections) {
  for (const CacheStatus status :
       {CacheStatus::Missing, CacheStatus::Complete, CacheStatus::Partial, CacheStatus::Invalid}) {
    SCOPED_TRACE(static_cast<int>(status));
    EXPECT_TRUE(CssParser::sectionCacheIsStale(status, CacheLoadResult::Invalid, ParseResult::Complete));
  }
}

TEST(CssSectionCacheInvalidation, PartialReparseDropsSectionsUnlessCacheWasAlreadyPartial) {
  EXPECT_TRUE(CssParser::sectionCacheIsStale(CacheStatus::Missing, CacheLoadResult::Invalid, ParseResult::Partial));
  EXPECT_TRUE(CssParser::sectionCacheIsStale(CacheStatus::Invalid, CacheLoadResult::Invalid, ParseResult::Partial));
  EXPECT_TRUE(CssParser::sectionCacheIsStale(CacheStatus::Complete, CacheLoadResult::Invalid, ParseResult::Partial));
  // parseCssFiles() preserves an existing partial cache rather than writing a shorter one.
  EXPECT_FALSE(CssParser::sectionCacheIsStale(CacheStatus::Partial, CacheLoadResult::Invalid, ParseResult::Partial));
}

TEST(CssSectionCacheInvalidation, FailedReparseDropsSectionsWhenTheOldRuleSetWasDeleted) {
  // Version bump path: inspectCache() reports Invalid, deleteCache() removes the old file,
  // then the reparse fails (an SD hiccup, or free heap under MIN_HEAP_FOR_CSS_PARSING).
  // Sections laid out against the deleted rule set must not survive.
  EXPECT_TRUE(CssParser::sectionCacheIsStale(CacheStatus::Invalid, CacheLoadResult::Invalid, ParseResult::Error));
  // A Complete header that failed to hydrate is deleted the same way.
  EXPECT_TRUE(CssParser::sectionCacheIsStale(CacheStatus::Complete, CacheLoadResult::Invalid, ParseResult::Error));
}

TEST(CssSectionCacheInvalidation, FailedReparseKeepsSectionsWhenNothingWasDeleted) {
  // Nothing was on disk and nothing was written: no rule set changed hands, so rebuilding
  // sections on every open of a book with no parseable CSS would be pure churn.
  EXPECT_FALSE(CssParser::sectionCacheIsStale(CacheStatus::Missing, CacheLoadResult::Invalid, ParseResult::Error));
  // A partial cache is preserved for a later retry.
  EXPECT_FALSE(CssParser::sectionCacheIsStale(CacheStatus::Partial, CacheLoadResult::Invalid, ParseResult::Error));
}

}  // namespace

TEST_F(CssParserTest, PreservedWhitespaceSurvivesCacheAndNormalOverridesIt) {
  CssParser writer(cachePath());
  ASSERT_EQ(loadCss(writer, ".mono { white-space: pre-wrap; } .normal { white-space: normal; }"),
            CssParser::ParseResult::Complete);
  ASSERT_TRUE(writer.saveToCache(true));
  CssParser reader(cachePath());
  ASSERT_EQ(reader.loadFromCache(), CssParser::CacheLoadResult::Complete);
  auto style = reader.resolveStyle("p", "mono");
  ASSERT_TRUE(style.defined.whiteSpace);
  EXPECT_TRUE(style.preserveWhitespace);
  style.applyOver(reader.resolveStyle("span", "normal"));
  EXPECT_FALSE(style.preserveWhitespace);
}

TEST_F(CssParserTest, WhiteSpacePreservationValuesAndUnsupportedOverrides) {
  for (const char* value : {"pre", "pre-wrap", "break-spaces", "PRE", "BREAK-SPACES !important"}) {
    const std::string declaration = std::string("white-space: ") + value;
    auto style = CssParser::parseInlineStyle(declaration);
    EXPECT_TRUE(style.defined.whiteSpace) << value;
    EXPECT_TRUE(style.preserveWhitespace) << value;
    style.applyOver(CssParser::parseInlineStyle("white-space: normal"));
    EXPECT_TRUE(style.defined.whiteSpace);
    EXPECT_FALSE(style.preserveWhitespace);
  }
  const auto unsupported = CssParser::parseInlineStyle("white-space: nowrap");
  EXPECT_FALSE(unsupported.defined.whiteSpace);
  auto style = CssParser::parseInlineStyle("white-space: pre; white-space: nowrap");
  EXPECT_TRUE(style.defined.whiteSpace);
  EXPECT_TRUE(style.preserveWhitespace);
  style.applyOver(unsupported);
  EXPECT_TRUE(style.preserveWhitespace);
}

TEST_F(CssParserTest, BorderComponentsCascadeIndependentlyAndSurviveCache) {
  CssParser writer(cachePath());
  ASSERT_EQ(loadCss(writer,
                    "p { border: 1px solid; } .wide { border-width: 2px; } "
                    "div { border-width: 3px; } .solid { border-style: solid; } "
                    ".top { border-top-width: 4px; border-left-style: dashed; } "
                    ".none { border-style: none; }"),
            CssParser::ParseResult::Complete);
  ASSERT_TRUE(writer.saveToCache(true));
  CssParser reader(cachePath());
  ASSERT_EQ(reader.loadFromCache(), CssParser::CacheLoadResult::Complete);
  for (const CssParser* parser : {&writer, &reader}) {
    const auto wide = parser->resolveStyle("p", "wide");
    EXPECT_TRUE(wide.hasVisibleBorder());
    EXPECT_EQ(wide.borderTop.width, 2);
    EXPECT_EQ(wide.borderTop.style, CssBorderStyle::Solid);
    const auto solid = parser->resolveStyle("div", "solid");
    EXPECT_TRUE(solid.hasVisibleBorder());
    EXPECT_EQ(solid.borderLeft.width, 3);
    const auto top = parser->resolveStyle("p", "top");
    EXPECT_EQ(top.borderTop.width, 4);
    EXPECT_EQ(top.borderTop.style, CssBorderStyle::Solid);
    EXPECT_EQ(top.borderLeft.width, 1);
    EXPECT_EQ(top.borderLeft.style, CssBorderStyle::Dashed);
    EXPECT_FALSE(parser->resolveStyle("p", "none").hasVisibleBorder());
  }
  const auto inlineStyle = CssParser::parseInlineStyle("border-style: solid; border-width: 2px");
  EXPECT_TRUE(inlineStyle.hasVisibleBorder());
  EXPECT_EQ(inlineStyle.borderTop.width, 2);
}

TEST_F(CssParserTest, DescendantRetriesWholeChildChain) {
  CssParser parser(cachePath());
  ASSERT_EQ(loadCss(parser, "body > div p { font-weight: bold; } body > div > p { font-style: italic; }"),
            CssParser::ParseResult::Complete);
  const CssAncestor ancestors[] = {CssParser::makeAncestor("body", "", ""), CssParser::makeAncestor("div", "", ""),
                                   CssParser::makeAncestor("div", "", "")};
  const auto style = parser.resolveStyle("p", "", "", ancestors, 3);
  EXPECT_EQ(style.fontWeight, CssFontWeight::Bold);
  EXPECT_FALSE(style.hasFontStyle());
}

TEST_F(CssParserTest, CollectsFontFacesAndFontFamilies) {
  CssParser writer(cachePath());
  ASSERT_EQ(loadCss(writer,
                    "@font-face { font-family: \"KubisHandscript\"; src: url(Fonts/kubis.otf); }\n"
                    "@font-face { font-family: 'Garamond'; font-weight: bold; font-style: italic;\n"
                    "  src: url('g.woff2') format('woff2'), url(\"../Fonts/g-bi.otf\") format(\"opentype\"); }\n"
                    "@font-face { font-family: Web; src: url(w.woff) format(\"woff\"); }\n"
                    "@media screen { .x { color: red; } }\n"
                    ".end { font-family: \"kubishandscript\", serif; text-align: center; }\n"
                    ".plain { font-family: serif; }\n",
                    "OEBPS/Styles/"),
            CssParser::ParseResult::Complete);

  const auto& faces = writer.fontFaces();
  ASSERT_EQ(faces.size(), 2u);  // the WOFF-only face is skipped
  EXPECT_EQ(faces[0].family, CssParser::hashFontFamily("KUBISHANDSCRIPT"));
  EXPECT_FALSE(faces[0].bold);
  EXPECT_EQ(faces[0].href, "OEBPS/Styles/Fonts/kubis.otf");
  EXPECT_EQ(faces[1].family, CssParser::hashFontFamily("garamond"));
  EXPECT_TRUE(faces[1].bold);
  EXPECT_TRUE(faces[1].italic);
  EXPECT_EQ(faces[1].href, "OEBPS/Styles/../Fonts/g-bi.otf");

  const CssStyle end = writer.resolveStyle("p", "end");
  ASSERT_TRUE(end.defined.fontFamily);
  EXPECT_EQ(end.fontFamily, faces[0].family);
  EXPECT_EQ(end.textAlign, CssTextAlign::Center);
  const CssStyle plain = writer.resolveStyle("p", "plain");
  ASSERT_TRUE(plain.defined.fontFamily);
  EXPECT_EQ(plain.fontFamily, 0u);

  // Families survive the rule cache; faces survive their own file.
  ASSERT_TRUE(writer.saveToCache(true));
  ASSERT_TRUE(writer.saveFontFaces());
  CssParser reader(cachePath());
  ASSERT_EQ(reader.loadFromCache(), CssParser::CacheLoadResult::Complete);
  EXPECT_EQ(reader.resolveStyle("p", "end").fontFamily, faces[0].family);
  std::vector<CssFontFace> loaded;
  ASSERT_TRUE(CssParser::loadFontFaces(cachePath(), loaded));
  ASSERT_EQ(loaded.size(), 2u);
  EXPECT_EQ(loaded[1].href, faces[1].href);
  EXPECT_TRUE(loaded[1].bold && loaded[1].italic);
}

TEST_F(CssParserTest, RejectsFontFacePathsExceedingCacheLimit) {
  const std::string baseDir = "OEBPS/Styles/";
  for (const size_t pathLength : {255u, 256u}) {
    SCOPED_TRACE(pathLength);
    CssParser writer(cachePath());
    const std::string url = std::string(pathLength - baseDir.size() - 4, 'a') + ".otf";
    ASSERT_EQ(loadCss(writer,
                      "@font-face { font-family: Long; src: url(" + url +
                          "); }\n"
                          "@font-face { font-family: Short; src: url(short.otf); }\n",
                      baseDir),
              CssParser::ParseResult::Complete);

    const auto& faces = writer.fontFaces();
    ASSERT_EQ(faces.size(), pathLength == 255u ? 2u : 1u);
    if (pathLength == 255u) EXPECT_EQ(faces.front().href, baseDir + url);
    EXPECT_EQ(faces.back().href, baseDir + "short.otf");

    ASSERT_TRUE(writer.saveFontFaces());
    std::vector<CssFontFace> loaded;
    ASSERT_TRUE(CssParser::loadFontFaces(cachePath(), loaded));
    ASSERT_EQ(loaded.size(), faces.size());
    for (size_t i = 0; i < faces.size(); ++i) {
      EXPECT_EQ(loaded[i].href, faces[i].href);
    }
  }
}

TEST_F(CssParserTest, AutoSizeReplacesTheSizeOfALessSpecificRule) {
  CssParser writer(cachePath());
  ASSERT_EQ(loadCss(writer,
                    "img { width: 100%; height: 50%; }\n"
                    "span.inline img { height: 1em; width: auto; }\n"
                    "img.tall { height: AUTO !important; }\n"),
            CssParser::ParseResult::Complete);
  ASSERT_TRUE(writer.saveToCache(true));
  CssParser reader(cachePath());
  ASSERT_EQ(reader.loadFromCache(), CssParser::CacheLoadResult::Complete);

  const CssAncestor inlineSpan[] = {CssParser::makeAncestor("span", "inline", "")};
  for (const CssParser* parser : {&writer, &reader}) {
    const CssStyle plain = parser->resolveStyle("img", "");
    EXPECT_TRUE(plain.hasImageWidth());
    EXPECT_TRUE(plain.hasImageHeight());

    const CssStyle inlined = parser->resolveStyle("img", "", "", inlineSpan, 1);
    EXPECT_FALSE(inlined.hasImageWidth());
    ASSERT_TRUE(inlined.hasImageHeight());
    EXPECT_EQ(inlined.imageHeight.unit, CssUnit::Em);

    const CssStyle tall = parser->resolveStyle("img", "tall");
    EXPECT_TRUE(tall.hasImageWidth());
    EXPECT_FALSE(tall.hasImageHeight());
  }

  CssStyle style = writer.resolveStyle("img", "");
  style.applyOver(CssParser::parseInlineStyle("width: auto"));
  EXPECT_FALSE(style.hasImageWidth());
  style.applyOver(CssParser::parseInlineStyle("width: 40%"));
  EXPECT_TRUE(style.hasImageWidth());
}
