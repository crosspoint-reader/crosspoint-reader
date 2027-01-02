#include <gtest/gtest.h>

#include <cstdlib>
#include <cstring>
#include <map>
#include <new>
#include <string>

#include "BookPunctuation.h"
#include "BuiltinFonts.h"
#include "FontCacheManager.h"
#include "SdCardFont.h"

namespace {

bool countHeapAllocations = false;
size_t heapAllocationCount = 0;

// TTF fonts are PSRAM-gated and stubbed out on the host (see stubs/TtfEpdFont.h);
// every manager gets an empty map for that slot.
const std::map<int, TtfEpdFont*> kNoTtfFonts;

const SdCardFont::PrewarmCall* findCall(const SdCardFont& font, const uint8_t styleMask) {
  for (int i = 0; i < font.prewarmCallCount; i++) {
    if (font.prewarmCalls[i].styleMask == styleMask) return &font.prewarmCalls[i];
  }
  return nullptr;
}

}  // namespace

void* operator new(const size_t size) {
  if (countHeapAllocations) heapAllocationCount++;
  if (void* allocation = std::malloc(size)) return allocation;
  throw std::bad_alloc();
}

void operator delete(void* allocation) noexcept { std::free(allocation); }

void operator delete(void* allocation, size_t) noexcept { std::free(allocation); }

TEST(FontCacheManagerTest, PrewarmScopeBatchesEachFontAndResolvedStyleSeparately) {
  SdCardFont readerFont;
  SdCardFont fallbackFont;
  const std::map<int, EpdFontFamily> noBuiltinFonts;
  const std::map<int, SdCardFont*> sdFonts{{-17, &readerFont}, {23, &fallbackFont}};
  FontCacheManager manager(noBuiltinFonts, sdFonts, kNoTtfFonts);

  auto scope = manager.createPrewarmScope();
  manager.recordText("A", -17, EpdFontFamily::REGULAR);
  manager.recordText("B", -17, EpdFontFamily::BOLD);
  manager.recordText("C", 23, EpdFontFamily::REGULAR);
  scope.endScanAndPrewarm();

  ASSERT_EQ(2, readerFont.prewarmCallCount);
  const auto* regularCall = findCall(readerFont, 0x01);
  ASSERT_NE(nullptr, regularCall);
  EXPECT_STREQ("A", regularCall->text);
  EXPECT_FALSE(regularCall->accumulate);
  const auto* boldCall = findCall(readerFont, 0x02);
  ASSERT_NE(nullptr, boldCall);
  EXPECT_STREQ("B", boldCall->text);
  EXPECT_FALSE(boldCall->accumulate);

  ASSERT_EQ(1, fallbackFont.prewarmCallCount);
  EXPECT_STREQ("C", fallbackFont.prewarmCalls[0].text);
  EXPECT_EQ(0x01, fallbackFont.prewarmCalls[0].styleMask);
}

TEST(FontCacheManagerTest, PrewarmScopeMergesStylesThatResolveToTheSameSdFontData) {
  SdCardFont font;
  font.resolvedStyles[EpdFontFamily::BOLD] = EpdFontFamily::REGULAR;
  const std::map<int, EpdFontFamily> noBuiltinFonts;
  const std::map<int, SdCardFont*> sdFonts{{7, &font}};
  FontCacheManager manager(noBuiltinFonts, sdFonts, kNoTtfFonts);

  auto scope = manager.createPrewarmScope();
  manager.recordText("A", 7, EpdFontFamily::REGULAR);
  manager.recordText("B", 7, EpdFontFamily::BOLD);
  scope.endScanAndPrewarm();

  ASSERT_EQ(1, font.prewarmCallCount);
  EXPECT_STREQ("AB", font.prewarmCalls[0].text);
  EXPECT_EQ(0x01, font.prewarmCalls[0].styleMask);
}

TEST(FontCacheManagerTest, PrewarmScopePreservesUniqueMultibyteCodepoints) {
  SdCardFont font;
  const std::map<int, EpdFontFamily> noBuiltinFonts;
  const std::map<int, SdCardFont*> sdFonts{{7, &font}};
  FontCacheManager manager(noBuiltinFonts, sdFonts, kNoTtfFonts);

  auto scope = manager.createPrewarmScope();
  manager.recordText("\xC3\xA9\xE4\xB8\xAD\xF0\x9F\x98\x80\xC3\xA9", 7, EpdFontFamily::REGULAR);
  scope.endScanAndPrewarm();

  ASSERT_EQ(1, font.prewarmCallCount);
  EXPECT_STREQ("\xC3\xA9\xE4\xB8\xAD\xF0\x9F\x98\x80", font.prewarmCalls[0].text);
}

