#include <BuiltinFonts.h>
#include <EpdFont.h>
#include <FlashBlobCache.h>
#include <Fnv1a.h>
#include <HalMemory.h>
#include <HalStorage.h>
#include <InkFont.h>
#include <gtest/gtest.h>

#ifdef FLASH_BLOB_CACHE_EXTERNAL_BACKEND
#include <FakeFlash.h>
#endif

#include <fstream>
#include <iterator>
#include <memory>

namespace {
constexpr char PATH[] = "/.fonts/Example/Example.inkpack";
using Bytes = std::vector<uint8_t>;

class InkFontTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(builtinFonts::begin());
#ifdef FLASH_BLOB_CACHE_EXTERNAL_BACKEND
    fake::reset();
    HalMemory::psramHeap = {0, 0, 0};
#else
    HalMemory::psramHeap = {500000, 500000, 500000};
#endif
    testCard::files.clear();
    testCard::readsLeft = -1;
    testCard::reads = testCard::opened = 0;
    FlashBlobCache::retryFailedCopies();
    select("pair");
  }
  void TearDown() override {
#ifdef FLASH_BLOB_CACHE_EXTERNAL_BACKEND
    EXPECT_TRUE(fake::maps.empty());
#endif
    builtinFonts::setLanguage({});
    builtinFonts::endPage();
    builtinFonts::releaseLetters();
    HalMemory::internalHeap = {};
    HalMemory::psramHeap = {};
    testCard::files.clear();
  }
  static void select(const char* name) {
    std::ifstream file(std::string(INK_CARD_FIXTURES) + name + ".inkpack", std::ios::binary);
    ASSERT_TRUE(file);
    testCard::files[PATH].assign(std::istreambuf_iterator<char>(file), {});
  }
  static bool supports() {
    HalFile file;
    return Storage.openFileForRead("test", PATH, file) && InkFont::supports(file);
  }
  static Bytes draw(const EpdFont& font, uint32_t cp) {
    EpdGlyph decoded{};
    const auto* glyph = font.getGlyph(cp, decoded);
    if (!glyph) return {};
    const auto* pixels = font.data->vectorBitmapHandler(font.context(), glyph);
    return pixels ? Bytes(pixels, pixels + glyph->dataLength) : Bytes{};
  }
  static void checksum(Bytes& data) {
    const auto value = fnv1a::hash(data.data() + 16, data.size() - 16) | 1u;
    for (unsigned i = 0; i < 4; ++i) data[12 + i] = value >> (i * 8);
  }
};

TEST_F(InkFontTest, MenuUsesMonochromeMasksAndSharesOnlyTheFileWithBookText) {
  for (const uint8_t points : {8, 10, 12, 15, 18}) {
    InkFont book, menu;
    ASSERT_TRUE(book.load(PATH, points));
    ASSERT_TRUE(menu.load(PATH, points, builtinFonts::Use::Menu));
    EXPECT_EQ(menu.contentHash(), book.contentHash());
    EXPECT_EQ(menu.font(0)->data->advanceY,
              builtinFonts::uiFamily(FIN_NOTO_SANS, points).getData(EpdFontFamily::REGULAR)->advanceY);
    builtinFonts::beginPage();
    const auto gray = draw(*book.font(0), 'A');
    const auto black = draw(*menu.font(0), 'A');
    EXPECT_FALSE(black.empty());
    EXPECT_NE(gray, black);
    for (const auto value : black) {
      EXPECT_EQ((value ^ (value >> 1)) & 0x55, 0);
    }
    EXPECT_EQ(draw(*book.font(0), 'A'), gray);
    builtinFonts::endPage();
  }
}

TEST_F(InkFontTest, ChecksPointSizeAndDoesNotReplaceAnOpenFace) {
  ASSERT_TRUE(supports());
  InkFont font;
  EXPECT_FALSE(font.load(nullptr, 14));
  EXPECT_FALSE(font.load(PATH, 7));
  EXPECT_FALSE(font.load(PATH, 23));
  EXPECT_EQ(font.font(0), nullptr);
  ASSERT_TRUE(font.load(PATH, 14));
  EXPECT_NE(font.contentHash(), 0u);
  EXPECT_EQ(font.font(4), nullptr);
  EXPECT_FALSE(font.load(PATH, 12));
}

TEST_F(InkFontTest, OneMappingServesEveryReadingSizeAndStyle) {
  InkFont hold;
  ASSERT_TRUE(hold.load(PATH, 8));
  const auto reference = draw(*hold.font(0), 'A');
  for (uint8_t size = 8; size <= 22; ++size) {
    InkFont current;
    ASSERT_TRUE(current.load(PATH, size));
    EXPECT_EQ(current.contentHash(), hold.contentHash());
    for (unsigned style = 0; style < 4; ++style) {
      const auto& font = *current.font(style);
      EXPECT_TRUE(font.hasCodepoint('A'));
      EXPECT_GT(font.getAdvance('A'), 0);
      EXPECT_FALSE(draw(font, 'A').empty());
    }
    EXPECT_NE(draw(*current.font(0), 'A'), draw(*current.font(1), 'A'));
    EXPECT_LT(current.font(0)->getKerning('A', 'V'), 0);
    EXPECT_EQ(draw(*hold.font(0), 'A'), reference);
#ifdef FLASH_BLOB_CACHE_EXTERNAL_BACKEND
    EXPECT_EQ(fake::maps.size(), 1u);
#endif
  }
}

