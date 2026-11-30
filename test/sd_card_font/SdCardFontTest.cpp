#include <HalStorage.h>
#include <SdCardFont.h>
#include <gtest/gtest.h>

#include <cstdio>
#include <cstdlib>
#include <memory>
#include <new>
#include <string>
#include <vector>

namespace {
size_t failNextArraySize = 0;
size_t nothrowArrayAllocations = 0;
}  // namespace

// Keep array allocation and deletion paired, including arrays allocated by the test framework.
void* operator new[](size_t size) {
  void* allocation = std::malloc(size == 0 ? 1 : size);
  if (!allocation) {
    std::fputs("Unexpected host OOM in SdCardFontTest\n", stderr);
    std::exit(EXIT_FAILURE);
  }
  return allocation;
}

void* operator new[](size_t size, const std::nothrow_t&) noexcept {
  ++nothrowArrayAllocations;
  if (failNextArraySize != 0 && size == failNextArraySize) {
    failNextArraySize = 0;
    return nullptr;
  }
  return std::malloc(size == 0 ? 1 : size);
}

void operator delete[](void* allocation) noexcept { std::free(allocation); }
void operator delete[](void* allocation, size_t) noexcept { std::free(allocation); }
void operator delete[](void* allocation, const std::nothrow_t&) noexcept { std::free(allocation); }

