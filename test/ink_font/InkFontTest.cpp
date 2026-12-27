#include <BuiltinFonts.h>
#include <FontScratch.h>
#include <HalMemory.h>
#include <HalStorage.h>
#include <InkFont.h>
#include <gtest/gtest.h>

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
    std::ifstream in(INK_FONT_FIXTURE, std::ios::binary);
    testCard::files = {{PATH, {std::istreambuf_iterator<char>(in), {}}}};
    testCard::readsLeft = -1;
    testCard::reads = testCard::opened = 0;
    builtinFonts::setScratch(&scratch);
  }
  void TearDown() override {
    builtinFonts::endPage();
    builtinFonts::setScratch(nullptr);
    HalMemory::internalHeap = {};
    HalMemory::psramHeap = {};
  }
  static std::vector<uint8_t> draw(const EpdFont& font, const uint32_t codepoint) {
    EpdGlyph decoded{};
    const auto* glyph = font.getGlyph(codepoint, decoded);
    if (!glyph) return {};
    const auto* pixels = font.data->vectorBitmapHandler(font.data->glyphMissCtx, glyph);
    return pixels ? std::vector<uint8_t>(pixels, pixels + glyph->dataLength) : std::vector<uint8_t>{};
  }
  static void prewarm(const EpdFont& font) { font.data->prewarmHandler(font.data->glyphMissCtx, LETTERS); }
};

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

TEST_F(InkFontTest, RejectsOtherFilesAndSurvivesDamage) {
  auto& file = testCard::files[PATH];
  const auto good = file;
  InkFont missing;
  EXPECT_FALSE(missing.load("/none", 14));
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