TEST_F(InkFontTest, LayoutAndDrawingDoNotReadTheCardAfterOpening) {
  InkFont font;
  ASSERT_TRUE(font.load(PATH, 14));
  const int reads = testCard::reads;
  testCard::readsLeft = 0;
  auto& regular = *font.font(0);
  builtinFonts::beginPage();
  regular.prewarm("Hello, world!");
  EXPECT_GT(regular.getAdvance('A'), 0);
  EXPECT_FALSE(draw(regular, 'Q').empty());
  EXPECT_FALSE(draw(regular, 0x1ebf).empty());
  EXPECT_EQ(testCard::reads, reads);
  EXPECT_FALSE(InkFont::takeDamageNotice());
}

TEST_F(InkFontTest, CardUsesSharedScriptsAndRegionalHan) {
  InkFont font;
  ASSERT_TRUE(font.load(PATH, 14));
  const auto& regular = *font.font(0);
  for (const uint32_t cp : {0x5d0u, 0x915u, 0x995u, 0xb95u, 0x3042u, 0x4e00u, 0x9fffu, 0xac00u, 0xd7a3u}) {
    ASSERT_TRUE(regular.hasCodepoint(cp)) << cp;
    EXPECT_FALSE(draw(regular, cp).empty()) << cp;
  }
  builtinFonts::beginPage();
  const auto original = draw(regular, 0x9aa8);
  builtinFonts::setLanguage("ja");
  EXPECT_NE(draw(regular, 0x9aa8), original);
  builtinFonts::setLanguage("zh-CN");
  EXPECT_EQ(draw(regular, 0x9aa8), original);
}

TEST_F(InkFontTest, SwitchesQuoteWidthsWithoutReusingStaleMetrics) {
  InkFont font;
  ASSERT_TRUE(font.load(PATH, 14));
  auto& regular = *font.font(0);
  builtinFonts::beginPage();
  const auto narrow = regular.getAdvance(U'’');
  const auto width = regular.getAdvance(U'中');
  ASSERT_LT(narrow, width);
  const auto apostrophe = draw(regular, U'’');
  {
    const builtinFonts::LanguageScope language("zh-Hant");
    for (auto cp : {U'‘', U'’', U'“', U'”'}) {
      EXPECT_EQ(regular.getAdvance(cp), width);
      EXPECT_FALSE(draw(regular, cp).empty());
    }
  }
  EXPECT_EQ(regular.getAdvance(U'’'), narrow);
  EXPECT_EQ(draw(regular, U'’'), apostrophe);
}

TEST_F(InkFontTest, StopsPrewarmingAndCanResume) {
  InkFont font;
  ASSERT_TRUE(font.load(PATH, 14));
  builtinFonts::beginPage();
  int calls = 0;
  {
    const InkFont::Stop stop([](void* data) { return ++*static_cast<int*>(data) == 3; }, &calls);
    font.font(0)->prewarm("abcdefg");
  }
  EXPECT_EQ(calls, 3);
  EXPECT_FALSE(InkFont::cancelled());
  font.font(0)->prewarm("abcdefg");
  EXPECT_FALSE(draw(*font.font(0), 'e').empty());
}

TEST_F(InkFontTest, SlotReuseCannotAliasAnOpenFaceOrAnOlderEdition) {
  InkFont old;
  ASSERT_TRUE(old.load(PATH, 14));
  builtinFonts::beginPage();
  const auto before = draw(*old.font(1), 'A');
  auto& bytes = testCard::files[PATH];
  for (unsigned i = 0; i < 16; ++i) {
    bytes[20] = 40 + i;
    checksum(bytes);
    InkFont changed;
    ASSERT_TRUE(changed.load(PATH, 14));
    EXPECT_NE(changed.contentHash(), old.contentHash());
    EXPECT_EQ(changed.font(0)->getAdvance(' '), ((296 + i) * 29 * 16 + 500) / 1000);
    EXPECT_EQ(draw(*old.font(1), 'A'), before);
  }
  select("regular");
  InkFont alternate;
  ASSERT_TRUE(alternate.load(PATH, 14));
  const auto after = draw(*alternate.font(1), 'A');
  EXPECT_NE(before, after);
  EXPECT_EQ(draw(*old.font(1), 'A'), before);
}

TEST_F(InkFontTest, SharedMappingRejectsAnInconsistentHeaderAndOutlivesFirstOwner) {
  auto first = std::make_unique<InkFont>();
  ASSERT_TRUE(first->load(PATH, 14));
  InkFont second;
  auto& bytes = testCard::files[PATH];
  bytes[20] ^= 1;
  EXPECT_FALSE(second.load(PATH, 12));
  bytes[20] ^= 1;
  ASSERT_TRUE(second.load(PATH, 12));
  const auto original = draw(*second.font(1), 'A');
  ASSERT_FALSE(original.empty());
  first.reset();
  builtinFonts::releaseLetters();
  EXPECT_EQ(draw(*second.font(1), 'A'), original);
}