namespace {
constexpr uint32_t FIRST = 0xAC00;
constexpr uint32_t GLYPHS = 513;
constexpr uint16_t BITMAP_BYTES = 128;

void put16(size_t at, uint16_t value) {
  sdFontTestFile[at] = value;
  sdFontTestFile[at + 1] = value >> 8;
}
void put32(size_t at, uint32_t value) {
  put16(at, value);
  put16(at + 2, value >> 16);
}

void makeFont() {
  constexpr size_t GLYPH_OFFSET = 64 + 24;
  constexpr size_t BITMAP_OFFSET = GLYPH_OFFSET + GLYPHS * sizeof(EpdGlyph);
  sdFontTestFile.assign(BITMAP_OFFSET + GLYPHS * BITMAP_BYTES, 0);
  std::memcpy(sdFontTestFile.data(), "CPFONT\0\0", 8);
  put16(8, CPFONT_VERSION);
  sdFontTestFile[12] = 1;
  put32(36, 2);
  put32(40, GLYPHS);
  sdFontTestFile[44] = 32;
  put16(45, 32);
  put32(56, 64);
  put32(64, FIRST);
  put32(68, FIRST + GLYPHS - 2);
  put32(76, 0xFFFD);
  put32(80, 0xFFFD);
  put32(84, GLYPHS - 1);
  for (uint32_t i = 0; i < GLYPHS; ++i) {
    EpdGlyph glyph{};
    glyph.width = 32;
    glyph.height = 32;
    glyph.advanceX = 32 << 4;
    glyph.top = 32;
    glyph.dataLength = BITMAP_BYTES;
    // Store bitmaps in reverse glyph order to exercise sorted reads on rebuild.
    glyph.dataOffset = (GLYPHS - 1 - i) * BITMAP_BYTES;
    std::memcpy(sdFontTestFile.data() + GLYPH_OFFSET + i * sizeof(glyph), &glyph, sizeof(glyph));
    std::memset(sdFontTestFile.data() + BITMAP_OFFSET + glyph.dataOffset, i % 251, BITMAP_BYTES);
  }
}

// Six Latin glyphs 'A'..'F' plus U+FFFD, with left classes for 'A' and 'C',
// right classes for 'B' and 'D', and a class matrix whose top-left 2×2 corner
// holds their pairs. `extraEntries` appends entries for U+0100 onwards to both
// class tables, so the tables span several read blocks. They use `extraClass`,
// or classes 3..classCount in turn when it is 0. A `classCount` of 0 writes no
// kern data. `ligature` adds one pair, E+F -> A.
void makeKerningFont(uint16_t extraEntries = 0, uint8_t classCount = 2, uint8_t extraClass = 2, bool ligature = false) {
  constexpr uint32_t KERN_GLYPHS = 7;
  constexpr size_t GLYPH_OFFSET = 64 + 24;
  constexpr size_t KERN_OFFSET = GLYPH_OFFSET + KERN_GLYPHS * sizeof(EpdGlyph);
  constexpr uint8_t LEFT[][2] = {{'A', 1}, {'C', 2}};
  constexpr uint8_t RIGHT[][2] = {{'B', 1}, {'D', 2}};
  constexpr int8_t MATRIX[2][2] = {{-3, 0}, {4, -5}};
  const uint16_t entries = classCount ? 2 + extraEntries : 0;
  const size_t matrixBytes = static_cast<size_t>(classCount) * classCount;
  const size_t ligatureOffset = KERN_OFFSET + entries * 3 * 2 + matrixBytes;
  const size_t bitmapOffset = ligatureOffset + (ligature ? 8 : 0);
  sdFontTestFile.assign(bitmapOffset + KERN_GLYPHS * BITMAP_BYTES, 0);
  std::memcpy(sdFontTestFile.data(), "CPFONT\0\0", 8);
  put16(8, CPFONT_VERSION);
  sdFontTestFile[12] = 1;
  put32(36, 2);
  put32(40, KERN_GLYPHS);
  sdFontTestFile[44] = 32;
  put16(45, 32);
  put16(49, entries);  // left class entries
  put16(51, entries);  // right class entries
  sdFontTestFile[53] = classCount;
  sdFontTestFile[54] = classCount;
  sdFontTestFile[55] = ligature ? 1 : 0;
  put32(56, 64);
  put32(64, 'A');
  put32(68, 'F');
  put32(76, 0xFFFD);
  put32(80, 0xFFFD);
  put32(84, KERN_GLYPHS - 1);
  for (uint32_t i = 0; i < KERN_GLYPHS; ++i) {
    EpdGlyph glyph{};
    glyph.width = 32;
    glyph.height = 32;
    glyph.advanceX = 32 << 4;
    glyph.top = 32;
    glyph.dataLength = BITMAP_BYTES;
    glyph.dataOffset = i * BITMAP_BYTES;
    std::memcpy(sdFontTestFile.data() + GLYPH_OFFSET + i * sizeof(glyph), &glyph, sizeof(glyph));
  }
  size_t at = KERN_OFFSET;
  for (const auto* table : {LEFT, RIGHT}) {
    if (classCount == 0) break;
    for (size_t i = 0; i < 2; ++i, at += 3) {
      put16(at, table[i][0]);
      sdFontTestFile[at + 2] = table[i][1];
    }
    for (uint16_t i = 0; i < extraEntries; ++i, at += 3) {
      put16(at, 0x100 + i);
      sdFontTestFile[at + 2] = extraClass ? extraClass : 3 + i % (classCount - 2);
    }
  }
  for (size_t row = 0; classCount > 0 && row < 2; ++row) {
    std::memcpy(sdFontTestFile.data() + at + row * classCount, MATRIX[row], sizeof(MATRIX[row]));
  }
  if (ligature) {
    put32(ligatureOffset, 'E' << 16 | 'F');
    put32(ligatureOffset + 4, 'A');
  }
}

std::string latinPage(const char* ascii, uint32_t first, uint32_t count) {
  std::string text = ascii;
  for (uint32_t cp = first; cp < first + count; ++cp) {
    text.push_back(static_cast<char>(0xC0 | (cp >> 6)));
    text.push_back(static_cast<char>(0x80 | (cp & 63)));
  }
  return text;
}

std::string page(uint32_t first, uint32_t count) {
  std::string text;
  text.reserve(count * 3);
  for (uint32_t cp = first; cp < first + count; ++cp) {
    text.push_back(static_cast<char>(0xE0 | (cp >> 12)));
    text.push_back(static_cast<char>(0x80 | ((cp >> 6) & 63)));
    text.push_back(static_cast<char>(0x80 | (cp & 63)));
  }
  return text;
}

uint32_t residentCount(SdCardFont& font) {
  const auto* data = font.getEpdFont()->data;
  uint32_t count = 0;
  for (uint32_t i = 0; i < data->intervalCount; ++i) {
    count += data->intervals[i].last - data->intervals[i].first + 1;
  }
  return count;
}

void expectPageBitmaps(SdCardFont& font, uint32_t first, uint32_t count) {
  const auto* data = font.getEpdFont()->data;
  for (uint32_t cp = first; cp < first + count; ++cp) {
    const EpdGlyph* glyph = nullptr;
    for (uint32_t i = 0; i < data->intervalCount; ++i) {
      const auto& interval = data->intervals[i];
      if (cp >= interval.first && cp <= interval.last) glyph = data->glyph + interval.offset + cp - interval.first;
    }
    ASSERT_NE(nullptr, glyph) << cp;
    ASSERT_EQ(BITMAP_BYTES, glyph->dataLength);
    for (uint16_t i = 0; i < BITMAP_BYTES; ++i) {
      ASSERT_EQ((cp - FIRST) % 251, data->bitmap[glyph->dataOffset + i]);
    }
  }
}
}  // namespace

