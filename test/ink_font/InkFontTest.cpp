#include <BuiltinFonts.h>
#include <FontScratch.h>
#include <HalMemory.h>
#include <HalStorage.h>
#include <InkFont.h>
#include <InkFontFile.h>
#include <gtest/gtest.h>
#include <noto/InkFamily.h>

#ifdef FLASH_BLOB_CACHE_EXTERNAL_BACKEND
#include <FakeFlash.h>
#endif

#include <fstream>
#include <iterator>
#include <random>

namespace {
constexpr char PATH[] = "/.fonts/Libron/Libron.inkfont";
constexpr char LETTERS[] = "The quick brown fox jumps over the lazy dog, twice.";

class InkFontTest : public ::testing::Test {
 protected:
  FontScratch scratch;
  void SetUp() override {
#ifdef FLASH_BLOB_CACHE_EXTERNAL_BACKEND
    fake::reset();
    HalMemory::psramHeap = {0, 0, 0};
#endif
    std::ifstream in(INK_FONT_FIXTURE, std::ios::binary);
    testCard::files = {{PATH, {std::istreambuf_iterator<char>(in), {}}}};
    testCard::readsLeft = -1;
    testCard::reads = testCard::opened = 0;
    builtinFonts::setScratch(&scratch);
  }
  void TearDown() override {
#ifdef FLASH_BLOB_CACHE_EXTERNAL_BACKEND
    EXPECT_TRUE(fake::maps.empty());
#endif
    builtinFonts::setLanguage({});
    InkFont::releaseCaches();
    builtinFonts::endPage();
    builtinFonts::setScratch(nullptr);
    HalMemory::internalHeap = {};
    HalMemory::psramHeap = {};
  }
  static void select(const char* name) {
    std::ifstream file(std::string(INK_CARD_FIXTURES) + name + ".inkfont", std::ios::binary);
    ASSERT_TRUE(file);
    testCard::files[PATH].assign(std::istreambuf_iterator<char>(file), {});
  }
  static std::vector<uint8_t> draw(const EpdFont& font, const uint32_t codepoint) {
    EpdGlyph decoded{};
    const auto* glyph = font.getGlyph(codepoint, decoded);
    if (!glyph) return {};
    const auto* pixels = font.data->vectorBitmapHandler(font.data->glyphMissCtx, glyph);
    return pixels ? std::vector<uint8_t>(pixels, pixels + glyph->dataLength) : std::vector<uint8_t>{};
  }
  static void prewarm(const EpdFont& font) { font.data->prewarmHandler(font.data->glyphMissCtx, LETTERS); }
  static bool supported() {
    HalFile file;
    return Storage.openFileForRead("TEST", PATH, file) && InkFont::supports(file);
  }
};

TEST_F(InkFontTest, InstallerChecksOrdinaryRecordEndsAndCompanionDirectoryBeforeReplacement) {
  namespace card = freeink::noto::card;
  for (auto name : {"latin", "han", "shared", "collection"}) {
    if (std::string(name) != "latin") select(name);
    auto& file = testCard::files[PATH];
    const auto good = file;
    ASSERT_TRUE(supported()) << name;
    for (size_t removed : {1u, 8u, 16u}) {
      file.resize(good.size() - removed);
      EXPECT_FALSE(supported()) << name << " minus " << removed;
    }
    file = good;
    if (std::string(name) == "collection") {
      const unsigned at = (card::readU32(file.data() + 128) + card::readU32(file.data() + 132) + 7) & ~7u;
      for (unsigned extra : {0u, 8u, 16u, 32u}) {
        file.resize(at + extra);
        EXPECT_FALSE(supported()) << extra;
        file = good;
      }
      for (unsigned pos : {0u, 4u, 8u, 12u, 16u}) {
        file[at + pos] ^= 0x08;
        EXPECT_FALSE(supported()) << pos;
        file = good;
      }
      file.push_back(0);
      EXPECT_FALSE(supported());
    }
  }
}

TEST_F(InkFontTest, LongLigaturesNeedNoHeapAndShortOnesRespectTheReserve) {
  using namespace freeink::inktype;
  std::vector<uint16_t> words;
  for (unsigned i = 0; i < 4096; ++i) words.insert(words.end(), {0, 4, 1, 1, 1, 2});
  const Range ranges[] = {{'a', 'c', 0}};
  Ligatures table{words.data(), static_cast<uint16_t>(words.size())};
  Face face{};
  face.ranges = ranges;
  face.rangeCount = 1;
  face.ligatures = &table;
  HalMemory::internalHeap.freeBytes = builtinFonts::READER_RESERVE;
  inkFile::Ligatures skipped;
  ASSERT_TRUE(skipped.open(face));
  EXPECT_EQ(skipped.count, 0u);
  EXPECT_FALSE(skipped.pairs);
  words.clear();
  for (unsigned i = 0; i < 4096; ++i) words.insert(words.end(), {0, 3, 1, 1, 2});
  table = {words.data(), static_cast<uint16_t>(words.size())};
  inkFile::Ligatures missingPrefix;
  ASSERT_TRUE(missingPrefix.open(face));
  EXPECT_FALSE(missingPrefix.pairs);
  // A pair with the same starter but a different second letter cannot form these triples.
  words.insert(words.end(), {0, 2, 0, 2});
  table = {words.data(), static_cast<uint16_t>(words.size())};
  HalMemory::internalHeap.freeBytes += sizeof(EpdLigaturePair);
  inkFile::Ligatures onePair;
  ASSERT_TRUE(onePair.open(face));
  EXPECT_EQ(onePair.count, 1u);
  HalMemory::internalHeap.freeBytes = builtinFonts::READER_RESERVE;
  const uint16_t shortRecord[] = {0, 2, 1, 2};
  table = {shortRecord, 4};
  inkFile::Ligatures kept;
  EXPECT_FALSE(kept.open(face));
  HalMemory::internalHeap.freeBytes += sizeof(EpdLigaturePair);
  ASSERT_TRUE(kept.open(face));
  EXPECT_EQ(kept.count, 1u);
  const uint16_t joined[] = {0, 3, 1, 0, 2, 0, 2, 1, 2};
  table = {joined, 9};
  HalMemory::internalHeap.freeBytes += sizeof(EpdLigaturePair);
  inkFile::Ligatures both;
  ASSERT_TRUE(both.open(face));
  ASSERT_EQ(both.count, 2u);
  EXPECT_EQ(both.pairs[0].pair, ('a' << 16) | 'b');
  EXPECT_EQ(both.pairs[1].pair, ('c' << 16) | 'a');
}

TEST_F(InkFontTest, UncachedRegionalMetricsNeverReadTheCard) {
  select("han");
  InkFont ink;
  ASSERT_TRUE(ink.load(PATH, 14));
  const auto& font = *ink.font(0);
  HalMemory::internalHeap.freeBytes = 10000;
  InkFont::releaseCaches();
  InkFont::takeDamageNotice();
  testCard::reads = testCard::opened = 0;
  testCard::readsLeft = 0;
  for (int pass = 0; pass < 24; ++pass) {
    EpdGlyph out{};
    const auto* metrics = font.getGlyphMetrics(U'骨', out);
    ASSERT_NE(metrics, nullptr);
    EXPECT_NE(metrics->dataLength, 0u);
    EXPECT_EQ(font.getAdvance(U'骨'), metrics->advanceX);
  }
  EXPECT_EQ(testCard::reads, 0);
  EXPECT_EQ(testCard::opened, 0);
  EXPECT_FALSE(InkFont::takeDamageNotice());
  EXPECT_TRUE(draw(font, U'骨').empty());
  EXPECT_TRUE(InkFont::takeDamageNotice());
  EXPECT_FALSE(InkFont::takeDamageNotice());
  testCard::readsLeft = -1;
  EXPECT_FALSE(draw(font, U'骨').empty());
}

TEST_F(InkFontTest, DroppingAQueuedFontDoesNotLeaveDanglingPrewarmWork) {
  for (bool release : {false, true}) {
    builtinFonts::setScratch(nullptr);
    auto ink = std::make_unique<InkFont>();
    ASSERT_TRUE(ink->load(PATH, 14));
    prewarm(*ink->font(0));
    if (release)
      InkFont::releaseCaches();
    else
      ink.reset();
    testCard::reads = 0;
    builtinFonts::setScratch(&scratch);
    InkFont::drawPending();
    EXPECT_EQ(testCard::reads, 0);
  }
}

TEST_F(InkFontTest, FileSlotReuseDoesNotAliasAnOpenFontOrItsPreviousResident) {
  constexpr char other[] = "/.fonts/Second/Second.inkfont";
  testCard::files[other] = testCard::files[PATH];
  InkFont pinned;
  ASSERT_TRUE(pinned.load(other, 14));
  const auto regular = draw(*pinned.font(0), 'A');
  const auto bold = draw(*pinned.font(1), 'A');
  ASSERT_FALSE(regular.empty());
  ASSERT_NE(regular, bold);
  select("shared");  // Its second style is an exact copy of regular.
  const auto shared = testCard::files[PATH];
  for (unsigned i = 0; i < 36; ++i) {
    // The same cache slot and style number will mean a different drawing after each wrap.
    const bool duplicate = i / 16 % 2;
    testCard::files[PATH] = duplicate ? shared : testCard::files[other];
    InkFont next;
    ASSERT_TRUE(next.load(PATH, 14));
    EXPECT_EQ(duplicate ? regular : bold, draw(*next.font(1), 'A'));
    EXPECT_EQ(bold, draw(*pinned.font(1), 'A'));
  }
}

TEST_F(InkFontTest, DrawsEverySizeFromOneFile) {
  int height = 0;
  for (uint8_t points = 8; points <= 22; ++points) {
    InkFont ink;
    ASSERT_TRUE(ink.load(PATH, points));
    ASSERT_TRUE(ink.font(0) && ink.font(1));
    EXPECT_FALSE(ink.font(2) || ink.font(3));
    EXPECT_GT(ink.font(0)->data->advanceY, height);
    height = ink.font(0)->data->advanceY;
    for (uint32_t c = 0x21; c < 0x7F; ++c) {
      EXPECT_FALSE(draw(*ink.font(0), c).empty()) << int(points) << " " << c;
      EXPECT_FALSE(draw(*ink.font(1), c).empty()) << int(points) << " " << c;
    }
    EXPECT_TRUE(draw(*ink.font(0), 0x4E00).empty());
  }
}

TEST_F(InkFontTest, MeasuresTextWithoutReadingTheCard) {
  InkFont ink;
  ASSERT_TRUE(ink.load(PATH, 14));
  testCard::reads = testCard::opened = 0;
  for (const char* c = LETTERS; *c; ++c) EXPECT_GT(ink.font(0)->getAdvance(*c), 0);
  EXPECT_LT(ink.font(0)->getAdvance(0x4E00), 0);
  EXPECT_EQ(testCard::opened, 0);
}

TEST_F(InkFontTest, ReadsAPageOnceAndDrawsItFromMemory) {
  InkFont ink;
  ASSERT_TRUE(ink.load(PATH, 14));
  testCard::reads = testCard::opened = 0;
  builtinFonts::enterPage();
  prewarm(*ink.font(0));
  EXPECT_EQ(testCard::opened, 1);
  EXPECT_LE(testCard::reads, 6);  // Neighbours in the file are read together
  testCard::opened = 0;
  prewarm(*ink.font(0));
  for (const char* c = LETTERS; *c; ++c) draw(*ink.font(0), *c);
  EXPECT_EQ(testCard::opened, 0);
  InkFont::releaseCaches();
  prewarm(*ink.font(0));
  EXPECT_EQ(testCard::opened, 1);
}

TEST_F(InkFontTest, StopsWhenAskedAndGoesOnLater) {
  InkFont ink;
  ASSERT_TRUE(ink.load(PATH, 14));
  InkFont::releaseCaches();
  builtinFonts::enterPage();
  testCard::reads = 0;
  int left = 5;
  {
    const InkFont::Stop stop([](void* count) { return (*static_cast<int*>(count))-- == 0; }, &left);
    prewarm(*ink.font(0));
  }
  const int some = testCard::reads;
  EXPECT_GT(some, 0);
  prewarm(*ink.font(0));
  const int all = testCard::reads;
  EXPECT_GT(all, some);
  prewarm(*ink.font(0));
  EXPECT_EQ(testCard::reads, all);
}

TEST_F(InkFontTest, DrawsTheSameWithoutMemoryForOutlines) {
  InkFont ink;
  ASSERT_TRUE(ink.load(PATH, 15));
  std::vector<std::vector<uint8_t>> expected;
  prewarm(*ink.font(0));
  for (const char* c = LETTERS; *c; ++c) expected.push_back(draw(*ink.font(0), *c));
  builtinFonts::endPage();
  InkFont::releaseCaches();
  HalMemory::internalHeap.freeBytes = 20000;
  prewarm(*ink.font(0));
  for (size_t i = 0; LETTERS[i]; ++i) EXPECT_EQ(draw(*ink.font(0), LETTERS[i]), expected[i]) << LETTERS[i];
}

TEST_F(InkFontTest, RecoversWhenTheCardFails) {
  InkFont ink;
  ASSERT_TRUE(ink.load(PATH, 13));
  const auto expected = draw(*ink.font(0), 'g');
  ASSERT_FALSE(expected.empty());
  InkFont again;
  ASSERT_TRUE(again.load(PATH, 13));
  InkFont::releaseCaches();
  InkFont::takeDamageNotice();
  testCard::readsLeft = 0;
  prewarm(*again.font(0));
  EXPECT_TRUE(draw(*again.font(0), 'g').empty());
  EXPECT_TRUE(InkFont::takeDamageNotice());
  EXPECT_TRUE(draw(*again.font(0), 'h').empty());
  EXPECT_FALSE(InkFont::takeDamageNotice());
  testCard::readsLeft = -1;
  EXPECT_EQ(draw(*again.font(0), 'g'), expected);
}

TEST_F(InkFontTest, StandaloneHanMeasuresFromIndexAndSelectsRegionalForms) {
  select("han");
  for (unsigned size = 8; size <= 22; ++size) {
    InkFont ink;
    ASSERT_TRUE(ink.load(PATH, size));
    ASSERT_FALSE(ink.font(1));
    const auto& font = *ink.font(0);
    testCard::reads = testCard::opened = 0;
    EXPECT_TRUE(font.hasCodepoint(U'骨'));
    EXPECT_TRUE(font.hasCodepoint(U'あ'));
    EXPECT_FALSE(font.hasCodepoint('a'));
    EXPECT_FALSE(font.hasCodepoint(0x9FFF));
    EXPECT_EQ(font.getAdvance(U'骨'), int((size * 150 + 36) / 72 * 16));
    EXPECT_TRUE(font.hasCodepoint(0x3000));
    EXPECT_TRUE(font.hasCodepoint(0x3164));
    EXPECT_EQ(font.getAdvance(0x3000), font.getAdvance(U'骨'));
    EXPECT_EQ(font.getAdvance(0x3164), font.getAdvance(0x3131));
    EXPECT_TRUE(draw(font, 0x3000).empty());
    EXPECT_TRUE(draw(font, 0x3164).empty());
    EXPECT_LT(font.getAdvance('a'), 0);
    EXPECT_EQ(testCard::opened, 0);
    EXPECT_EQ(testCard::reads, 0);

    builtinFonts::setLanguage("zh-Hans");
    const auto sc = draw(font, U'骨');
    ASSERT_FALSE(sc.empty());
    builtinFonts::setLanguage("zh-Hant");
    const auto tc = draw(font, U'骨');
    ASSERT_FALSE(tc.empty());
    builtinFonts::setLanguage("ja-JP");
    const auto jp = draw(font, U'骨');
    ASSERT_FALSE(jp.empty());
    EXPECT_NE(sc, tc);
    EXPECT_NE(sc, jp);
    EXPECT_NE(tc, jp);
    builtinFonts::setLanguage({});
    EXPECT_EQ(draw(font, U'骨'), sc);
  }
}

TEST_F(InkFontTest, ChineseQuotesUseFullCellsWithoutChangingCachedOutlines) {
  select("quotes");
  InkFont book;
  ASSERT_TRUE(book.load(PATH, 14));
  const auto& font = *book.font(0);
  const int cell = font.getAdvance(U'骨');
  for (const uint32_t cp : {0x201Cu, 0x201Du}) {
    builtinFonts::setLanguage("en");
    const int original = font.getAdvance(cp);
    ASSERT_GT(original, 0);
    ASSERT_LT(original, cell);
    const auto pixels = draw(font, cp);
    ASSERT_FALSE(pixels.empty());
    EpdGlyph scratch{};
    const int left = font.getGlyphMetrics(cp, scratch)->left;
    for (auto tag : {"zh-Hans", "zh-Hant", "cmn", "yue-HK", "ja", "en", ""}) {
      builtinFonts::setLanguage(tag);
      const bool chinese = tag[0] == 'z' || tag[0] == 'c' || tag[0] == 'y';
      const int expected = chinese ? cell : original;
      EXPECT_EQ(font.getAdvance(cp), expected) << tag;
      const auto* glyph = font.getGlyphMetrics(cp, scratch);
      ASSERT_NE(glyph, nullptr);
      EXPECT_EQ(glyph->advanceX, expected) << tag;
      EXPECT_EQ(glyph->left, left + (cp == 0x201C ? (expected - original + 8) / 16 : 0)) << tag;
      EXPECT_EQ(draw(font, cp), pixels) << tag;
    }
  }
}

TEST_F(InkFontTest, StreamsContoursWithoutChangingMetricsOrInk) {
  select("collection");
  std::vector<uint8_t> expected;
  {
    InkFont compact;
    ASSERT_TRUE(compact.load(PATH, 14));
    expected = draw(*compact.font(0), U'骨');
    ASSERT_FALSE(expected.empty());
  }
  select("paged");
  ASSERT_TRUE(supported());
  InkFont paged;
  ASSERT_TRUE(paged.load(PATH, 14));
  const auto& font = *paged.font(0);
  testCard::reads = 0;
  EXPECT_TRUE(font.hasCodepoint(U'骨'));
  EXPECT_EQ(font.getAdvance(U'骨'), 29 * 16);
  EXPECT_EQ(testCard::reads, 0);
  InkFont::releaseCaches();
  testCard::readsLeft = 1;  // The character block succeeds, the first contour fails.
  EXPECT_TRUE(draw(font, U'骨').empty());
  EXPECT_TRUE(InkFont::takeDamageNotice());
  testCard::readsLeft = -1;
  EXPECT_EQ(draw(font, U'骨'), expected);
  EXPECT_FALSE(InkFont::takeDamageNotice());
  InkFont::releaseCaches();
  builtinFonts::enterPage();
  font.data->prewarmHandler(font.data->glyphMissCtx, "骨あ");
  InkFont::drawPending();
  const int reads = testCard::reads;
  EXPECT_EQ(draw(font, U'骨'), expected);
  EXPECT_EQ(draw(font, U'骨'), expected);
  EXPECT_FALSE(draw(font, U'あ').empty());
  EXPECT_EQ(testCard::reads, reads);
  builtinFonts::leavePage();
}

#ifdef FLASH_BLOB_CACHE_EXTERNAL_BACKEND
TEST_F(InkFontTest, ReleasesMappingsAfterFailureAndSharesThemAcrossSizes) {
  select("paged");
  HalMemory::internalHeap = {builtinFonts::READER_RESERVE, 16000, 0};
  InkFont low;
  EXPECT_FALSE(low.load(PATH, 14));
  EXPECT_TRUE(fake::maps.empty());
  HalMemory::internalHeap = {};
  int writes;
  {
    InkFont small, large;
    ASSERT_TRUE(small.load(PATH, 8));
    EXPECT_EQ(fake::maps.size(), 4u);
    writes = fake::writes;
    ASSERT_TRUE(large.load(PATH, 22));
    EXPECT_EQ(fake::maps.size(), 4u);
    EXPECT_EQ(fake::writes, writes);
  }
  EXPECT_TRUE(fake::maps.empty());
  InkFont again;
  ASSERT_TRUE(again.load(PATH, 14));
  EXPECT_EQ(fake::writes, writes);
}
#endif

TEST_F(InkFontTest, CompanionAndSharedStylesUseCachedGlyphs) {
  select("collection");
  InkFont ink;
  ASSERT_TRUE(ink.load(PATH, 14));
  ASSERT_TRUE(ink.font(1));
  ASSERT_FALSE(ink.font(2));
  auto expected = draw(*ink.font(0), 'A');
  ASSERT_FALSE(expected.empty());
  for (unsigned style : {0, 1}) {
    const auto& font = *ink.font(style);
    ASSERT_TRUE(font.hasCodepoint(0xE041));
    EXPECT_EQ(font.getAdvance(0xE041), font.getAdvance('A'));
    InkFont::releaseCaches();
    builtinFonts::enterPage();
    font.data->prewarmHandler(font.data->glyphMissCtx, "A骨あ\uE041");
    testCard::opened = testCard::reads = 0;
    EXPECT_EQ(draw(font, 'A'), expected);
    EXPECT_EQ(draw(font, 0xE041), expected);
    EXPECT_FALSE(draw(font, U'骨').empty());
    EXPECT_FALSE(draw(font, U'あ').empty());
    EXPECT_EQ(testCard::reads, 0);
    EXPECT_EQ(testCard::opened, 0);
    builtinFonts::leavePage();
  }
}

TEST_F(InkFontTest, NewEditionAtSamePathDoesNotReuseStaleIndexes) {
  select("shared");
  InkFont first, second, third;
  ASSERT_TRUE(first.load(PATH, 12));
  ASSERT_FALSE(first.font(0)->hasCodepoint(0xE041));
  select("collection");
  ASSERT_TRUE(second.load(PATH, 12));
  EXPECT_NE(first.contentHash(), second.contentHash());
  EXPECT_TRUE(second.font(0)->hasCodepoint(0xE041));
  testCard::files[PATH][140] = 2;
  ASSERT_TRUE(third.load(PATH, 12));
  EXPECT_NE(second.contentHash(), third.contentHash());
  const auto jp = draw(*third.font(0), U'骨');
  EXPECT_NE(jp, draw(*second.font(0), U'骨'));
  builtinFonts::setLanguage("ja");
  EXPECT_EQ(jp, draw(*second.font(0), U'骨'));
}

TEST_F(InkFontTest, ChecksTheSeparateLocationsAndGroupedIndexesBeforeUse) {
  namespace card = freeink::noto::card;
  select("paged");
  auto& file = testCard::files[PATH];
  card::Header h;
  ASSERT_TRUE(h.open(file.data(), card::headerBytes, file.size()));
  const unsigned directory = (h.payload.offset + h.payload.size + 7) & ~7u;
  const auto good = file;
  const auto put = [&](unsigned pos, uint32_t value) { std::memcpy(file.data() + pos, &value, 4); };
  // Keep the outer checks valid. Neither inner checksum may be ignored.
  for (bool locations : {true, false}) {
    file = good;
    if (locations) {
      const unsigned root = h.index.offset;
      ASSERT_NE(card::readU32(file.data() + root + 40), 0u);
      file[root + 41] ^= 1;
      put(124, card::check(file.data() + root, h.index.size));
    } else {
      const unsigned entries = card::readU32(file.data() + directory + 8);
      file[directory + 13] ^= 1;
      put(directory + 4, card::check(file.data() + directory + 8, 8 + entries * 40));
    }
    ASSERT_TRUE(supported());
    InkFont bad;
    EXPECT_FALSE(bad.load(PATH, 14));
#ifdef FLASH_BLOB_CACHE_EXTERNAL_BACKEND
    EXPECT_TRUE(fake::maps.empty());
#endif
  }
}

TEST_F(InkFontTest, RejectsMalformedCollectionsAndTruncatedIndexes) {
  namespace card = freeink::noto::card;
  select("collection");
  auto& file = testCard::files[PATH];
  const auto good = file;
  const unsigned directory = (card::readU32(good.data() + 128) + card::readU32(good.data() + 132) + 7) & ~7u;
  for (unsigned pos : {7u, 16u, 100u, 124u, 140u, directory, directory + 12, directory + 16}) {
    file = good;
    file[pos] ^= 0x80;
    InkFont bad;
    EXPECT_FALSE(bad.load(PATH, 14)) << pos;
  }
  for (unsigned length : {0u, 116u, 143u, directory + 8, directory + 16, unsigned(good.size() - 1)}) {
    file = good;
    file.resize(length);
    InkFont bad;
    EXPECT_FALSE(bad.load(PATH, 14)) << length;
  }
  file = good;
  InkFont valid;
  EXPECT_TRUE(valid.load(PATH, 14));
}

TEST_F(InkFontTest, RejectsInvalidOrChainedReferencesAndRetriesAfterCardRecovery) {
  namespace card = freeink::noto::card;
  select("shared");
  auto& file = testCard::files[PATH];
  const auto good = file;
  const auto base = good.data();
  freeink::inktype::CardFace face;
  ASSERT_TRUE(face.open(base + card::readU32(base + 8) + card::readU32(base + 76), card::readU32(base + 80)));
  uint32_t at;
  unsigned n;
  ASSERT_TRUE(face.place(freeink::inktype::lookup(face.face, 'A'), at, n));
  at += card::readU32(base + 104);
  const auto link = at;
  ASSERT_TRUE(card::resolveReference(base + at, at, n));
  InkFont ink;
  ASSERT_TRUE(ink.load(PATH, 14));
  const auto expected = draw(*ink.font(0), 'A');
  ASSERT_FALSE(expected.empty());
  InkFont::takeDamageNotice();
  for (bool chain : {false, true}) {
    InkFont::releaseCaches();
    file = good;
    if (chain) {
      std::memcpy(file.data() + at, "REF1", 4);
    } else {
      std::memset(file.data() + link + 4, 0, 4);
    }
    EXPECT_TRUE(draw(*ink.font(1), 'A').empty());
    EXPECT_EQ(InkFont::takeDamageNotice(), !chain);
  }
  file = good;
  InkFont::releaseCaches();
  EXPECT_EQ(draw(*ink.font(1), 'A'), expected);
}

TEST_F(InkFontTest, RejectsOtherFilesAndSurvivesDamage) {
  auto& file = testCard::files[PATH];
  const auto good = file;
  InkFont missing;
  EXPECT_FALSE(missing.load("/none", 14));
  // A failed first copy would block the same index key for the rest of this boot.
  {
    InkFont original;
    ASSERT_TRUE(original.load(PATH, 14));
  }
  std::mt19937 random(7);
  int opened = 0;
  for (int i = 0; i < 1500; ++i) {
    file = good;
    // Mostly the header and the index, where a change matters
    for (int n = 1 + random() % 4; n--;) file[random() % (i % 3 ? 3400 : file.size())] = static_cast<uint8_t>(random());
    if (i % 5 == 0) file.resize(random() % file.size());
    InkFont ink;
    if (!ink.load(PATH, 8 + i % 15)) continue;
    ++opened;
    for (unsigned style = 0; style < 4; ++style) {
      const auto* font = ink.font(style);
      if (!font) continue;
      prewarm(*font);
      for (uint32_t c = 0x21; c < 0x7F; c += 3) {
        draw(*font, c);
        if (font->data->kernHandler) font->data->kernHandler(font->data->glyphMissCtx, 'T', c);
      }
    }
    builtinFonts::endPage();
  }
  EXPECT_GT(opened, 100);
  EXPECT_LT(opened, 1500);
}
}  // namespace
