#include <BookPunctuation.h>
#include <BuiltinFonts.h>
#include <DrawnLetters.h>
#include <EpdFont.h>
#include <FontScratch.h>
#include <GfxRenderer/FallbackChoice.h>
#include <HalMemory.h>
#include <gtest/gtest.h>

#include <cstring>
#include <string>
#include <vector>

namespace {
using Style = EpdFontFamily::Style;

class BuiltinFontsTest : public ::testing::Test {
 protected:
  FontScratch scratch;
  void SetUp() override { builtinFonts::setScratch(&scratch); }
  void TearDown() override {
    builtinFonts::endPage();
    builtinFonts::setLanguage({});
    builtinFonts::setScratch(nullptr);
    HalMemory::internalHeap = {};
  }

  // Bitmap bytes of one character, empty when it has none.
  static std::vector<uint8_t> draw(const EpdFontData* data, const uint32_t codepoint) {
    const EpdFont font(data);
    EpdGlyph decoded{};
    const auto* glyph = font.getGlyph(codepoint, decoded);
    if (!glyph) return {};
    const auto* pixels = data->vectorBitmapHandler(data->glyphMissCtx, glyph);
    return pixels ? std::vector<uint8_t>(pixels, pixels + glyph->dataLength) : std::vector<uint8_t>{};
  }
};

// Total darkness of a drawing, in thirds of a pixel.
int ink(const std::vector<uint8_t>& pixels) {
  int total = 0;
  for (unsigned byte : pixels) {
    for (; byte; byte >>= 2) total += byte & 3;
  }
  return total;
}

TEST_F(BuiltinFontsTest, LetterBoundsSurviveGrowthAndClearWithThePixels) {
  DrawnLetters cache;
  DrawnLetters::Bounds box{};
  const uint8_t pixels[] = {0xa3, 0x5c};
  ASSERT_TRUE(cache.add(DrawnLetters::MAX_KEY, pixels, sizeof(pixels), {127, 127, -128, 127}));
  for (unsigned key = 1; key <= 128; ++key) ASSERT_TRUE(cache.add(key, pixels, sizeof(pixels), {3, 2, -1, 2}));
  ASSERT_TRUE(cache.bounds(DrawnLetters::MAX_KEY, box));
  EXPECT_EQ(box.width, 127);
  EXPECT_EQ(box.height, 127);
  EXPECT_EQ(box.left, -128);
  EXPECT_EQ(box.top, 127);
  ASSERT_TRUE(cache.bounds(7, box));
  EXPECT_EQ(box.left, -1);
  EXPECT_EQ(box.top, 2);
  ASSERT_TRUE(cache.add(129, pixels, sizeof(pixels), {128, 1, 0, 0}));
  EXPECT_FALSE(cache.bounds(129, box));
  ASSERT_NE(cache.find(129), nullptr);
  EXPECT_EQ(cache.find(129)[0], pixels[0]);
  EXPECT_FALSE(cache.add(DrawnLetters::MAX_KEY + 1, pixels, sizeof(pixels), {}));
  cache.clear();
  EXPECT_FALSE(cache.bounds(7, box));
  EXPECT_EQ(cache.find(DrawnLetters::MAX_KEY), nullptr);
}

TEST_F(BuiltinFontsTest, EverySizeAndStyleDrawsLetters) {
  for (const bool serif : {false, true}) {
    int previousHeight = 0;
    for (uint8_t points = builtinFonts::MIN_POINT_SIZE; points <= builtinFonts::MAX_POINT_SIZE; ++points) {
      const auto family = builtinFonts::readerFamily(serif, points);
      for (const Style style :
           {EpdFontFamily::REGULAR, EpdFontFamily::BOLD, EpdFontFamily::ITALIC, EpdFontFamily::BOLD_ITALIC}) {
        const auto* data = family.getData(style);
        ASSERT_TRUE(builtinFonts::isBuiltin(data));
        for (const uint32_t cp : {0x41u, 0x67u, 0xE9u, 0x416u, 0x3A9u}) {
          EXPECT_FALSE(draw(data, cp).empty()) << serif << " " << int(points) << " " << int(style) << " " << cp;
        }
      }
      const auto* regular = family.getData(EpdFontFamily::REGULAR);
      EXPECT_GT(regular->advanceY, previousHeight);
      previousHeight = regular->advanceY;
      EXPECT_NE(draw(regular, 'g'), draw(family.getData(EpdFontFamily::BOLD), 'g'));
    }
  }
  // Without Serif, both choices draw Sans.
  EXPECT_EQ(draw(builtinFonts::readerFamily(false, 14).getData(EpdFontFamily::REGULAR), 'g') !=
                draw(builtinFonts::readerFamily(true, 14).getData(EpdFontFamily::REGULAR), 'g'),
            builtinFonts::HAS_SERIF);
}

TEST_F(BuiltinFontsTest, SerifFiguresAndSharedScriptsSurviveFamilySwitches) {
  const auto check = [](const EpdFontFamily& sans, const EpdFontFamily& serif, const Style style) {
    const auto* a = sans.getData(style);
    const auto* b = serif.getData(style);
    ASSERT_EQ(a != b, builtinFonts::HAS_SERIF);
    for (unsigned cp = ' '; cp <= '~'; ++cp) {
      ASSERT_EQ(EpdFont(a).getAdvance(cp), EpdFont(b).getAdvance(cp)) << cp;
      if (cp != ' ') ASSERT_GT(ink(draw(b, cp)), 0) << cp;
    }
    for (unsigned cp = '0'; cp <= '9'; ++cp) {
      const auto first = draw(b, cp);
      EXPECT_EQ(first != draw(a, cp), builtinFonts::HAS_SERIF) << cp;
      EXPECT_EQ(draw(b, cp), first) << cp;
    }
    for (const unsigned cp : {0xC5u, 0xE9u, 0xF1u, 0x141u, 0x17Eu, 0x18Fu, 0x219u, 0x259u, 0x1EA5u, 0x1EEAu}) {
      const auto letter = draw(b, cp);
      EXPECT_GT(ink(letter), 0) << cp;
      EXPECT_EQ(letter != draw(a, cp), builtinFonts::HAS_SERIF) << cp;
      EXPECT_EQ(EpdFont(a).getAdvance(cp), EpdFont(b).getAdvance(cp)) << cp;
    }
    for (const unsigned cp : {0x5D0u, 0xFE8Eu, 0x3042u, 0x9AA8u, 0xAC00u, 0xD7A3u}) {
      const auto first = draw(a, cp);
      ASSERT_FALSE(first.empty()) << cp;
      EXPECT_EQ(draw(b, cp), first) << cp;
    }
  };
  builtinFonts::beginPage();
  for (const Style style :
       {EpdFontFamily::REGULAR, EpdFontFamily::BOLD, EpdFontFamily::ITALIC, EpdFontFamily::BOLD_ITALIC}) {
    check(builtinFonts::readerFamily(false, 14), builtinFonts::readerFamily(true, 14), style);
  }
  for (const Style style : {EpdFontFamily::REGULAR, EpdFontFamily::BOLD}) {
    check(builtinFonts::uiFamily(false, 10), builtinFonts::uiFamily(true, 10), style);
    check(builtinFonts::scaledUiFamily(false, 15), builtinFonts::scaledUiFamily(true, 15), style);
  }
}

TEST_F(BuiltinFontsTest, GlyphsMatchWithAndWithoutWorkingMemory) {
  const auto* data = builtinFonts::readerFamily(false, 15).getData(EpdFontFamily::REGULAR);
  for (const uint32_t cp : {0x51u, 0x6587u, 0xAC01u, 0x915u, 0x623u, 0x2474u, 0x3220u, 0x282E2u}) {
    builtinFonts::setScratch(&scratch);
    builtinFonts::beginPage();
    const auto drawn = draw(data, cp);
    ASSERT_FALSE(drawn.empty()) << cp;
    EXPECT_EQ(draw(data, cp), drawn) << cp;  // from the cache
    builtinFonts::endPage();
    HalMemory::internalHeap = {40000, 20000};  // Too little for the cache
    builtinFonts::beginPage();
    EXPECT_EQ(draw(data, cp), drawn) << cp;
    builtinFonts::endPage();
    HalMemory::internalHeap = {};
    builtinFonts::setScratch(nullptr);
    EXPECT_EQ(draw(data, cp), drawn) << cp;
  }
}

TEST_F(BuiltinFontsTest, DrawsPronunciations) {
  // Every IPA letter, stress mark and tone, as dictionaries print them.
  const auto family = builtinFonts::readerFamily(false, 14);
  for (const auto* data :
       {family.getData(EpdFontFamily::REGULAR), family.getData(EpdFontFamily::BOLD),
        family.getData(EpdFontFamily::ITALIC), builtinFonts::uiFamily(false, 10).getData(EpdFontFamily::REGULAR)}) {
    const EpdFont font(data);
    for (uint32_t cp = 0x250; cp < 0x300; ++cp) {
      EXPECT_TRUE(font.hasCodepoint(cp)) << std::hex << cp;
      EXPECT_FALSE(draw(data, cp).empty()) << std::hex << cp;
    }
    for (const uint32_t cp : {0xE6u, 0xF0u, 0x14Bu, 0x3B8u, 0x3B2u, 0x3C7u, 0x361u, 0x329u, 0x1D4Au, 0x1D7Bu}) {
      EXPECT_TRUE(font.hasCodepoint(cp)) << std::hex << cp;
    }
  }
}

TEST_F(BuiltinFontsTest, CachedPhoneticLettersKeepTheirWeight) {
  const auto family = builtinFonts::readerFamily(false, 10);
  const auto* menu = builtinFonts::uiFamily(false, 10).getData(EpdFontFamily::REGULAR);
  const auto* regular = family.getData(EpdFontFamily::REGULAR);
  const auto* bold = family.getData(EpdFontFamily::BOLD);
  std::vector<std::vector<uint8_t>> plain;
  for (const auto* data : {regular, bold, menu}) plain.push_back(draw(data, 0x283));
  builtinFonts::beginPage();
  for (int pass = 0; pass < 2; ++pass) {
    EXPECT_EQ(draw(regular, 0x283), plain[0]);
    EXPECT_EQ(draw(bold, 0x283), plain[1]);
    EXPECT_EQ(draw(menu, 0x283), plain[2]);
  }
  EXPECT_NE(plain[0], plain[1]);
}

TEST_F(BuiltinFontsTest, BoldHanIsForGrayBookTextOnly) {
  const auto book = builtinFonts::readerFamily(false, 10);
  const auto* regular = book.getData(Style::REGULAR);
  const auto* bold = book.getData(Style::BOLD);
  const auto* menu = builtinFonts::uiFamily(false, 10).getData(Style::BOLD);
  const auto* scaled = builtinFonts::scaledUiFamily(false, 15).getData(Style::BOLD);
  const auto ordinary = draw(regular, U'中');
  const auto title = draw(menu, U'中');
  const auto large = draw(scaled, U'中');
  ASSERT_FALSE(ordinary.empty());
  EXPECT_EQ(draw(bold, U'中'), ordinary);
  EXPECT_EQ(book.getAdvance(U'中'), book.getAdvance(U'中', Style::BOLD));

  builtinFonts::enterPage();
  builtinFonts::prepareGrayPage(false);
  builtinFonts::beginPage();
  EXPECT_EQ(draw(regular, U'中'), ordinary);
  const auto heavy = draw(bold, U'中');
  EXPECT_GT(ink(heavy), ink(ordinary));
  EXPECT_EQ(draw(book.getData(Style::BOLD_ITALIC), U'中'), heavy);
  EXPECT_EQ(draw(book.getData(Style::ITALIC), U'中'), ordinary);
  EXPECT_EQ(draw(menu, U'中'), title);
  EXPECT_EQ(draw(scaled, U'中'), large);
  for (const auto cp : {U'か', U'が', U'カ', U'パ', U'ー', U'ㇰ', U'ｶ'}) {
    const auto normal = draw(regular, cp);
    const auto kana = draw(bold, cp);
    EXPECT_GT(ink(kana), ink(normal)) << std::hex << uint32_t(cp);
    EXPECT_EQ(draw(book.getData(Style::BOLD_ITALIC), cp), kana);
    EXPECT_EQ(book.getAdvance(cp), book.getAdvance(cp, Style::BOLD));
    EXPECT_EQ(draw(regular, cp), normal);
  }
  EXPECT_EQ(draw(regular, U'。'), draw(bold, U'。'));
  EXPECT_EQ(draw(regular, U'한'), draw(bold, U'한'));
  const auto simplified = draw(bold, U'骨');
  {
    const builtinFonts::LanguageScope language("ja");
    EXPECT_NE(draw(bold, U'骨'), simplified);
  }
  EXPECT_TRUE(builtinFonts::finishGrayPage(true));
  builtinFonts::leavePage();
  builtinFonts::enterPage();
  builtinFonts::prepareGrayPage(true);
  builtinFonts::beginPage();
  EXPECT_EQ(draw(bold, U'骨'), simplified);
  EXPECT_EQ(draw(bold, U'中'), heavy);
  EXPECT_EQ(draw(regular, U'中'), ordinary);
  // Even a cache hit must request a redraw if allocating the gray planes fails.
  EXPECT_TRUE(builtinFonts::finishGrayPage(false));
  EXPECT_EQ(draw(bold, U'中'), ordinary);
  EXPECT_FALSE(builtinFonts::finishGrayPage(false));
  builtinFonts::leavePage();
  EXPECT_EQ(draw(bold, U'中'), ordinary);

  builtinFonts::endPage();
  HalMemory::internalHeap.freeBytes = 0;
  builtinFonts::setScratch(nullptr);
  builtinFonts::enterPage();
  builtinFonts::prepareGrayPage(false);
  builtinFonts::beginPage();
  EXPECT_EQ(draw(bold, U'中'), heavy);
  builtinFonts::leavePage();
}

TEST_F(BuiltinFontsTest, FullHanCacheSurvivesOnlyForAPackedPageWithMemoryToSpare) {
  const auto* data = builtinFonts::readerFamily(false, 14).getData(Style::BOLD);
  auto check = [&](bool packed, HalMemory::Heap heap, bool retained) {
    builtinFonts::enterPage();
    builtinFonts::prepareGrayPage(false);
    builtinFonts::beginPage();
    unsigned count = 0;
    for (uint32_t cp = 0x4E00; cp < 0x5200 && count < 140; ++cp) {
      if (!draw(data, cp).empty()) ++count;
    }
    EXPECT_EQ(count, 140u);  // More than the 128 cache slots.
    if (packed) EXPECT_TRUE(builtinFonts::finishGrayPage(true));
    HalMemory::internalHeap = heap;
    builtinFonts::leavePage();
    HalMemory::internalHeap = {};
    builtinFonts::enterPage();
    builtinFonts::prepareGrayPage(packed);
    builtinFonts::beginPage();
    const auto before = HalMemory::heapChecks;
    EXPECT_FALSE(draw(data, U'中').empty());
    // Only a new allocation checks the heap on the first draw.
    EXPECT_EQ(before == HalMemory::heapChecks, retained);
    builtinFonts::leavePage();
    builtinFonts::endPage();
  };
  check(true, {}, true);
  check(false, {}, false);
  check(true, {builtinFonts::MENU_RESERVE - 1, 20000}, false);
  check(true, {100000, 16383}, false);
}

TEST_F(BuiltinFontsTest, HanFollowsTheBookLanguage) {
  const auto* data = builtinFonts::readerFamily(false, 14).getData(EpdFontFamily::REGULAR);
  builtinFonts::beginPage();
  const auto simplified = draw(data, 0x76F4);
  builtinFonts::setLanguage("ja-JP");
  const auto japanese = draw(data, 0x76F4);
  EXPECT_NE(simplified, japanese);
  builtinFonts::setLanguage("ko");
  EXPECT_EQ(draw(data, 0x76F4), japanese);
  builtinFonts::setLanguage({});
  EXPECT_EQ(draw(data, 0x76F4), simplified);
}

TEST_F(BuiltinFontsTest, SectionHintUsesTraditionalDrawingsWithoutChangingQuoteWidths) {
  const auto* data = builtinFonts::readerFamily(false, 14).getData(Style::REGULAR);
  const EpdFont font(data);
  builtinFonts::beginPage();
  for (const auto cp : {U'骨', U'，', U'。'}) {
    builtinFonts::setLanguage("zh-TW");
    const auto traditional = draw(data, cp);
    builtinFonts::setLanguage("en");
    const auto width = font.getAdvance(U'’');
    EXPECT_NE(draw(data, cp), traditional);
    builtinFonts::setLanguage("en", true);
    EXPECT_EQ(draw(data, cp), traditional);
    EXPECT_EQ(font.getAdvance(U'’'), width);
    builtinFonts::setLanguage("zh", true);
    EXPECT_EQ(draw(data, cp), traditional);
    EXPECT_EQ(font.getAdvance(U'’'), font.getAdvance(U'中'));
  }
}

TEST_F(BuiltinFontsTest, TitlesOutsideABookFollowTheirLanguage) {
  const auto* data = builtinFonts::uiFamily(false, 12).getData(EpdFontFamily::REGULAR);
  for (const uint32_t cp : {0x76F4u, 0x9AA8u, 0x4EE4u}) {
    const auto simplified = draw(data, cp);
    {
      const builtinFonts::LanguageScope language("ja");
      EXPECT_NE(draw(data, cp), simplified) << std::hex << cp;
    }
    EXPECT_EQ(draw(data, cp), simplified) << std::hex << cp;
  }
}

TEST_F(BuiltinFontsTest, DrawsTheSignsOfJapanesePrint) {
  const auto* data = builtinFonts::readerFamily(false, 14).getData(EpdFontFamily::REGULAR);
  const EpdFont font(data);
  for (const uint32_t cp : {0x5861u, 0x9830u, 0x20B9Fu, 0x2606u, 0x2605u, 0x25CBu, 0x25CFu, 0x25CEu, 0x2460u, 0x2473u,
                            0x2161u, 0x2170u, 0x2103u, 0x3231u, 0x3349u, 0x266Au, 0xFFE5u}) {
    EXPECT_TRUE(font.hasCodepoint(cp)) << std::hex << cp;
    EXPECT_FALSE(draw(data, cp).empty()) << std::hex << cp;
    EXPECT_NE(draw(data, cp), draw(data, 0xFFFD)) << std::hex << cp;
  }
  // The neighbors of the added kanji keep their own drawings.
  for (const uint32_t cp : {0x585Eu, 0x586Bu, 0x982Du, 0x9838u}) EXPECT_TRUE(font.hasCodepoint(cp)) << std::hex << cp;
}

TEST_F(BuiltinFontsTest, DialogueMarkersDrawBothSides) {
  for (const auto* data : {builtinFonts::readerFamily(false, 8).getData(Style::REGULAR),
                           builtinFonts::readerFamily(false, 14).getData(Style::BOLD),
                           builtinFonts::readerFamily(false, 22).getData(Style::ITALIC)}) {
    const EpdFont font(data);
    for (const auto* pair : {U"⌜⌟", U"«»", U"⧚⧛", U"◁▷", U"◸◿", U"∴∵"}) {
      for (const uint32_t cp : {pair[0], pair[1]}) {
        EXPECT_TRUE(font.hasCodepoint(cp)) << std::hex << cp;
        const auto pixels = draw(data, cp);
        EXPECT_GT(ink(pixels), 0) << std::hex << cp;
        EXPECT_NE(pixels, draw(data, 0xFFFD)) << std::hex << cp;
      }
      EXPECT_NE(draw(data, pair[0]), draw(data, pair[1]));
    }
  }
}

TEST_F(BuiltinFontsTest, CantoneseTaiwaneseAndChineseListsHaveDrawings) {
  constexpr auto sample =
      U"佢哋喺嘅咗祂啲嘢冇嚟咁啱嗰瞓攞搵喎啫啩噉嘥噃嗱嘜噏冚冧嗮攰掹餸摷揼孭諗靚噚唞搣揾嚿燶咇奀㗎𠵱𨋢㖞𠺘㨃𥄫"
      U"糬粿粄焿鑊摳誒齁跩尪囧鈺瑋瑄瀅堃喆鋐驊湳";
  for (const char* language : {"yue-HK", "zh-Hant", "zh-CN"}) {
    const builtinFonts::LanguageScope scope(language);
    for (const auto* data : {builtinFonts::readerFamily(false, 14).getData(Style::REGULAR),
                             builtinFonts::uiFamily(true, 10).getData(Style::BOLD)}) {
      const EpdFont font(data);
      const auto replacement = draw(data, 0xFFFD);
      const auto check = [&](uint32_t cp) {
        ASSERT_TRUE(font.hasCodepoint(cp)) << std::hex << cp;
        EXPECT_EQ(font.getAdvance(cp), font.getAdvance(U'中')) << std::hex << cp;
        const auto pixels = draw(data, cp);
        EXPECT_GT(ink(pixels), 0) << std::hex << cp;
        EXPECT_NE(pixels, replacement) << std::hex << cp;
      };
      for (auto p = sample; *p; ++p) check(*p);
      for (unsigned cp = 0x2474; cp <= 0x2487; ++cp) check(cp);
      for (unsigned cp = 0x3220; cp <= 0x3229; ++cp) check(cp);
    }
  }
}

TEST_F(BuiltinFontsTest, ChineseQuotesAndWordApostrophesShareAPage) {
  builtinFonts::beginPage();
  constexpr auto apostrophe = bookPunctuation::APOSTROPHE;
  for (const bool family : {false, true}) {
    const auto book = builtinFonts::readerFamily(family, 14);
    for (const auto style : {Style::REGULAR, Style::BOLD, Style::ITALIC, Style::BOLD_ITALIC}) {
      const EpdFont font(book.getData(style));
      const auto width = [&](const char* text) {
        int w, h;
        font.getTextDimensions(text, &w, &h);
        return w;
      };
      const auto latin = draw(font.data, U'’');
      const int advance = font.getAdvance(U'’');
      const auto before = font.getKerning('A', U'’'), after = font.getKerning(U'’', 'A');
      for (const auto text :
           {"It’s", "McDonald’s", "l’été", "A’B", "office’s", "fi’s", "Tiếng’Việt", "Gəncə’s", "ə’r"}) {
        const int expected = width(text);
        const builtinFonts::LanguageScope scope("zh-Hant");
        EXPECT_EQ(width(text), expected) << text;
        EXPECT_EQ(font.getAdvance(U'’'), font.getAdvance(U'中'));
        EXPECT_EQ(font.getAdvance(apostrophe), advance);
        EXPECT_EQ(font.getKerning('A', apostrophe), before);
        EXPECT_EQ(font.getKerning(apostrophe, 'A'), after);
        EXPECT_EQ(draw(font.data, apostrophe), latin);
        EXPECT_EQ(font.getAdvance(U'’'), font.getAdvance(U'中'));
      }
      const builtinFonts::LanguageScope scope("zh");
      EXPECT_GT(width("‘It’s’"), width("It’s") + 29);
      EXPECT_GT(width("A’中"), width("A'中"));
      EXPECT_GT(width("中’A"), width("中'A"));
      EXPECT_GT(width("1’2"), width("1'2"));
      EXPECT_GT(width("A’×"), width("A'×"));
      EXPECT_GT(width("÷’A"), width("÷'A"));
      EXPECT_GT(width("A’ B"), width("A' B"));
    }
  }
}

TEST_F(BuiltinFontsTest, OnlyChineseUsesFullWidthCurlyQuotes) {
  builtinFonts::beginPage();
  for (const bool serif : {false, true}) {
    for (const Style style : {Style::REGULAR, Style::BOLD, Style::ITALIC, Style::BOLD_ITALIC}) {
      const EpdFont font(builtinFonts::readerFamily(serif, 14).getData(style));
      const auto width = font.getAdvance(U'中');
      const auto apostrophe = font.getAdvance('\'');
      const auto latinOpen = font.getAdvance(U'‘'), latinClose = font.getAdvance(U'’');
      const auto latinDouble = font.getAdvance(U'“');
      const auto singleKern = font.getKerning(U'‘', 'A'), doubleKern = font.getKerning(U'“', 'A');
      EXPECT_LT(latinOpen, width);
      EXPECT_LT(latinClose, width);
      EXPECT_LT(latinDouble, width);
      for (const char* language : {"zh", "zh-Hans", "ZH_hANT", "cmn-TW", "yue-HK"}) {
        const builtinFonts::LanguageScope scope(language);
        EXPECT_EQ(font.getAdvance('\''), apostrophe);
        for (const auto cp : {U'‘', U'’', U'“', U'”'}) {
          EXPECT_EQ(font.getAdvance(cp), width) << language << " " << std::hex << uint32_t(cp);
          EXPECT_EQ(font.getKerning(cp, 'A'), 0);
          EXPECT_EQ(font.getKerning('A', cp), 0);
        }
        const auto opening = draw(font.data, U'‘'), closing = draw(font.data, U'’');
        const auto doubleOpen = draw(font.data, U'“'), doubleClose = draw(font.data, U'”');
        EXPECT_GT(ink(opening), 0);
        EXPECT_GT(ink(closing), 0);
        EXPECT_NE(opening, closing);
        EXPECT_NE(doubleOpen, doubleClose);
        EXPECT_LT(ink(opening), ink(doubleOpen));
        EXPECT_LT(ink(closing), ink(doubleClose));
      }
      for (const char* language : {"", "en", "ja", "ko-KR", "zho"}) {
        const builtinFonts::LanguageScope scope(language);
        EXPECT_EQ(font.getAdvance(U'‘'), latinOpen) << language;
        EXPECT_EQ(font.getAdvance(U'’'), latinClose) << language;
        EXPECT_EQ(font.getAdvance(U'“'), latinDouble) << language;
        EXPECT_EQ(font.getKerning(U'‘', 'A'), singleKern) << language;
        EXPECT_EQ(font.getKerning(U'“', 'A'), doubleKern) << language;
      }
    }
  }
}

TEST_F(BuiltinFontsTest, ChineseKeepsModifierLettersNarrow) {
  const auto* data = builtinFonts::readerFamily(false, 14).getData(Style::REGULAR);
  const EpdFont font(data);
  builtinFonts::beginPage();
  for (const auto letter : {U'\u02BB', U'\u02BC'}) {
    const auto advance = font.getAdvance(letter);
    const auto pixels = draw(data, letter);
    ASSERT_LT(advance, font.getAdvance(U'中'));
    ASSERT_GT(ink(pixels), 0);
    const builtinFonts::LanguageScope scope("zh");
    EXPECT_EQ(font.getAdvance(letter), advance);
    EXPECT_EQ(draw(data, letter), pixels);
  }
}

TEST_F(BuiltinFontsTest, CjkBooksHaveFullWidthDashesAndEllipses) {
  const auto* data = builtinFonts::readerFamily(false, 14).getData(EpdFontFamily::REGULAR);
  const EpdFont font(data);
  const auto glyph = [&](const uint32_t cp) {
    EpdGlyph decoded{};
    return *font.getGlyph(cp, decoded);
  };
  const auto latinDash = glyph(0x2014), latinDots = glyph(0x2026), kanji = glyph(0x4E00);
  for (const char* language : {"ja", "ja-JP", "zh-Hant", "yue"}) {
    const builtinFonts::LanguageScope scope(language);
    const auto dash = glyph(0x2014), dots = glyph(0x2026);
    EXPECT_EQ(dash.advanceX, kanji.advanceX);
    EXPECT_EQ(dots.advanceX, kanji.advanceX);
    // Edge to edge, so two join.
    EXPECT_EQ(dash.left, 0);
    EXPECT_EQ(dash.width, kanji.advanceX / 16);
    EXPECT_GT(dots.top, latinDots.top * 2);
    EXPECT_FALSE(draw(data, 0x2014).empty());
  }
  for (const char* language : {"", "en", "ko", "jam"}) {
    const builtinFonts::LanguageScope scope(language);
    EXPECT_EQ(glyph(0x2014).advanceX, latinDash.advanceX) << language;
  }
}

TEST_F(BuiltinFontsTest, HanWithoutADrawingLeavesTheCharacterToOtherFonts) {
  const EpdFont font(builtinFonts::readerFamily(false, 14).getData(EpdFontFamily::REGULAR));
  EXPECT_TRUE(font.hasCodepoint(0x4E00));
  EXPECT_TRUE(font.hasCodepoint(0xAC00));
  EXPECT_FALSE(font.hasCodepoint(0x9F98));

  // With no other font it still keeps its place on the line, as a box.
  EpdGlyph decoded{};
  const auto* glyph = font.getGlyph(0x9F98, decoded);
  ASSERT_NE(glyph, nullptr);
  EXPECT_GT(glyph->advanceX, 0);
  EXPECT_FALSE(draw(font.data, 0x9F98).empty());
}

TEST_F(BuiltinFontsTest, KerningAndLigaturesWork) {
  for (const bool serif : {false, true}) {
    const EpdFont font(builtinFonts::readerFamily(serif, 18).getData(EpdFontFamily::REGULAR));
    EXPECT_LT(font.getKerning('A', 'V'), 0);
    EXPECT_EQ(font.getKerning('n', 'n'), 0);
    EXPECT_NE(font.getLigature('f', 'i'), 0u);
  }
}

TEST_F(BuiltinFontsTest, ShapesComplexScripts) {
  const auto* data = builtinFonts::readerFamily(false, 14).getData(EpdFontFamily::REGULAR);
  for (const char* text : {"\u0E19\u0E49\u0E33", "\u0939\u093F\u0928\u094D\u0926\u0940", "\u0B95\u0BCA"}) {
    const bool indic = text[1] != '\xB8';
    if (indic && !FREEINK_NOTO_INDIC) {
      EXPECT_FALSE(EpdFont(data).hasCodepoint(0x0939));
      EXPECT_FALSE(EpdFont(data).hasCodepoint(0x0B95));
      break;
    }
    std::string shaped;
    EXPECT_TRUE(data->shapeHandler(data->glyphMissCtx, text, &shaped)) << text;
    EXPECT_FALSE(shaped.empty());
    EXPECT_NE(shaped, text);
  }
}

TEST_F(BuiltinFontsTest, HebrewPairsFollowVisualOrderAndWeight) {
  for (bool serif : {false, true}) {
    const auto book = builtinFonts::readerFamily(serif, 14);
    // Logical bet-samekh. HarfBuzz moves the bet by -32 or -25 units at 1000 units per em.
    EXPECT_EQ(book.getKerning(0x05E1, 0x05D1, Style::REGULAR), -15);
    EXPECT_EQ(book.getKerning(0x05E1, 0x05D1, Style::BOLD), -12);
    EXPECT_EQ(book.getKerning(0x05E1, 0x05D1, Style::ITALIC), -15);
    EXPECT_EQ(book.getKerning(0x05E1, 0x05D1, Style::BOLD_ITALIC), -12);
    EXPECT_EQ(book.getKerning(0x05D1, 0x05E1), 0);
    EXPECT_EQ(book.getKerning(0x05D1, 'A'), 0);
    EXPECT_EQ(book.getKerning(0x05D1, 0x05B4), 0);
  }
}

TEST_F(BuiltinFontsTest, HebrewTitleBoundsKeepKerningAcrossDagesh) {
  const auto book = builtinFonts::readerFamily(false, 14);
  // Input is already in visual order. The dagesh sits inside bet.
  ASSERT_LT(book.getKerning(0x05D1, 0x05D9), 0);
  int plain, pointed, height;
  book.getTextDimensions("\u05D1\u05D9", &plain, &height);
  book.getTextDimensions("\u05D1\u05BC\u05D9", &pointed, &height);
  EXPECT_EQ(plain, pointed);
}

// Positions HarfBuzz gives with Noto Sans Hebrew and Noto Sans Arabic, in font units from the letter's pen position.
TEST_F(BuiltinFontsTest, PlacesHebrewAndArabicMarksLikeTheFullFonts) {
  struct Placed {
    uint32_t mark;
    int x, y;
  };
  struct Case {
    uint32_t letter;
    Style style;
    std::vector<Placed> marks;
  };
  constexpr uint32_t ALEF = 0x034F;
  const Case cases[] = {
      {0x05E9, Style::REGULAR, {{0x05C1, 539, 0}, {0x05B8, 227, 0}}},                    // shin, shin dot, qamats
      {0x05D1, Style::REGULAR, {{0x05BC, 126, 0}, {0x05B0, 192, 0}}},                    // bet, dagesh, sheva
      {0x05DC, Style::REGULAR, {{0x05B7, 104, 0}, {0x05BD, 152, 0}}},                    // lamed, patah, meteg
      {0x05DA, Style::REGULAR, {{0x05B8, 57, 226}}},                                     // final kaf, qamats
      {0x0628, Style::REGULAR, {{0x0651, 315, -160}, {0x064E, 307, 40}}},                // beh, shadda, fatha
      {0x0628, Style::REGULAR, {{0x064E, 307, 40}, {0x0651, 315, -160}}},                // the vowel typed first
      {0x0628, Style::BOLD, {{0x0651, 330, -113}, {0x064E, 322, 107}}},                  // the same in bold
      {0xFE91, Style::REGULAR, {{0x0650, -35, -191}}},                                   // initial beh, kasra
      {0xFEE0, Style::REGULAR, {{0x0651, -27, 256}, {0x064E, -35, 456}}},                // medial lam
      {0xFEF7, Style::REGULAR, {{0x0652, 284, 256}, {ALEF, 0, 0}, {0x064E, -75, 310}}},  // on lam, on alef
      {0xFEFC, Style::REGULAR, {{ALEF, 0, 0}, {0x064B, -44, 95}}},                       // only on alef
      {0xFEF9, Style::REGULAR, {{0x0651, 240, 256}, {ALEF, 0, 0}, {0x0650, 38, -269}}},  // shadda on lam, kasra on alef
      {0xFEFB, Style::REGULAR, {{0x0651, 240, 256}, {0x064E, 232, 456}}},                // both on lam
  };
  for (const auto& [letter, style, marks] : cases) {
    std::string text;
    for (const auto& placed : marks) utf8AppendCodepoint(placed.mark, text);
    for (const uint8_t points : {8, 14, 22}) {
      const auto* data = builtinFonts::readerFamily(false, points).getData(style);
      const int pixels = (points * 150 + 36) / 72;
      builtinFonts::MarkAnchors anchors(data, letter);
      const auto* rest = reinterpret_cast<const uint8_t*>(text.c_str());
      for (const auto& placed : marks) {
        utf8NextCodepoint(&rest);
        if (placed.mark == ALEF) {
          anchors.toAlef();
          continue;
        }
        int x = 0, y = 0;
        ASSERT_TRUE(anchors.place(placed.mark, data, reinterpret_cast<const char*>(rest), x, y)) << letter;
        EXPECT_NEAR(x, placed.x * pixels / 1000.0, 1.1) << letter << " " << placed.mark << " " << int(points);
        EXPECT_NEAR(y, placed.y * pixels / 1000.0, 1.1) << letter << " " << placed.mark << " " << int(points);
      }
    }
  }
}

TEST_F(BuiltinFontsTest, TellsWhichFontDrawsALetter) {
  const auto builtin = builtinFonts::readerFamily(false, 14);
  EXPECT_TRUE(builtinFonts::isBuiltin(builtin.getDataFor(0xFEFB, Style::REGULAR)));
  const EpdUnicodeInterval latin[] = {{'a', 'z', 0}};
  EpdFontData data{};
  data.intervals = latin;
  data.intervalCount = 1;
  const EpdFont font(&data);
  EpdFontFamily family(14, &font);
  EXPECT_FALSE(builtinFonts::isBuiltin(family.getDataFor(0xFEFB, Style::REGULAR)));
  family.setGlyphFallback(&builtin);
  EXPECT_TRUE(builtinFonts::isBuiltin(family.getDataFor(0xFEFB, Style::REGULAR)));
  EXPECT_FALSE(builtinFonts::isBuiltin(family.getDataFor('a', Style::REGULAR)));
}

TEST_F(BuiltinFontsTest, LeavesOtherMarksToTheCaller) {
  const auto* data = builtinFonts::readerFamily(false, 14).getData(Style::REGULAR);
  int x, y;
  EXPECT_FALSE(builtinFonts::MarkAnchors(data, 'e').place(0x0301, data, "", x, y));
  EXPECT_FALSE(builtinFonts::MarkAnchors(data, 0x05D1).place(0x064E, data, "", x, y));
  EXPECT_FALSE(builtinFonts::MarkAnchors(data, 0xFEFC).place(0x05B9, data, "", x, y));
  EXPECT_FALSE(builtinFonts::MarkAnchors(data, 0x05DF).place(0x05B8, data, "", x, y));  // no anchor in Noto
  EpdFontData other{};
  EXPECT_FALSE(builtinFonts::MarkAnchors(&other, 0x05D1).place(0x05B8, &other, "", x, y));
  // A vowel from an SD card font on a letter that font lacks.
  EXPECT_TRUE(builtinFonts::MarkAnchors(data, 0xFB56).place(0x064E, data, "", x, y));
  EXPECT_FALSE(builtinFonts::MarkAnchors(data, 0xFB56).place(0x064E, &other, "", x, y));
  EXPECT_FALSE(builtinFonts::MarkAnchors().place(0x05B8, nullptr, "", x, y));
}

// U+034F only tells the renderer which half of a lam-alef the next marks belong to. The font has a box for it.
TEST_F(BuiltinFontsTest, MeasuresNoInkForTheAlefMarksSign) {
  for (const auto style : {Style::REGULAR, Style::BOLD}) {
    const auto family = builtinFonts::readerFamily(false, 14);
    int width, height, plainWidth, plainHeight;
    family.getTextDimensions("\uFEFB\u034F\u064B", &width, &height, style);
    family.getTextDimensions("\uFEFB\u064B", &plainWidth, &plainHeight, style);
    EXPECT_EQ(width, plainWidth);
    EXPECT_EQ(height, plainHeight);
  }
}

TEST_F(BuiltinFontsTest, MonochromeMenuKerningMovesLettersAfterRounding) {
  for (const bool serif : {false, true}) {
    for (const uint8_t points : {8, 10, 12}) {
      const auto menu = builtinFonts::uiFamily(serif, points);
      for (const Style style : {Style::REGULAR, Style::BOLD}) {
        const EpdFont font(menu.getData(style));
        const auto step = [&](uint32_t a, uint32_t b) {
          return fp4::toPixel(font.getAdvance(a) + menu.getKerning(a, b, style));
        };
        EXPECT_LT(step('A', 'V'), fp4::toPixel(font.getAdvance('A')));
        EXPECT_LT(step('T', 'o'), fp4::toPixel(font.getAdvance('T')));
        if (serif && builtinFonts::HAS_SERIF) EXPECT_GT(step('l', 'l'), fp4::toPixel(font.getAdvance('l')));
        EXPECT_EQ(step('1', '1'), step('4', '4'));
        EXPECT_EQ(step('0', '0'), step('9', '9'));
        EXPECT_EQ(font.getKerning('A', U'中'), 0);
        const EpdFont book(builtinFonts::readerFamily(serif, points).getData(style));
        EXPECT_EQ(book.getKerning('l', 'l'), 0);
      }
    }
  }
}

TEST_F(BuiltinFontsTest, MenuFontsShareLineMetrics) {
  for (const bool serif : {false, true}) {
    EXPECT_EQ(builtinFonts::uiFamily(serif, 8).getData(EpdFontFamily::REGULAR)->advanceY, 20);
    EXPECT_EQ(builtinFonts::uiFamily(serif, 10).getData(EpdFontFamily::REGULAR)->advanceY, 25);
    EXPECT_EQ(builtinFonts::uiFamily(serif, 12).getData(EpdFontFamily::BOLD)->advanceY, 30);
  }
  for (const uint8_t points : {8, 10, 12}) {
    const auto sans = draw(builtinFonts::uiFamily(false, points).getData(EpdFontFamily::REGULAR), 'g');
    const auto serif = draw(builtinFonts::uiFamily(true, points).getData(EpdFontFamily::REGULAR), 'g');
    EXPECT_FALSE(serif.empty());
    EXPECT_EQ(sans != serif, builtinFonts::HAS_SERIF);
  }
}

TEST_F(BuiltinFontsTest, ScaledMenuFontsAreGrayAndHalfAsTallAgain) {
  for (const bool serif : {false, true}) {
    for (const uint8_t points : {8, 10, 12}) {
      const auto family = builtinFonts::scaledUiFamily(serif, points * 3 / 2);
      const auto* regular = family.getData(EpdFontFamily::REGULAR);
      EXPECT_TRUE(regular->is2Bit);
      const auto bookSize = builtinFonts::readerFamily(serif, points * 3 / 2);
      EXPECT_EQ(family.getKerning('A', 'V'), bookSize.getKerning('A', 'V'));
      EXPECT_EQ(family.getKerning('l', 'l'), bookSize.getKerning('l', 'l'));
      const int menuLine = builtinFonts::uiFamily(serif, points).getData(EpdFontFamily::REGULAR)->advanceY;
      EXPECT_EQ(regular->advanceY, (menuLine * 3 + 1) / 2);
      // Heavier than book text, in every script the menus are translated to.
      const auto* book = builtinFonts::readerFamily(serif, points * 3 / 2).getData(EpdFontFamily::REGULAR);
      for (const uint32_t cp : {0x6Cu, 0x67u, 0x416u, 0x5D0u, 0xFE8Eu, 0x259u}) {
        EXPECT_GT(ink(draw(regular, cp)), ink(draw(book, cp)) * 11 / 10) << std::hex << cp;
      }
      if (points > 8) {
        EXPECT_GT(ink(draw(family.getData(EpdFontFamily::BOLD), 'g')), ink(draw(regular, 'g')));
      }
    }
  }
}

TEST_F(BuiltinFontsTest, InstalledFontsDrawTheirOwnCjkTitles) {
  const auto menu = builtinFonts::uiFamily(false, 10);
  const auto drawsWith = [&](const std::vector<EpdUnicodeInterval>& installed, const char* title) {
    EpdFontData data{};
    data.intervals = installed.data();
    data.intervalCount = installed.size();
    const EpdFont font(&data);
    return useFallbackFont(menu, EpdFontFamily(10, &font), title, EpdFontFamily::REGULAR);
  };
  const EpdUnicodeInterval latin{0x20, 0x17F, 0}, marks{0x3000, 0x303F, 0}, kana{0x3040, 0x30FF, 0};
  const EpdUnicodeInterval han{0x4E00, 0x9FFF, 0}, hangul{0xAC00, 0xD7A3, 0};
  ASSERT_TRUE(menu.hasCodepoint(0x4E2D));
  ASSERT_FALSE(menu.hasCodepoint(0x9F98));

  // Common and rare characters alike, so a list keeps one typeface.
  EXPECT_TRUE(drawsWith({latin, marks, kana, han}, "\u4E2D\u6587"));
  EXPECT_TRUE(drawsWith({latin, marks, kana, han}, "\u4E2D\u9F98"));
  EXPECT_TRUE(drawsWith({latin, marks, kana, han}, "\u65E5\u672C\u306E"));
  EXPECT_TRUE(drawsWith({latin, hangul}, "1. \uD55C\uAD6D\uC5B4"));
  // Other text stays with the menu font.
  EXPECT_FALSE(drawsWith({latin, marks, kana, han}, "Caf\u00E9"));
  // So does a title that the installed font would leave holes in.
  EXPECT_FALSE(drawsWith({latin, hangul}, "\u4E2D\u6587"));
  EXPECT_FALSE(drawsWith({latin, marks}, "\u300A\u4E2D\u6587\u300B"));
  EXPECT_FALSE(drawsWith({latin, hangul}, "\u4E2D \uD55C\uAD6D"));
  EXPECT_FALSE(drawsWith({latin, marks, kana, han}, "\u4E2D\u03A9"));
  EXPECT_FALSE(drawsWith({marks, kana, han}, "A\u4E2D"));
  // Both would leave a hole: the font with the rare character is used.
  EXPECT_TRUE(drawsWith({marks, kana, han}, "A\u9F98"));
}
}  // namespace