TEST(SdCardFontTest, FullWidthRecordsKeepTheirOverflowAndResidentBitmaps) {
  makeFont();
  constexpr size_t glyphOffset = 64 + 24;
  put16(glyphOffset + 4, static_cast<uint16_t>(-160));
  put16(glyphOffset + 6, 180);
  sdFontTestFile.back() = 0xA5;  // Last byte of FIRST's bitmap, at file-relative bitmap offset 65536.
  SdCardFont font;
  ASSERT_TRUE(font.load("fixture"));
  EpdGlyph scratch;
  const auto* cold = font.getEpdFont()->getGlyph(FIRST, scratch);
  ASSERT_NE(cold, nullptr);
  EXPECT_EQ(cold->left, -160);
  EXPECT_EQ(cold->top, 180);
  EXPECT_EQ(cold->dataOffset, 65536U);
  ASSERT_TRUE(font.isOverflowGlyph(cold));
  const auto* bitmap = font.getOverflowBitmap(cold);
  ASSERT_NE(bitmap, nullptr);
  EXPECT_EQ(bitmap[BITMAP_BYTES - 1], 0xA5);
  ASSERT_EQ(0, font.prewarm(page(FIRST, 1).c_str(), 1));
  const auto* resident = font.getEpdFont()->getGlyph(FIRST, scratch);
  ASSERT_NE(resident, nullptr);
  EXPECT_EQ(resident, font.getEpdFont()->data->glyph);
  EXPECT_EQ(resident->left, -160);
  EXPECT_EQ(resident->top, 180);
  EXPECT_EQ(font.getEpdFont()->data->bitmap[resident->dataOffset + BITMAP_BYTES - 1], 0xA5);
}

TEST(SdCardFontTest, CompletePagesReplaceEarlierGlyphs) {
  makeFont();
  SdCardFont font;
  ASSERT_TRUE(font.load("fixture"));
  for (uint32_t offset : {0U, 100U, 200U}) {
    const uint32_t first = FIRST + offset;
    const auto text = page(first, 100);
    font.clearCache();
    ASSERT_EQ(0, font.prewarm(text.c_str(), 1, false, false, false));
    EXPECT_EQ(101U, residentCount(font));  // includes replacement glyph
    expectPageBitmaps(font, first, 100);
  }
}

TEST(SdCardFontTest, IncrementalUiStringsStillAccumulate) {
  makeFont();
  SdCardFont font;
  ASSERT_TRUE(font.load("fixture"));
  ASSERT_EQ(0, font.prewarm(page(FIRST, 5).c_str(), 1));
  ASSERT_EQ(0, font.prewarm(page(FIRST + 5, 5).c_str(), 1));
  EXPECT_EQ(11U, residentCount(font));
  expectPageBitmaps(font, FIRST, 10);
}

TEST(SdCardFontTest, UnderusedBuffersKeepTheFreshlyPrewarmedPageUntilItIsDrawn) {
  makeFont();
  SdCardFont font;
  ASSERT_TRUE(font.load("fixture"));
  ASSERT_EQ(0, font.prewarm(page(FIRST, 200).c_str(), 1, false, false, false));
  font.clearCache();
  for (uint32_t offset : {300U, 400U, 200U, 0U}) {
    const auto text = page(FIRST + offset, 100);
    font.clearCache();
    ASSERT_EQ(0, font.prewarm(text.c_str(), 1, false, false, false));
    font.clearCache();  // idle prewarm scope closes
    font.clearCache();  // actual page render scope opens
    sdFontTestReads = 0;
    ASSERT_EQ(0, font.prewarm(text.c_str(), 1, false, false, false));
    EXPECT_EQ(0U, sdFontTestReads);
    expectPageBitmaps(font, FIRST + offset, 100);
  }
}

