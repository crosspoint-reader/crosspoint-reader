#include <BookPunctuation.h>
#include <BuiltinFonts.h>
#include <DrawnLetters.h>
#include <EpdFont.h>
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
  void SetUp() override { ASSERT_TRUE(builtinFonts::begin()); }
  void TearDown() override {
    builtinFonts::endPage();
    builtinFonts::setLanguage({});
    builtinFonts::releaseLetters();
    HalMemory::internalHeap = {};
  }

  static std::vector<uint8_t> draw(const EpdFont* font, uint32_t cp) {
    EpdGlyph decoded{};
    const auto* glyph = font->getGlyph(cp, decoded);
    if (!glyph) return {};
    const auto* pixels = font->data->vectorBitmapHandler(font->context(), glyph);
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

TEST_F(BuiltinFontsTest, KeysSurviveGrowthWithoutConfusingOpenStylesOrLanguage) {
  DrawnLetters cache;
  const unsigned keys[] = {1, 0x80000001, 0x85004e2d, 0xf0001, 0xc2018, 0xffffffff};
  unsigned i = 0;
  for (auto key : keys) {
    auto* block = cache.reserve(key, 3);
    ASSERT_NE(block, nullptr);
    block[2] = ++i;
  }
  for (unsigned j = 1; j < 512; ++j) ASSERT_NE(cache.reserve(0x400000 + j, 13), nullptr);
  for (unsigned k = 0; k < std::size(keys); ++k) {
    ASSERT_NE(cache.find(keys[k]), nullptr);
    EXPECT_EQ(cache.find(keys[k])[2], k + 1);
  }
  EXPECT_EQ(cache.find(0), nullptr);
  cache.clear();
  for (auto key : keys) EXPECT_EQ(cache.find(key), nullptr);
}

TEST_F(BuiltinFontsTest, RetainsTheLastChunkButDoesNotAllocateAnEighthOnC3) {
  DrawnLetters cache;
  cache.nextPage();
  EXPECT_FALSE(cache.warmed());
  for (unsigned i = 1; i <= 7; ++i) {
    ASSERT_TRUE(cache.hasRoom(4000));
    auto* ptr = cache.reserve(i, 4000);
    ASSERT_NE(ptr, nullptr);
    ptr[0] = i;
  }
  EXPECT_TRUE(cache.hasRoom(96));
  EXPECT_FALSE(cache.hasRoom(97));
  ASSERT_NE(cache.reserve(8, 96), nullptr);
  EXPECT_FALSE(cache.hasRoom(1));
  EXPECT_EQ(cache.reserve(9, 1), nullptr);
  EXPECT_TRUE(cache.warmed());
  for (unsigned i = 1; i <= 7; ++i) EXPECT_EQ(cache.find(i)[0], i);
  HalMemory::internalHeap.freeBytes = builtinFonts::PAGE_CACHE_RESERVE;
  EXPECT_TRUE(cache.warmed());
  --HalMemory::internalHeap.freeBytes;
  EXPECT_FALSE(cache.warmed());
}

TEST_F(BuiltinFontsTest, AReusedHeadingDoesNotPreventTheBodyReclaimingThePreviousPage) {
  DrawnLetters cache;
  for (unsigned key = 1; key <= 7; ++key) ASSERT_NE(cache.reserve(key, 4096), nullptr);
  cache.nextPage();
  ASSERT_NE(cache.find(1), nullptr);
  EXPECT_FALSE(cache.hasRoom(1));
  cache.prepare(1, 48, 48 * 400);
  EXPECT_EQ(cache.find(1), nullptr);
  EXPECT_TRUE(cache.hasRoom(49 * 400));
  ASSERT_NE(cache.reserve(8, 4096), nullptr);
  EXPECT_TRUE(cache.warmed());
}

TEST_F(BuiltinFontsTest, OneNewHeadingDoesNotDiscardTheCachedBody) {
  DrawnLetters cache;
  for (unsigned key = 1; key <= 7; ++key) ASSERT_NE(cache.reserve(key, 4096), nullptr);
  cache.nextPage();
  cache.prepare(7, 1, 400);
  EXPECT_FALSE(cache.hasRoom(400));
  for (unsigned key = 1; key <= 7; ++key) ASSERT_NE(cache.find(key), nullptr);
  cache.hit();
  EXPECT_TRUE(cache.warmed());
}

TEST_F(BuiltinFontsTest, WarmingTracksNewAndReusedLettersForTheCurrentPageOnly) {
  const auto face = builtinFonts::readerFamily(FIN_NOTO_SANS, 22);
  const auto* font = face.getFont(EpdFontFamily::REGULAR);
  builtinFonts::enterPage();
  font->prewarm("中文");
  EXPECT_TRUE(builtinFonts::warmedPage());
  builtinFonts::leavePage();
  builtinFonts::enterPage();
  EXPECT_FALSE(builtinFonts::warmedPage());
  font->prewarm("中文");
  EXPECT_TRUE(builtinFonts::warmedPage());
  builtinFonts::leavePage();
  builtinFonts::releaseLetters();
  HalMemory::internalHeap.freeBytes = builtinFonts::PAGE_CACHE_RESERVE;
  builtinFonts::enterPage();
  font->prewarm("中文");
  EXPECT_FALSE(builtinFonts::warmedPage());
  builtinFonts::leavePage();
}

TEST_F(BuiltinFontsTest, ExtendedLatinStaysInTheSelectedFamily) {
  for (unsigned f = 0; f < FIN_FAMILY_COUNT; ++f) {
    const auto menu = builtinFonts::uiFamily(f, 8);
    const auto book = builtinFonts::readerFamily(f, 14);
    for (uint32_t cp = 0x226; cp <= 0x233; ++cp) {
      EXPECT_TRUE(menu.hasCodepoint(cp));
      EXPECT_GT(book.getAdvance(cp), 0);
      EXPECT_FALSE(draw(book.getFont(Style::BOLD_ITALIC), cp).empty());
    }
    EXPECT_NE(draw(menu.getFont(), U'ȳ'), draw(menu.getFont(), U'ỹ'));
    EXPECT_NE(draw(menu.getFont(), U'Ȳ'), draw(menu.getFont(), U'Ỹ'));
    EXPECT_NE(draw(menu.getFont(), U'Ȱ'), draw(menu.getFont(), U'Ȯ'));
  }
}

TEST_F(BuiltinFontsTest, EverySizeAndStyleDrawsLetters) {
  for (uint8_t serif = 0; serif < FIN_FAMILY_COUNT; ++serif) {
    int previousHeight = 0;
    for (uint8_t points = builtinFonts::MIN_POINT_SIZE; points <= builtinFonts::MAX_POINT_SIZE; ++points) {
      const auto family = builtinFonts::readerFamily(serif, points);
      for (const Style style :
           {EpdFontFamily::REGULAR, EpdFontFamily::BOLD, EpdFontFamily::ITALIC, EpdFontFamily::BOLD_ITALIC}) {
        const auto* data = family.getFont(style);
        ASSERT_TRUE(builtinFonts::isNeural(data->data));
        for (const uint32_t cp : {0x41u, 0x67u, 0xE9u, 0x416u, 0x3A9u}) {
          EXPECT_FALSE(draw(data, cp).empty()) << serif << " " << int(points) << " " << int(style) << " " << cp;
        }
      }
      const auto* regular = family.getFont(EpdFontFamily::REGULAR);
      EXPECT_GT(regular->data->advanceY, previousHeight);
      previousHeight = regular->data->advanceY;
      EXPECT_NE(draw(regular, 'g'), draw(family.getFont(EpdFontFamily::BOLD), 'g'));
    }
  }
}

TEST_F(BuiltinFontsTest, FamiliesKeepTheirOwnAdvancesAndDrawings) {
  const auto* sans = builtinFonts::readerFamily(FIN_INTER, 14).getFont();
  const auto* serif = builtinFonts::readerFamily(FIN_LITERATA, 14).getFont();
  ASSERT_NE(sans, serif);
  ASSERT_NE(sans->context(), serif->context());
  EXPECT_NE(sans->getAdvance('A'), serif->getAdvance('A'));
  builtinFonts::beginPage();
  for (unsigned cp = '0'; cp <= '9'; ++cp) {
    auto before = draw(sans, cp);
    EXPECT_NE(draw(serif, cp), before);
    EXPECT_EQ(draw(sans, cp), before);
  }
  for (unsigned cp : {0xC5u, 0xE9u, 0xF1u, 0x141u, 0x17Eu, 0x18Fu, 0x219u, 0x259u, 0x1EA5u, 0x1EEAu, 0x5D0u, 0xFE8Eu,
                      0x3042u, 0x9AA8u, 0xAC00u, 0xD7A3u}) {
    auto before = draw(serif, cp);
    EXPECT_GT(ink(before), 0) << cp;
    EXPECT_GT(ink(draw(sans, cp)), 0) << cp;
    EXPECT_EQ(draw(serif, cp), before);
  }
}

TEST_F(BuiltinFontsTest, GlyphsMatchWithAndWithoutWorkingMemory) {
  const auto* data = builtinFonts::readerFamily(FIN_NOTO_SANS, 15).getFont(EpdFontFamily::REGULAR);
  for (const uint32_t cp : {0x51u, 0x6587u, 0xAC01u, 0x915u, 0x623u, 0x2474u, 0x3220u, 0x282E2u}) {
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
    EXPECT_EQ(draw(data, cp), drawn) << cp;
  }
}

TEST_F(BuiltinFontsTest, DrawsPronunciations) {
  // Every IPA letter, stress mark and tone, as dictionaries print them.
  const auto family = builtinFonts::readerFamily(FIN_NOTO_SANS, 14);
  for (const auto* data : {family.getFont(EpdFontFamily::REGULAR), family.getFont(EpdFontFamily::BOLD),
                           family.getFont(EpdFontFamily::ITALIC),
                           builtinFonts::uiFamily(FIN_NOTO_SANS, 10).getFont(EpdFontFamily::REGULAR)}) {
    const EpdFont font = *data;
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
  const auto family = builtinFonts::readerFamily(FIN_NOTO_SANS, 10);
  const auto* menu = builtinFonts::uiFamily(FIN_NOTO_SANS, 10).getFont(EpdFontFamily::REGULAR);
  const auto* regular = family.getFont(EpdFontFamily::REGULAR);
  const auto* bold = family.getFont(EpdFontFamily::BOLD);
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

TEST_F(BuiltinFontsTest, HanFollowsTheBookLanguage) {
  const auto* data = builtinFonts::readerFamily(FIN_NOTO_SANS, 14).getFont(EpdFontFamily::REGULAR);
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

TEST_F(BuiltinFontsTest, JapaneseBookAndMenuUseLocalFormsWithoutChangingChineseText) {
  builtinFonts::beginPage();
  for (const auto* font : {builtinFonts::readerFamily(FIN_MERRIWEATHER, 14).getFont(Style::REGULAR),
                           builtinFonts::uiFamily(FIN_NOTO_SANS, 12).getFont(Style::BOLD)}) {
    for (const auto cp : {U'幼', U'頃', U'戻', U'切', U'肩', U'房'}) {
      builtinFonts::setLanguage("zh-CN");
      const auto chinese = draw(font, cp);
      builtinFonts::setLanguage("ja-JP");
      const auto japanese = draw(font, cp);
      ASSERT_GT(ink(japanese), 0);
      EXPECT_NE(japanese, chinese) << std::hex << uint32_t(cp);
      builtinFonts::setLanguage("JPN");
      EXPECT_EQ(draw(font, cp), japanese);
      builtinFonts::setLanguage("zh-Hans");
      EXPECT_EQ(draw(font, cp), chinese);
    }
  }
}

TEST_F(BuiltinFontsTest, JapaneseTitleKeepsBoldAcrossKanjiAndKana) {
  const builtinFonts::LanguageScope language("ja");
  for (int pt : {8, 10, 12, 15, 18}) {
    const auto menu = builtinFonts::uiFamily(FIN_NOTO_SANS, pt);
    const auto* bold = menu.getFont(Style::BOLD);
    for (const auto cp : {U'幼', U'い', U'頃', U'に', U'戻', U'る', U'切', U'符', U'を'}) {
      const int regular = ink(draw(menu.getFont(Style::REGULAR), cp));
      ASSERT_GT(regular, 0);
      EXPECT_GT(ink(draw(bold, cp)), regular) << pt << " " << std::hex << uint32_t(cp);
    }
    // In 切符 the first character uses a regional form and the second uses shared strokes.
    EXPECT_GT(ink(draw(bold, U'符')) * 4, ink(draw(bold, U'切')) * 3);
  }
}

TEST_F(BuiltinFontsTest, KoreanSerifFollowsTheFamilyEvenInMixedLanguageText) {
  builtinFonts::beginPage();
  for (const auto cp : {U'가', U'한', U'끝', U'타', U'힣'}) {
    const auto sans = builtinFonts::readerFamily(FIN_NOTO_SANS, 14);
    const auto serif = builtinFonts::readerFamily(FIN_MERRIWEATHER, 14);
    const auto regular = draw(sans.getFont(Style::REGULAR), cp);
    const auto batang = draw(serif.getFont(Style::REGULAR), cp);
    ASSERT_GT(ink(batang), 0);
    EXPECT_NE(regular, batang);
    EXPECT_GT(serif.getAdvance(cp), sans.getAdvance(cp));
    const builtinFonts::LanguageScope language("ko-KR");
    for (uint8_t i = 0; i < FIN_FAMILY_COUNT; ++i) {
      const auto book = builtinFonts::readerFamily(i, 14);
      EXPECT_EQ(draw(book.getFont(Style::REGULAR), cp), i < FIN_LITERATA ? regular : batang);
    }
  }
}

TEST_F(BuiltinFontsTest, TitlesOutsideABookFollowTheirLanguage) {
  const auto* data = builtinFonts::uiFamily(FIN_NOTO_SANS, 12).getFont(EpdFontFamily::REGULAR);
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
  const auto* data = builtinFonts::readerFamily(FIN_NOTO_SANS, 14).getFont(EpdFontFamily::REGULAR);
  const EpdFont font = *data;
  for (const uint32_t cp : {0x5861u, 0x9830u, 0x20B9Fu, 0x2606u, 0x2605u, 0x25CBu, 0x25CFu, 0x25CEu, 0x2460u, 0x2473u,
                            0x2161u, 0x2170u, 0x2103u, 0x3231u, 0x3349u, 0x266Au, 0xFFE5u}) {
    EXPECT_TRUE(font.hasCodepoint(cp)) << std::hex << cp;
    EXPECT_FALSE(draw(data, cp).empty()) << std::hex << cp;
    EXPECT_NE(draw(data, cp), draw(data, 0xFFFD)) << std::hex << cp;
  }
  // The neighbors of the added kanji keep their own drawings.
  for (const uint32_t cp : {0x585Eu, 0x586Bu, 0x982Du, 0x9838u}) EXPECT_TRUE(font.hasCodepoint(cp)) << std::hex << cp;
}

TEST_F(BuiltinFontsTest, WrittenCantoneseAndChineseListsHaveDrawings) {
  constexpr auto sample =
      U"佢哋喺嘅咗祂啲嘢冇嚟咁啱嗰瞓攞搵喎啫啩噉嘥噃嗱嘜噏冚冧嗮攰掹餸摷揼孭諗靚噚唞搣揾嚿燶咇奀㗎𠵱𨋢㖞𠺘㨃𥄫";
  for (const char* language : {"yue-HK", "zh-Hant", "zh-CN"}) {
    const builtinFonts::LanguageScope scope(language);
    for (const auto* data : {builtinFonts::readerFamily(FIN_NOTO_SANS, 14).getFont(Style::REGULAR),
                             builtinFonts::uiFamily(FIN_LITERATA, 10).getFont(Style::BOLD)}) {
      const EpdFont font = *data;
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
  for (uint8_t family = 0; family < FIN_FAMILY_COUNT; ++family) {
    const auto book = builtinFonts::readerFamily(family, 14);
    for (const auto style : {Style::REGULAR, Style::BOLD, Style::ITALIC, Style::BOLD_ITALIC}) {
      const EpdFont& font = *book.getFont(style);
      const auto width = [&](const char* text) {
        int w, h;
        font.getTextDimensions(text, &w, &h);
        return w;
      };
      const auto latin = draw(&font, U'’');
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
        EXPECT_EQ(draw(&font, apostrophe), latin);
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

TEST_F(BuiltinFontsTest, JapaneseBoldIncludesKanjiHiraganaAndKatakana) {
  const builtinFonts::LanguageScope scope("ja-JP");
  builtinFonts::beginPage();
  for (uint8_t family : {FIN_NOTO_SANS, FIN_LITERATA}) {
    for (int pt : {8, 14, 22}) {
      const auto book = builtinFonts::readerFamily(family, pt);
      for (const auto cp : {U'漢', U'字', U'か', U'が', U'カ', U'パ', U'ー'}) {
        const auto normal = draw(book.getFont(Style::REGULAR), cp);
        const auto heavy = draw(book.getFont(Style::BOLD), cp);
        ASSERT_GT(ink(normal), 0);
        EXPECT_GT(ink(heavy), ink(normal)) << pt << " " << std::hex << uint32_t(cp);
        EXPECT_EQ(book.getAdvance(cp), book.getAdvance(cp, Style::BOLD));
        EXPECT_EQ(draw(book.getFont(Style::REGULAR), cp), normal);
      }
    }
  }
}

TEST_F(BuiltinFontsTest, OnlyChineseUsesFullWidthQuotationMarks) {
  builtinFonts::beginPage();
  for (const auto serif : {FIN_INTER, FIN_LITERATA}) {
    for (const Style style : {Style::REGULAR, Style::BOLD, Style::ITALIC, Style::BOLD_ITALIC}) {
      const EpdFont font(*builtinFonts::readerFamily(serif, 14).getFont(style));
      const auto width = font.getAdvance(U'中');
      const auto latin = font.getAdvance(U'“');
      const auto single = font.getAdvance(U'’');
      const auto kern = font.getKerning(U'“', 'A');
      EXPECT_LT(latin, width);
      for (const char* language : {"zh", "zh-Hans", "ZH_hANT", "cmn-TW", "yue-HK"}) {
        const builtinFonts::LanguageScope scope(language);
        EXPECT_EQ(font.getAdvance(U'“'), width) << language;
        EXPECT_EQ(font.getAdvance(U'”'), width) << language;
        EXPECT_EQ(font.getAdvance(U'’'), width);
        EXPECT_EQ(font.getAdvance(U'‘'), width);
        EXPECT_LT(font.getAdvance(U'ʼ'), width);
        EXPECT_LT(font.getAdvance('\''), width);
        EXPECT_EQ(font.getKerning(U'“', 'A'), 0);
        EXPECT_EQ(font.getKerning('A', U'”'), 0);
        const auto opening = draw(&font, U'“');
        const auto closing = draw(&font, U'”');
        EXPECT_GT(ink(opening), 0);
        EXPECT_GT(ink(closing), 0);
        EXPECT_NE(opening, closing);
      }
      for (const char* language : {"", "en", "ja", "ko-KR", "zho"}) {
        const builtinFonts::LanguageScope scope(language);
        EXPECT_EQ(font.getAdvance(U'“'), latin) << language;
        EXPECT_EQ(font.getAdvance(U'’'), single);
        EXPECT_EQ(font.getKerning(U'“', 'A'), kern) << language;
      }
    }
  }
}

TEST_F(BuiltinFontsTest, CjkBooksHaveFullWidthDashesAndEllipses) {
  const auto* data = builtinFonts::readerFamily(FIN_NOTO_SANS, 14).getFont(EpdFontFamily::REGULAR);
  const EpdFont font = *data;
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
  const EpdFont font(*builtinFonts::readerFamily(FIN_NOTO_SANS, 14).getFont(EpdFontFamily::REGULAR));
  EXPECT_TRUE(font.hasCodepoint(0x4E00));
  EXPECT_TRUE(font.hasCodepoint(0xAC00));
  EXPECT_TRUE(font.hasCodepoint(0x9F98));
  EXPECT_FALSE(font.hasCodepoint(0x20000));

  // With no other font it still keeps its place on the line, as a box.
  EpdGlyph decoded{};
  const auto* glyph = font.getGlyph(0x20000, decoded);
  ASSERT_NE(glyph, nullptr);
  EXPECT_GT(glyph->advanceX, 0);
  EXPECT_FALSE(draw(&font, 0x20000).empty());
}

TEST_F(BuiltinFontsTest, KerningAndLigaturesWork) {
  for (const auto serif : {FIN_INTER, FIN_LITERATA}) {
    const EpdFont font(*builtinFonts::readerFamily(serif, 18).getFont(EpdFontFamily::REGULAR));
    EXPECT_LT(font.getKerning('A', 'V'), 0);
    EXPECT_EQ(font.getKerning('n', 'n'), 0);
    if (serif == FIN_LITERATA) {
      EXPECT_EQ(font.getLigature('f', 'i'), 0xfb01u);
      EXPECT_EQ(font.getLigature(0xfb00, 'l'), 0xfb04u);
    } else {
      EXPECT_EQ(font.getLigature('f', 'i'), 0u);
      EXPECT_TRUE(font.hasCodepoint(0xfb01));
    }
  }
}

TEST_F(BuiltinFontsTest, ShapesComplexScripts) {
  const auto* data = builtinFonts::readerFamily(FIN_NOTO_SANS, 14).getFont(EpdFontFamily::REGULAR);
  for (const char* text : {"\u0E19\u0E49\u0E33", "\u0939\u093F\u0928\u094D\u0926\u0940", "\u0B95\u0BCA"}) {
    EXPECT_TRUE(data->hasCodepoint(0x0939));
    EXPECT_TRUE(data->hasCodepoint(0x0B95));
    std::string shaped;
    EXPECT_TRUE(data->data->shapeHandler(data->context(), text, &shaped)) << text;
    EXPECT_FALSE(shaped.empty());
    EXPECT_NE(shaped, text);
  }
}

TEST_F(BuiltinFontsTest, MonochromeMenuKerningMovesLettersAfterRounding) {
  for (const auto serif : {FIN_INTER, FIN_LITERATA}) {
    for (const uint8_t points : {8, 10, 12}) {
      const auto menu = builtinFonts::uiFamily(serif, points);
      for (const Style style : {Style::REGULAR, Style::BOLD}) {
        const EpdFont font(*menu.getFont(style));
        const auto step = [&](uint32_t a, uint32_t b) {
          return fp4::toPixel(font.getAdvance(a) + menu.getKerning(a, b, style));
        };
        EXPECT_LT(step('A', 'V'), fp4::toPixel(font.getAdvance('A')));
        EXPECT_LT(step('T', 'o'), fp4::toPixel(font.getAdvance('T')));

        EXPECT_EQ(step('1', '1'), step('4', '4'));
        EXPECT_EQ(step('0', '0'), step('9', '9'));
        EXPECT_EQ(font.getKerning('A', U'中'), 0);
        const EpdFont book(*builtinFonts::readerFamily(serif, points).getFont(style));
        EXPECT_EQ(book.getKerning('l', 'l'), 0);
      }
    }
  }
}

TEST_F(BuiltinFontsTest, MenuFontsShareLineMetrics) {
  for (const auto serif : {FIN_INTER, FIN_LITERATA}) {
    EXPECT_EQ(builtinFonts::uiFamily(serif, 8).getData(EpdFontFamily::REGULAR)->advanceY, 20);
    EXPECT_EQ(builtinFonts::uiFamily(serif, 10).getData(EpdFontFamily::REGULAR)->advanceY, 25);
    EXPECT_EQ(builtinFonts::uiFamily(serif, 12).getData(EpdFontFamily::BOLD)->advanceY, 30);
  }
  for (const uint8_t points : {8, 10, 12}) {
    const auto sans = draw(builtinFonts::uiFamily(FIN_NOTO_SANS, points).getFont(EpdFontFamily::REGULAR), 'g');
    const auto serif = draw(builtinFonts::uiFamily(FIN_LITERATA, points).getFont(EpdFontFamily::REGULAR), 'g');
    EXPECT_FALSE(serif.empty());
    EXPECT_NE(sans, serif);
  }
}

TEST_F(BuiltinFontsTest, MenuAndBookWidthsSurviveSwitchingSizes) {
  // A menu letter and its book counterpart can have different advances at the same size.
  for (const auto style : {Style::REGULAR, Style::BOLD}) {
    const auto flags = static_cast<uint8_t>(style == Style::BOLD ? FIN_BOLD : 0);
    for (const uint8_t pt : {8, 10, 12, 15, 18, 8}) {
      const auto px = static_cast<uint8_t>((pt * 150 + 36) / 72);
      const auto menu = builtinFonts::uiFamily(FIN_NOTO_SANS, pt);
      const auto book = builtinFonts::readerFamily(FIN_NOTO_SANS, pt);
      const auto width = [&](uint8_t mode) {
        FinFace face{FIN_NOTO_SANS, px, mode, FIN_DEFAULT, nullptr};
        return (fin_advance(face, 'k') * px * 16 + 500) / 1000;
      };
      EXPECT_EQ(menu.getFont(style)->getAdvance('k'), width(flags | FIN_MONO));
      EXPECT_EQ(book.getFont(style)->getAdvance('k'), width(flags));
      EXPECT_EQ(menu.getFont(style)->getAdvance('k'), width(flags | FIN_MONO));
    }
  }
}

TEST_F(BuiltinFontsTest, MenuMasksUseOnlyBlackAndWhiteAtBothScales) {
  for (uint8_t family = 0; family < FIN_FAMILY_COUNT; ++family) {
    for (uint8_t points : {8, 10, 12}) {
      auto small = builtinFonts::uiFamily(family, points);
      auto large = builtinFonts::uiFamily(family, points * 3 / 2);
      EXPECT_EQ(large.getData()->advanceY, (small.getData()->advanceY * 3 + 1) / 2);
      for (auto menu : {small, large}) {
        for (auto style : {Style::REGULAR, Style::BOLD}) {
          for (unsigned cp : {0x46u, 0x50u, 0x67u, 0x69u, 0x416u, 0x5d0u, 0xfe8eu, 0x259u, 0x9aa8u, 0x915u, 0xac01u}) {
            auto letters = draw(menu.getFont(style), cp);
            ASSERT_GT(ink(letters), 0) << cp;
            for (unsigned byte : letters) ASSERT_EQ((byte ^ (byte >> 1)) & 0x55, 0) << cp;
          }
        }
      }
    }
  }
}

TEST_F(BuiltinFontsTest, InstalledFontsDrawTheirOwnCjkTitles) {
  const auto menu = builtinFonts::uiFamily(FIN_NOTO_SANS, 10);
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
  ASSERT_TRUE(menu.hasCodepoint(0x9F98));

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
  const EpdUnicodeInterval rare{0x20000, 0x20000, 0};
  EXPECT_TRUE(drawsWith({marks, kana, han, rare}, "A\U00020000"));
}
}  // namespace