TEST(FontCacheManagerTest, PrewarmScanDoesNotAllocateHeapMemory) {
  SdCardFont font;
  const std::map<int, EpdFontFamily> noBuiltinFonts;
  const std::map<int, SdCardFont*> sdFonts{{7, &font}};
  FontCacheManager manager(noBuiltinFonts, sdFonts, kNoTtfFonts);

  heapAllocationCount = 0;
  countHeapAllocations = true;
  auto scope = manager.createPrewarmScope();
  manager.recordText("Repeated text: \xC3\xA9 \xE4\xB8\xAD \xF0\x9F\x98\x80", 7, EpdFontFamily::REGULAR);
  scope.endScanAndPrewarm();
  countHeapAllocations = false;

  EXPECT_EQ(0U, heapAllocationCount);
}

TEST(FontCacheManagerTest, IncrementalPrewarmRequestsAccumulation) {
  SdCardFont font;
  const std::map<int, EpdFontFamily> noBuiltinFonts;
  const std::map<int, SdCardFont*> sdFonts{{7, &font}};
  FontCacheManager manager(noBuiltinFonts, sdFonts, kNoTtfFonts);
  manager.prewarmCache(7, "title", 1);
  ASSERT_EQ(1, font.prewarmCallCount);
  EXPECT_TRUE(font.prewarmCalls[0].accumulate);
}

TEST(FontCacheManagerTest, ReleaseCallbackFiresOnReleaseSdFontCaches) {
  const std::map<int, EpdFontFamily> noBuiltinFonts;
  const std::map<int, SdCardFont*> noSdFonts;
  FontCacheManager manager(noBuiltinFonts, noSdFonts, kNoTtfFonts);

  int callbackCallCount = 0;
  manager.setReleaseCallback([](void* ctx) { (*static_cast<int*>(ctx))++; }, &callbackCallCount);

  manager.releaseSdFontCaches();
  EXPECT_EQ(1, callbackCallCount);
}

TEST(FontCacheManagerTest, OtherFontsReceiveTheOriginalApostrophe) {
  SdCardFont readerFont;
  const EpdFontData data;
  const std::map<int, EpdFontFamily> fonts{{-17, EpdFontFamily(&data, nullptr, nullptr, nullptr)}};
  const std::map<int, SdCardFont*> sdFonts{{-17, &readerFont}};
  FontCacheManager manager(fonts, sdFonts, kNoTtfFonts);
  const auto saved = bookPunctuation::style;
  bookPunctuation::style = bookPunctuation::Style::Chinese;
  auto scope = manager.createPrewarmScope();
  manager.recordText("It’s", -17, EpdFontFamily::REGULAR);
  EXPECT_TRUE(scope.endScanAndPrewarm());
  bookPunctuation::style = saved;
  ASSERT_EQ(1, readerFont.prewarmCallCount);
  EXPECT_NE(nullptr, std::strstr(readerFont.prewarmCalls[0].text, "’"));
}

TEST(FontCacheManagerTest, IdleLookaheadDefaultsToOneForNonTtfFonts) {
  const std::map<int, EpdFontFamily> noBuiltinFonts;
  const std::map<int, SdCardFont*> noSdFonts;
  FontCacheManager manager(noBuiltinFonts, noSdFonts, kNoTtfFonts);

  EXPECT_EQ(1, manager.getIdleLookaheadPages(7));
}