TEST(SdCardFontTest, BitmapGrowthPreservesReadOrderAndAllGlyphData) {
  makeFont();
  SdCardFont font;
  ASSERT_TRUE(font.load("fixture"));
  for (uint32_t count : {50U, 100U, 200U, 400U}) {
    font.clearCache();
    ASSERT_EQ(0, font.prewarm(page(FIRST, count).c_str(), 1, false, false, false));
    EXPECT_EQ(count + 1, residentCount(font));
    expectPageBitmaps(font, FIRST, count);
  }
}

TEST(SdCardFontTest, FragmentedBitmapGrowthRebuildsMetadataAndKeepsThePrefetch) {
  makeFont();
  SdCardFont font;
  ASSERT_TRUE(font.load("fixture"));
  ASSERT_EQ(0, font.prewarm(page(FIRST, 50).c_str(), 1, false, false, false));
  struct HeapReportGuard {
    ~HeapReportGuard() { ESP.largestBlock = 200 * 1024; }
  } guard;
  ESP.largestBlock = 8 * 1024;
  const auto text = page(FIRST, 200);
  ASSERT_EQ(0, font.prewarm(text.c_str(), 1, false, false, false));
  expectPageBitmaps(font, FIRST, 200);
  font.clearCache();
  sdFontTestReads = 0;
  ASSERT_EQ(0, font.prewarm(text.c_str(), 1, false, false, false));
  EXPECT_EQ(0U, sdFontTestReads);
}

TEST(SdCardFontTest, BitmapAllocationRetriesAfterEvictingRebuildableAdvances) {
  makeFont();
  SdCardFont font;
  ASSERT_TRUE(font.load("fixture"));
  const auto text = page(FIRST, 200);
  ASSERT_EQ(0, font.buildAdvanceTable(text.c_str(), 1));
  ASSERT_TRUE(font.hasAdvanceTable());
  ASSERT_EQ(0, font.prewarm(page(FIRST, 50).c_str(), 1, false, false, false));
  struct AllocationGuard {
    ~AllocationGuard() {
      ESP.largestBlock = 200 * 1024;
      failNextArraySize = 0;
    }
  } guard;
  ESP.largestBlock = 8 * 1024;
  failNextArraySize = 201 * BITMAP_BYTES;
  ASSERT_EQ(0, font.prewarm(text.c_str(), 1, false, false, false));
  EXPECT_EQ(0U, failNextArraySize);
  EXPECT_FALSE(font.hasAdvanceTable());
  expectPageBitmaps(font, FIRST, 200);

  ASSERT_EQ(0, font.buildAdvanceTable(text.c_str(), 1));
  for (uint32_t cp = FIRST; cp < FIRST + 200; ++cp) {
    EXPECT_EQ(32 << 4, font.getAdvance(cp, 0));
  }
}

TEST(SdCardFontTest, ReleaseRenderCachesFreesRetainedGlyphsButKeepsTheFontUsable) {
  makeFont();
  SdCardFont font;
  ASSERT_TRUE(font.load("fixture"));
  const auto text = page(FIRST, 100);
  ASSERT_EQ(0, font.prewarm(text.c_str(), 1, false, false, false));
  font.buildAdvanceTable(text.c_str(), 1);
  ASSERT_TRUE(font.hasAdvanceTable());
  // Plenty of free heap: a plain clear keeps the page resident.
  font.clearCache();
  ASSERT_EQ(101U, residentCount(font));

  font.releaseRenderCaches();
  EXPECT_EQ(0U, residentCount(font));
  EXPECT_TRUE(font.hasAdvanceTable());  // a build in progress measures with it

  sdFontTestReads = 0;
  ASSERT_EQ(0, font.prewarm(text.c_str(), 1, false, false, false));
  EXPECT_GT(sdFontTestReads, 0U);
  expectPageBitmaps(font, FIRST, 100);
}