#ifndef FLASH_BLOB_CACHE_EXTERNAL_BACKEND
TEST_F(InkFontTest, AFullSlotTableStillSharesContentAndRecoversOnRelease) {
  auto& bytes = testCard::files[PATH];
  std::unique_ptr<InkFont> owners[8];
  for (auto& owner : owners) {
    owner = std::make_unique<InkFont>();
    ++bytes[20];
    checksum(bytes);
    ASSERT_TRUE(owner->load(PATH, 14));
  }
  InkFont shared, extra;
  ASSERT_TRUE(shared.load(PATH, 12));
  ++bytes[20];
  checksum(bytes);
  EXPECT_FALSE(extra.load(PATH, 12));
  owners[7].reset();
  EXPECT_FALSE(extra.load(PATH, 12));
  owners[0].reset();
  EXPECT_TRUE(extra.load(PATH, 12));
  EXPECT_FALSE(draw(*shared.font(0), 'A').empty());
}
#endif

TEST_F(InkFontTest, KeepsDrawingWhenTheOptionalMaskCacheCannotGrow) {
  InkFont font;
  ASSERT_TRUE(font.load(PATH, 22));
  const auto& regular = *font.font(0);
  const auto before = draw(regular, 'V');
  HalMemory::internalHeap = {12000, 3000, 0};
  HalMemory::psramHeap = {0, 0, 0};
  builtinFonts::beginPage();
  regular.prewarm("AV");
  EXPECT_FALSE(before.empty());
  EXPECT_EQ(draw(regular, 'V'), before);
}

TEST_F(InkFontTest, DamagedAndTruncatedFilesCannotReplaceInstalledFamilies) {
  auto& bytes = testCard::files[PATH];
  const auto original = bytes;
  for (auto at : {0u, 7u, 8u, 12u, 16u, 20u, 31u, 32u, static_cast<unsigned>(bytes.size() - 1)}) {
    bytes[at] ^= 1;
    EXPECT_FALSE(supports()) << at;
    bytes = original;
  }
  for (size_t n : {size_t{0}, size_t{31}, size_t{32}, original.size() - 1, size_t{FIN_PACK_LIMIT + 1}}) {
    bytes.resize(n);
    EXPECT_FALSE(supports());
    InkFont font;
    EXPECT_FALSE(font.load(PATH, 14));
    bytes = original;
  }
  EXPECT_TRUE(supports());
}

TEST_F(InkFontTest, ValidatesStructuresEvenWhenTheChecksumMatches) {
  auto& bytes = testCard::files[PATH];
  const auto original = bytes;
  for (unsigned at : {16u, 17u, 18u, 28u, 32u, 36u, 40u, 44u, 51u, 52u, 56u, 60u}) {
    bytes[at] ^= 0x80;
    if (at == 60) bytes[at] &= 0xfe;
    checksum(bytes);
    EXPECT_FALSE(supports()) << at;
    InkFont bad;
    EXPECT_FALSE(bad.load(PATH, 14)) << at;
    bytes = original;
  }
  InkFont valid;
  ASSERT_TRUE(valid.load(PATH, 14));
}

TEST_F(InkFontTest, RetryAfterAFailedCopyDoesNotLeakMappings) {
  InkFont font;
  testCard::readsLeft = 1;
  EXPECT_FALSE(font.load(PATH, 14));
  testCard::readsLeft = -1;
  FlashBlobCache::retryFailedCopies();
  ASSERT_TRUE(font.load(PATH, 14));
  EXPECT_FALSE(draw(*font.font(0), 'A').empty());
}

#ifdef FLASH_BLOB_CACHE_EXTERNAL_BACKEND
TEST_F(InkFontTest, AnExplicitInstallCanRetryAFailedCopy) {
  InkFont automatic;
  testCard::readsLeft = 1;
  EXPECT_FALSE(automatic.load(PATH, 14));
  testCard::readsLeft = -1;
  EXPECT_FALSE(automatic.load(PATH, 14));
  ASSERT_TRUE(supports());
  EXPECT_TRUE(automatic.load(PATH, 14));
  EXPECT_FALSE(draw(*automatic.font(0), 'V').empty());
}

TEST_F(InkFontTest, ReleasesAndReusesAnUnchangedFlashEntry) {
  {
    InkFont installed;
    ASSERT_TRUE(installed.load(PATH, 14));
    EXPECT_EQ(fake::maps.size(), 1u);
  }
  EXPECT_TRUE(fake::maps.empty());
  const int writes = fake::writes;
  InkFont same;
  ASSERT_TRUE(same.load(PATH, 12));
  EXPECT_EQ(fake::writes, writes);
}
#else
TEST_F(InkFontTest, FailsWithoutEitherBackingStore) {
  HalMemory::psramHeap = {0, 0, 0};
  EXPECT_FALSE(supports());
  InkFont font;
  EXPECT_FALSE(font.load(PATH, 14));
}
#endif
}  // namespace