TEST(FontCacheManagerTest, PrewarmDistinguishesApostropheFromChineseClosingQuote) {
  EpdFontData data;
  int calls = 0;
  data.glyphMissCtx = &calls;
  data.metricsHandler = true;
  data.prewarmHandler = [](void* context, const char* text) {
    ++*static_cast<int*>(context);
    bool closed = false, apostrophe = false;
    const auto* cursor = reinterpret_cast<const unsigned char*>(text);
    while (const auto cp = utf8NextCodepoint(&cursor)) {
      closed |= cp == U'’';
      apostrophe |= cp == bookPunctuation::APOSTROPHE;
    }
    EXPECT_TRUE(closed);
    EXPECT_TRUE(apostrophe);
  };
  const std::map<int, EpdFontFamily> fonts{{5, EpdFontFamily(&data, nullptr, nullptr, nullptr)}};
  const std::map<int, SdCardFont*> noSdFonts;
  FontCacheManager manager(fonts, noSdFonts, kNoTtfFonts);
  const auto saved = bookPunctuation::style;
  bookPunctuation::style = bookPunctuation::Style::Chinese;
  for (const auto text : {"‘It’s’", "‘文’ McDonald’s"}) {
    auto scope = manager.createPrewarmScope();
    manager.recordText(text, 5, EpdFontFamily::REGULAR);
    EXPECT_TRUE(scope.endScanAndPrewarm());
  }
  {
    auto scope = manager.createPrewarmScope();
    manager.recordText("’s", 5, EpdFontFamily::REGULAR, {true, false});
    manager.recordText("’", 5, EpdFontFamily::REGULAR);
    EXPECT_TRUE(scope.endScanAndPrewarm());
  }
  bookPunctuation::style = saved;
  EXPECT_EQ(3, calls);
}

TEST(FontCacheManagerTest, BuiltinFontsDrawOnDemandAndKeepGlyphsBetweenPages) {
  EpdFontData data;
  data.prewarmHandler = [](void*, const char* text) {
    EXPECT_NE(std::strchr(text, 'P'), nullptr);
    ++builtinFonts::pagesReserved;
  };
  builtinFonts::pagesBegun = builtinFonts::pagesReserved = builtinFonts::pagesEntered = 0;
  builtinFonts::pagesLeft = builtinFonts::cachesFreed = 0;
  const std::map<int, EpdFontFamily> fonts{{5, EpdFontFamily(&data, nullptr, nullptr, nullptr)}};
  const std::map<int, SdCardFont*> noSdFonts;
  FontCacheManager manager(fonts, noSdFonts, kNoTtfFonts);
  {
    auto scope = manager.createPrewarmScope();
    EXPECT_EQ(1, builtinFonts::pagesEntered);
    manager.recordText("Page", 5, EpdFontFamily::REGULAR);
    manager.recordText("Page", 5, EpdFontFamily::REGULAR);
    EXPECT_TRUE(scope.endScanAndPrewarm());
    EXPECT_EQ(1, builtinFonts::pagesBegun);
    EXPECT_EQ(1, builtinFonts::pagesReserved);
    EXPECT_EQ(4u, builtinFonts::planned);
    EXPECT_EQ(0, builtinFonts::pagesLeft);
  }
  EXPECT_EQ(1, builtinFonts::pagesLeft);
  EXPECT_EQ(0, builtinFonts::cachesFreed);  // The next page starts with this one's glyphs

  manager.releaseSdFontCaches();
  EXPECT_EQ(1, builtinFonts::cachesFreed);
}

TEST(FontCacheManagerTest, CardPacksPrewarmEachStyleAndUseTheSameCache) {
  std::string regularText, boldText;
  const auto note = [](void* out, const char* text) { *static_cast<std::string*>(out) += text; };
  EpdFontData regular, bold;
  regular.glyphMissCtx = &regularText;
  bold.glyphMissCtx = &boldText;
  regular.prewarmHandler = bold.prewarmHandler = note;
  const std::map<int, EpdFontFamily> fonts{{5, EpdFontFamily(&regular, &bold, nullptr, nullptr)}};
  const std::map<int, SdCardFont*> noSdFonts;
  FontCacheManager manager(fonts, noSdFonts, kNoTtfFonts);
  builtinFonts::cachesFreed = 0;
  {
    auto scope = manager.createPrewarmScope();
    manager.recordText("ab", 5, EpdFontFamily::REGULAR);
    manager.recordText("cd", 5, EpdFontFamily::BOLD);
    EXPECT_TRUE(scope.endScanAndPrewarm());
  }
  EXPECT_NE(regularText.find('a'), std::string::npos);
  EXPECT_EQ(regularText.find('c'), std::string::npos);
  EXPECT_NE(boldText.find('d'), std::string::npos);
  manager.releaseSdFontCaches();
  EXPECT_EQ(1, builtinFonts::cachesFreed);
}