TEST(SdCardFontTest, PagesKernWithTheFontsClassMatrix) {
  makeKerningFont();
  SdCardFont font;
  ASSERT_TRUE(font.load("fixture"));
  ASSERT_EQ(0, font.prewarm("ABCDEF", 1, false, true, false));
  const EpdFont* epd = font.getEpdFont();
  EXPECT_EQ(-3, epd->getKerning('A', 'B'));
  EXPECT_EQ(0, epd->getKerning('A', 'D'));
  EXPECT_EQ(4, epd->getKerning('C', 'B'));
  EXPECT_EQ(-5, epd->getKerning('C', 'D'));
  EXPECT_EQ(0, epd->getKerning('B', 'D'));
  EXPECT_EQ(0, epd->getKerning('E', 'B'));
}

TEST(SdCardFontTest, KernRequestsServedFromAKernFreeMiniStillKern) {
  makeKerningFont();
  SdCardFont font;
  ASSERT_TRUE(font.load("fixture"));
  ASSERT_EQ(0, font.prewarm("ABCDEF", 1, false, false, false));  // kern-free prewarm, e.g. a UI string
  struct Step {
    const char* text;
    uint32_t left, right;
    int8_t kern;
  };
  // A subset without kerning pairs, then subsets whose pairs the earlier ones did not cover.
  for (const Step& step : {Step{"EF", 'E', 'F', 0}, Step{"AB", 'A', 'B', -3}, Step{"CD", 'C', 'D', -5}}) {
    ASSERT_EQ(0, font.prewarm(step.text, 1, false, true, false));
    EXPECT_EQ(step.kern, font.getEpdFont()->getKerning(step.left, step.right)) << step.text;
  }
}

TEST(SdCardFontTest, RedrawsAfterAKernFreeRebuildStillKern) {
  makeKerningFont();
  SdCardFont font;
  ASSERT_TRUE(font.load("fixture"));
  ASSERT_EQ(0, font.prewarm("ABCD", 1, false, true, false));
  ASSERT_EQ(0, font.prewarm("ABCDEF", 1, false, false, false));  // kern-free rebuild, e.g. a UI string
  ASSERT_EQ(0, font.prewarm("ABCD", 1, false, true, false));     // the page again, served from that cache
  EXPECT_EQ(-3, font.getEpdFont()->getKerning('A', 'B'));
  EXPECT_EQ(-5, font.getEpdFont()->getKerning('C', 'D'));
}

TEST(SdCardFontTest, ClassIdsPastTheMatrixAreUnkerned) {
  makeKerningFont(1, 2, 250);  // U+0100 claims class 250 in a 2×2 matrix
  SdCardFont font;
  ASSERT_TRUE(font.load("fixture"));
  ASSERT_EQ(1, font.prewarm(latinPage("ABCD", 0x100, 1).c_str(), 1, false, true, false));  // U+0100 has no glyph
  const EpdFont* epd = font.getEpdFont();
  EXPECT_EQ(0, epd->getKerning('A', 0x100));
  EXPECT_EQ(0, epd->getKerning(0x100, 'B'));
  EXPECT_EQ(-3, epd->getKerning('A', 'B'));
  EXPECT_EQ(-5, epd->getKerning('C', 'D'));
}

TEST(SdCardFontTest, PagesCanUseAll255KernClasses) {
  makeKerningFont(253, 255, 0);
  SdCardFont font;
  ASSERT_TRUE(font.load("fixture"));
  ASSERT_EQ(253, font.prewarm(latinPage("ABCD", 0x100, 253).c_str(), 1, false, true, false));
  const EpdFont* epd = font.getEpdFont();
  EXPECT_EQ(-3, epd->getKerning('A', 'B'));
  EXPECT_EQ(-5, epd->getKerning('C', 'D'));
  EXPECT_EQ(0, epd->getKerning(0x100, 0x1FC));
}

TEST(SdCardFontTest, AFailedKernBuildKeepsTheLigatures) {
  makeKerningFont(253, 255, 0, true);
  SdCardFont font;
  ASSERT_TRUE(font.load("fixture"));
  failNextArraySize = 255 * 255;  // the mini kern matrix
  ASSERT_EQ(253, font.prewarm(latinPage("ABCDEF", 0x100, 253).c_str(), 1, false, true, false));
  EXPECT_EQ(0U, failNextArraySize);
  const EpdFont* epd = font.getEpdFont();
  EXPECT_EQ(static_cast<uint32_t>('A'), epd->getLigature('E', 'F'));
  EXPECT_EQ(0, epd->getKerning('A', 'B'));
}

TEST(SdCardFontTest, LigatureRequestsServedFromAKernFreeMiniGetLigatures) {
  makeKerningFont(0, 0, 2, true);  // ligatures, no kern classes
  SdCardFont font;
  ASSERT_TRUE(font.load("fixture"));
  ASSERT_EQ(0, font.prewarm("AEF", 1, false, false, false));  // kern-free prewarm, e.g. a UI string
  ASSERT_EQ(0, font.prewarm("EF", 1, false, true, false));
  EXPECT_EQ(static_cast<uint32_t>('A'), font.getEpdFont()->getLigature('E', 'F'));
}

namespace {
struct Run {
  uint32_t first;
  uint32_t length;
};

// The shape of a frequency-subset CJK font: hundreds of short runs, so its BMP table is packed.
// Gaps and lengths cover one-, two- and three-byte varints.
std::vector<Run> sparseRuns() {
  std::vector<Run> runs;
  uint32_t cp = 0x21;
  for (uint32_t i = 0; i < 400; ++i) {
    const uint32_t length = i % 17 == 0 ? 150 : 1 + i % 3;
    runs.push_back({cp, length});
    cp += length + (i == 200 ? 20000 : i % 11 == 0 ? 130 : i % 5);
  }
  runs.push_back({0xFFFD, 1});
  return runs;
}

uint32_t sparseGlyphIndex(const std::vector<Run>& runs, uint32_t cp) {
  uint32_t index = 0;
  for (const auto& run : runs) {
    if (cp >= run.first && cp < run.first + run.length) return index + cp - run.first;
    index += run.length;
  }
  return UINT32_MAX;
}

TEST(SdCardFontTest, ReleasedLayoutCachesRewarmWithoutChangingFontMetrics) {
  makeKerningFont(0, 2, 2, true);
  SdCardFont font;
  ASSERT_TRUE(font.load("fixture"));
  const EpdFont* epd = font.getEpdFont();
  for (int chapter = 0; chapter < 3; ++chapter) {
    ASSERT_EQ(0, font.buildAdvanceTable("ABCDEF", 1));
    ASSERT_EQ(0, font.prewarm("ABCDEF", 1, false, true, false));
    EXPECT_EQ(32 << 4, font.getAdvance('A', 0));
    EXPECT_EQ(-3, epd->getKerning('A', 'B'));
    EXPECT_EQ(static_cast<uint32_t>('A'), epd->getLigature('E', 'F'));
    ASSERT_NE(nullptr, epd->data->bitmap);

    font.clearCache();  // upstream's releaseResidentCaches()
    font.clearPersistentCache();
    EXPECT_FALSE(font.hasAdvanceTable());
    EXPECT_TRUE(epd->hasCodepoint('A'));
    EXPECT_EQ(epd, font.getEpdFont());
  }
}

constexpr uint16_t SPARSE_BITMAP_BYTES = 8;

void makeSparseFont(uint8_t styles) {
  const auto runs = sparseRuns();
  uint32_t glyphs = 0;
  for (const auto& run : runs) glyphs += run.length;
  const size_t styleBytes = runs.size() * 12 + glyphs * sizeof(EpdGlyph) + glyphs * SPARSE_BITMAP_BYTES;
  const size_t dataStart = 32 + 32 * styles;
  sdFontTestFile.assign(dataStart + styleBytes * styles, 0);
  std::memcpy(sdFontTestFile.data(), "CPFONT\0\0", 8);
  put16(8, CPFONT_VERSION);
  sdFontTestFile[12] = styles;
  for (uint8_t style = 0; style < styles; ++style) {
    const size_t toc = 32 + 32 * style;
    const size_t base = dataStart + styleBytes * style;
    sdFontTestFile[toc] = style;
    put32(toc + 4, runs.size());
    put32(toc + 8, glyphs);
    sdFontTestFile[toc + 12] = 32;
    put16(toc + 13, 32);
    put32(toc + 24, base);
    uint32_t offset = 0;
    for (size_t i = 0; i < runs.size(); ++i) {
      put32(base + i * 12, runs[i].first);
      put32(base + i * 12 + 4, runs[i].first + runs[i].length - 1);
      put32(base + i * 12 + 8, offset);
      offset += runs[i].length;
    }
    const size_t glyphAt = base + runs.size() * 12;
    const size_t bitmapAt = glyphAt + glyphs * sizeof(EpdGlyph);
    for (uint32_t i = 0; i < glyphs; ++i) {
      EpdGlyph glyph{};
      glyph.width = 8;
      glyph.height = 8;
      glyph.advanceX = 8 << 4;
      glyph.top = 8;
      glyph.dataLength = SPARSE_BITMAP_BYTES;
      glyph.dataOffset = i * SPARSE_BITMAP_BYTES;
      std::memcpy(sdFontTestFile.data() + glyphAt + i * sizeof(glyph), &glyph, sizeof(glyph));
      std::memset(sdFontTestFile.data() + bitmapAt + glyph.dataOffset, i % 251, SPARSE_BITMAP_BYTES);
    }
  }
}

std::string utf8(const std::vector<uint32_t>& cps) {
  std::string text;
  for (const uint32_t cp : cps) {
    if (cp < 0x80) {
      text.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
      text.push_back(static_cast<char>(0xC0 | (cp >> 6)));
      text.push_back(static_cast<char>(0x80 | (cp & 63)));
    } else {
      text.push_back(static_cast<char>(0xE0 | (cp >> 12)));
      text.push_back(static_cast<char>(0x80 | ((cp >> 6) & 63)));
      text.push_back(static_cast<char>(0x80 | (cp & 63)));
    }
  }
  return text;
}

void expectSparseLookups(SdCardFont& font, uint8_t style) {
  const auto runs = sparseRuns();
  for (uint32_t cp = 0; cp <= 0xFFFF; ++cp) {
    ASSERT_EQ(sparseGlyphIndex(runs, cp) != UINT32_MAX, font.coversCodepoint(cp, style)) << std::hex << cp;
  }
  // Each run's ends, after the long gap included, resolve to the right glyph.
  std::vector<uint32_t> sample;
  for (size_t i = 0; i < runs.size(); i += 9) {
    sample.push_back(runs[i].first);
    sample.push_back(runs[i].first + runs[i].length - 1);
  }
  sample.push_back(runs[201].first);
  font.clearCache();
  ASSERT_EQ(0, font.prewarm(utf8(sample).c_str(), 1u << style, false, false, false));
  const auto* data = font.getEpdFont(style)->data;
  for (const uint32_t cp : sample) {
    const EpdGlyph* glyph = nullptr;
    for (uint32_t i = 0; i < data->intervalCount; ++i) {
      const auto& interval = data->intervals[i];
      if (cp >= interval.first && cp <= interval.last) glyph = data->glyph + interval.offset + cp - interval.first;
    }
    ASSERT_NE(nullptr, glyph) << std::hex << cp;
    EXPECT_EQ(sparseGlyphIndex(runs, cp) % 251, data->bitmap[glyph->dataOffset]) << std::hex << cp;
  }
}
}  // namespace

TEST(SdCardFontTest, SparseTablesAnswerEveryCodepointFromThePackedIndex) {
  makeSparseFont(1);
  SdCardFont font;
  ASSERT_TRUE(font.load("fixture"));
  expectSparseLookups(font, 0);
}

TEST(SdCardFontTest, StylesShareOnePackedIndex) {
  makeSparseFont(2);
  SdCardFont font;
  ASSERT_TRUE(font.load("fixture"));
  expectSparseLookups(font, 0);
  expectSparseLookups(font, 1);
}

TEST(SdCardFontTest, FontsWithTheSameCoverageShareOneIntervalTable) {
  makeFont();
  size_t firstLoad = 0;
  size_t secondLoad = 0;
  auto first = std::make_unique<SdCardFont>();
  {
    const size_t before = nothrowArrayAllocations;
    ASSERT_TRUE(first->load("fixture"));
    firstLoad = nothrowArrayAllocations - before;
  }
  SdCardFont second;
  {
    const size_t before = nothrowArrayAllocations;
    ASSERT_TRUE(second.load("fixture"));
    secondLoad = nothrowArrayAllocations - before;
  }
  EXPECT_EQ(firstLoad - 1, secondLoad);

  // The table outlives the font that loaded it while another font still uses it.
  first.reset();
  EXPECT_TRUE(second.getEpdFont()->hasCodepoint(FIRST));
  EXPECT_TRUE(second.getEpdFont()->hasCodepoint(0xFFFD));
  EXPECT_FALSE(second.getEpdFont()->hasCodepoint(FIRST - 1));
}

TEST(SdCardFontTest, ACorruptGlyphEntryDrawsAsMissing) {
  makeFont();
  // Glyph 3 claims more bytes than its pixels need, as a corrupt .cpfont does.
  constexpr size_t GLYPH_OFFSET = 64 + 24;
  EpdGlyph glyph{};
  std::memcpy(&glyph, sdFontTestFile.data() + GLYPH_OFFSET + 3 * sizeof(glyph), sizeof(glyph));
  glyph.dataLength = 49335;
  std::memcpy(sdFontTestFile.data() + GLYPH_OFFSET + 3 * sizeof(glyph), &glyph, sizeof(glyph));
  SdCardFont font;
  ASSERT_TRUE(font.load("fixture"));
  ASSERT_EQ(0, font.prewarm(page(FIRST, 5).c_str(), 1, false, false, false));
  const auto* data = font.getEpdFont()->data;
  for (uint32_t cp = FIRST; cp < FIRST + 5; ++cp) {
    const EpdGlyph* found = nullptr;
    for (uint32_t i = 0; i < data->intervalCount; ++i) {
      const auto& interval = data->intervals[i];
      if (cp >= interval.first && cp <= interval.last) found = data->glyph + interval.offset + cp - interval.first;
    }
    ASSERT_NE(nullptr, found);
    if (cp == FIRST + 3) {
      EXPECT_EQ(0, found->dataLength);
      EXPECT_EQ(0, found->width);
    } else {
      EXPECT_EQ(BITMAP_BYTES, found->dataLength);
    }
  }
}

#ifdef BOARD_HAS_PSRAM
TEST(SdCardFontTest, BitmapBatchesReduceReadsAndKeepTheSamePixels) {
  makeFont();
  size_t batchedReads = 0;
  for (bool failPsram : {false, true}) {
    sdFontFailPsram = failPsram;
    SdCardFont font;
    ASSERT_TRUE(font.load("fixture"));
    sdFontTestReads = 0;
    ASSERT_EQ(0, font.prewarm(page(FIRST, 100).c_str(), 1, false, false, false));
    const size_t reads = sdFontTestReads;
    expectPageBitmaps(font, FIRST, 100);
    if (!failPsram)
      batchedReads = reads;
    else
      EXPECT_GE(reads, batchedReads + 90);
    const std::string sparse = page(FIRST, 1) + page(FIRST + 100, 1) + page(FIRST + 250, 1);
    ASSERT_EQ(0, font.prewarm(sparse.c_str(), 1, false, false, false));
    expectPageBitmaps(font, FIRST, 1);
    expectPageBitmaps(font, FIRST + 100, 1);
    expectPageBitmaps(font, FIRST + 250, 1);
    // A batch larger than 16 KiB must cross staging boundaries.
    ASSERT_EQ(0, font.prewarm(page(FIRST, 300).c_str(), 1, false, false, false));
    expectPageBitmaps(font, FIRST, 300);
    font.releaseRenderCaches();
    ASSERT_EQ(0, font.prewarm(page(FIRST + 310, 100).c_str(), 1, false, false, false));
    expectPageBitmaps(font, FIRST + 310, 100);
  }
  sdFontFailPsram = false;
}
#endif
