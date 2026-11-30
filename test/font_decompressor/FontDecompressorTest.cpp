#include <gtest/gtest.h>
#include <zlib.h>

#include <cstdlib>
#include <cstring>
#include <vector>

#include "Arduino.h"
#include "EpdFont.h"
#include "EpdFontFamily.h"
#include "FontAlloc.h"
#include "FontDecompressor.h"
#include "builtinFonts/notosansjp_joyo_12_regular.h"
#include "builtinFonts/notoserif_14_regular.h"
#include "builtinFonts/symbols_14_regular.h"
#include "builtinFonts/ubuntu_10_bold.h"
#include "builtinFonts/ubuntu_10_regular.h"
#include "builtinFonts/ubuntu_12_bold.h"
#include "builtinFonts/ubuntu_12_regular.h"
#include "builtinFonts/ubuntu_8_regular.h"

namespace {
bool failAllocation = false;
size_t liveAllocations = 0;
size_t largestAllocation = 0;

struct FontCase {
  const EpdFontData* data;
  uint32_t glyphCount;
  uint64_t bitmapHash;
};

// FNV-1a of the original uncompressed bitmaps, before enabling compression.
constexpr FontCase UI_FONTS[] = {
    {&ubuntu_8_regular, 1313, 0xb8a475895d602eabULL},  {&ubuntu_10_bold, 1313, 0xb24201ba64fc7bcaULL},
    {&ubuntu_10_regular, 1313, 0xe8cffa32a0a1e1a1ULL}, {&ubuntu_12_bold, 1313, 0x5c4b9b1083abff1cULL},
    {&ubuntu_12_regular, 1313, 0xa6086bf6b46a7ff6ULL},
};

class FontDecompressorTest : public testing::Test {
 protected:
  void SetUp() override {
    failAllocation = false;
    largestAllocation = 0;
    ASSERT_EQ(liveAllocations, 0u);
  }
  void TearDown() override {
    failAllocation = false;
    EXPECT_EQ(liveAllocations, 0u);
  }
};
}  // namespace

extern "C" void* fiFontMalloc(size_t size) {
  if (failAllocation) return nullptr;
  void* p = std::malloc(size);
  if (p) {
    ++liveAllocations;
    if (size > largestAllocation) largestAllocation = size;
  }
  return p;
}

extern "C" void fiFontFree(void* p) {
  if (p) --liveAllocations;
  std::free(p);
}

// Firmware discards uzlib's unused checksum wrapper; font groups are raw DEFLATE.
extern "C" uint32_t uzlib_adler32(const void*, unsigned int, uint32_t) {
  ADD_FAILURE() << "Font decompression requested a zlib checksum";
  return 0;
}
extern "C" uint32_t uzlib_crc32(const void*, unsigned int, uint32_t) {
  ADD_FAILURE() << "Font decompression requested a gzip checksum";
  return 0;
}

TEST_F(FontDecompressorTest, EveryUiGlyphMatchesOriginalPackedPixels) {
  FontDecompressor decoder;
  for (const auto& font : UI_FONTS) {
    uint64_t hash = 14695981039346656037ULL;
    for (uint32_t i = 0; i < font.glyphCount; ++i) {
      const auto& glyph = font.data->glyph[i];
      if (glyph.dataLength == 0) continue;  // No bitmap is served for an empty glyph.
      const auto* bits = decoder.getBitmap(font.data, &glyph, i);
      ASSERT_NE(bits, nullptr);
      for (uint16_t j = 0; j < glyph.dataLength; ++j) hash = (hash ^ bits[j]) * 1099511628211ULL;
    }
    EXPECT_EQ(hash, font.bitmapHash);
  }
  EXPECT_LE(largestAllocation, 4096u);
  EXPECT_EQ(liveAllocations, 1u);  // Shared hot group; 1-bit glyphs need no scratch buffer.
}

TEST_F(FontDecompressorTest, ReaderPrewarmMatchesHotGroup) {
  for (const EpdFontData* font : {&notoserif_14_regular}) {
    FontDecompressor decoder;
    EpdFont lookup(font);
    // Include space and glyphs whose rows do not end on a byte boundary.
    const char* text = " !AMWag";
    std::vector<std::vector<uint8_t>> expected;
    for (const char* p = text; *p; ++p) {
      EpdGlyph scratch;
      uint32_t index = 0;
      ASSERT_NE(lookup.getGlyph(static_cast<unsigned char>(*p), scratch, &index), nullptr);
      const auto& glyph = font->glyph[index];
      if (glyph.dataLength == 0) {
        expected.emplace_back();
      } else {
        const auto* bits = decoder.getBitmap(font, &glyph, index);
        ASSERT_NE(bits, nullptr);
        expected.emplace_back(bits, bits + glyph.dataLength);
      }
    }
    decoder.clearCache();
    ASSERT_EQ(decoder.prewarmCache(font, text), 0);
    const auto misses = decoder.getStats().cacheMisses;
    for (size_t i = 0; text[i]; ++i) {
      EpdGlyph scratch;
      uint32_t index = 0;
      ASSERT_NE(lookup.getGlyph(static_cast<unsigned char>(text[i]), scratch, &index), nullptr);
      const auto& glyph = font->glyph[index];
      if (glyph.dataLength == 0) continue;  // No bitmap is served for an empty glyph.
      const auto* bits = decoder.getBitmap(font, &glyph, index);
      ASSERT_NE(bits, nullptr);
      EXPECT_EQ(std::vector<uint8_t>(bits, bits + glyph.dataLength), expected[i]);
    }
    EXPECT_EQ(decoder.getStats().cacheMisses, misses);
  }
}

TEST_F(FontDecompressorTest, AllocationFailureCanRetryWithoutStaleGroupOrLeaks) {
  FontDecompressor decoder;
  const auto* font = &ubuntu_10_regular;
  EpdFont lookup(font);
  EpdGlyph scratch;
  uint32_t index = 0;
  const auto* glyph = lookup.getGlyph('A', scratch, &index);
  ESP.maxAllocHeap = 1000;
  failAllocation = true;
  EXPECT_EQ(decoder.getBitmap(font, glyph, index), nullptr);
  EXPECT_GT(decoder.prewarmCache(&notoserif_14_regular, "A"), 0);
  EXPECT_EQ(liveAllocations, 0u);
  failAllocation = false;
  ESP.maxAllocHeap = UINT32_MAX;  // A failed group is retried once the heap has grown.
  ASSERT_NE(decoder.getBitmap(font, glyph, index), nullptr);
  decoder.clearCache();
  EXPECT_EQ(liveAllocations, 0u);
  EXPECT_EQ(decoder.prewarmCache(font, "A"), 0);
}

TEST_F(FontDecompressorTest, UiPrewarmLeavesAllReaderStyleSlotsAvailable) {
  FontDecompressor decoder;
  for (const auto& font : UI_FONTS) EXPECT_EQ(decoder.prewarmCache(font.data, "Menu"), 0);
  EXPECT_EQ(liveAllocations, 0u);
  for (int i = 0; i < FontDecompressor::MAX_PAGE_SLOTS; ++i) {
    EXPECT_EQ(decoder.prewarmCache(&notoserif_14_regular, "Reader"), 0);
  }
}

namespace {
// The test fonts are full records, so a glyph's address identifies it.
const EpdGlyph* glyphOf(const EpdFont& font, uint32_t cp) {
  EpdGlyph scratch;
  return font.getGlyph(cp, scratch);
}
const EpdGlyph* familyGlyph(const EpdFontFamily& family, uint32_t cp) {
  EpdGlyph scratch;
  return family.getGlyph(cp, scratch, EpdFontFamily::REGULAR, nullptr);
}
const EpdGlyph* familyResident(const EpdFontFamily& family, uint32_t cp) {
  EpdGlyph scratch;
  return family.getGlyphResident(cp, scratch);
}
}  // namespace

TEST(EpdFontFamilyTest, JoyoVariantDrawsAsTheFormTheFontCarries) {
  EpdFont joyo(&notosansjp_joyo_12_regular);
  const EpdFontFamily family(12, &joyo);
  // The subset has 叱 and 塡 but not 𠮟 or 填: each is drawn as its partner, glyph and data alike.
  for (const auto [missing, carried] : {std::pair<uint32_t, uint32_t>{0x20B9F, 0x53F1}, {0x586B, 0x5861}}) {
    ASSERT_FALSE(joyo.hasCodepoint(missing));
    ASSERT_NE(glyphOf(joyo, carried), nullptr);
    EXPECT_EQ(familyGlyph(family, missing), glyphOf(joyo, carried));
    EXPECT_EQ(familyResident(family, missing), glyphOf(joyo, carried));
    EXPECT_EQ(family.getDataForGlyph(missing), joyo.data);
  }
  // A kanji with no partner still falls through to the missing-glyph path.
  EXPECT_NE(familyGlyph(family, 0x20B9E), glyphOf(joyo, 0x53F1));
}

TEST(EpdFontFamilyTest, SymbolFallbackDrawsIpaAndStarsNoOtherFontHas) {
  EpdFont reader(&notoserif_14_regular);
  EpdFont joyo(&notosansjp_joyo_12_regular);
  EpdFont symbols(&symbols_14_regular);
  const EpdFontFamily readerFamily(14, &reader);
  const EpdFontFamily joyoFamily(12, &joyo);
  const EpdFontFamily symbolFamily(14, &symbols);
  EpdFontFamily::setBuiltinFallback(&joyoFamily);
  EpdFontFamily::setSymbolFallback(&symbolFamily);
  // A French pronunciation (ʁ), a definition bullet (∙) and a Migaku frequency star.
  for (const uint32_t cp : {0x0281u, 0x2219u, 0x2605u}) {
    ASSERT_FALSE(reader.hasCodepoint(cp));
    ASSERT_FALSE(joyo.hasCodepoint(cp));
    ASSERT_NE(glyphOf(symbols, cp), nullptr);
    EXPECT_EQ(familyGlyph(readerFamily, cp), glyphOf(symbols, cp));
    EXPECT_EQ(familyResident(readerFamily, cp), glyphOf(symbols, cp));
    EXPECT_EQ(readerFamily.getDataForGlyph(cp), symbols.data);
  }
  // A glyph the reader font has is still its own.
  EXPECT_EQ(familyGlyph(readerFamily, 'a'), glyphOf(reader, 'a'));
  EpdFontFamily::setSymbolFallback(nullptr);
  EpdFontFamily::setBuiltinFallback(nullptr);
}

namespace {

// Byte-aligned 2-bit rows, as fontconvert stores them before DEFLATE. Each glyph
// is 5x1, so a row spans two bytes and getBitmap must repack it.
constexpr uint8_t kAligned[] = {0x11, 0x40, 0x22, 0x80, 0x33, 0xC0};

std::vector<uint8_t> rawDeflate(const uint8_t* data, size_t size) {
  z_stream zs{};
  EXPECT_EQ(deflateInit2(&zs, 9, Z_DEFLATED, -15, 9, Z_DEFAULT_STRATEGY), Z_OK);
  std::vector<uint8_t> out(deflateBound(&zs, size));
  zs.next_in = const_cast<uint8_t*>(data);
  zs.avail_in = size;
  zs.next_out = out.data();
  zs.avail_out = out.size();
  EXPECT_EQ(deflate(&zs, Z_FINISH), Z_STREAM_END);
  out.resize(zs.total_out);
  deflateEnd(&zs);
  return out;
}

}  // namespace

// Compact records decode into caller scratch, so getBitmap cannot recover the glyph
// index from the pointer. The index must come from the lookup that found the glyph,
// including when the glyph is served by a family's fallback font.
TEST(FontDecompressor, CompactCompressedGlyphsUseTheLookupIndex) {
  const auto compressed = rawDeflate(kAligned, sizeof(kAligned));
  const EpdBuiltinGlyph glyphs[] = {{5, 1, 80, 0, 1, 0}, {5, 1, 80, 0, 1, 2}, {5, 1, 80, 0, 1, 4}};
  const EpdUnicodeInterval intervals[] = {{'A', 'C', 0}};
  const EpdFontGroup groups[] = {{0, static_cast<uint32_t>(compressed.size()), sizeof(kAligned), 3, 0}};
  EpdFontData builtinData{};
  builtinData.bitmap = compressed.data();
  builtinData.builtinGlyphs = glyphs;
  builtinData.intervals = intervals;
  builtinData.intervalCount = 1;
  builtinData.is2Bit = true;
  builtinData.groups = groups;
  builtinData.groupCount = 1;
  const EpdFont builtinFont(&builtinData);
  const EpdFontFamily builtin(12, &builtinFont);

  // The primary face only covers 'A', so 'B' and 'C' come from the built-in fallback.
  const EpdGlyph customGlyphs[] = {{5, 1, 80, 0, 1, 2, 0}};
  const EpdUnicodeInterval customIntervals[] = {{'A', 'A', 0}};
  const uint8_t customBitmap[] = {0xFF, 0xC0};
  EpdFontData customData{};
  customData.bitmap = customBitmap;
  customData.glyph = customGlyphs;
  customData.intervals = customIntervals;
  customData.intervalCount = 1;
  customData.is2Bit = true;
  const EpdFont customFont(&customData);
  EpdFontFamily family(12, &customFont);
  family.setGlyphFallback(&builtin);

  FontDecompressor fd;
  ASSERT_TRUE(fd.init());
  const uint8_t expected[][2] = {{0x22, 0x80}, {0x33, 0xC0}};
  for (int pass = 0; pass < 2; pass++) {
    // Pass 0 decompresses through the hot group; pass 1 reads the page buffer.
    if (pass == 1) ASSERT_EQ(fd.prewarmCache(&builtinData, "BC"), 0);
    for (uint32_t i = 0; i < 2; i++) {
      EpdGlyph scratch;
      GlyphBitmapSource source;
      const EpdGlyph* glyph = family.getGlyph('B' + i, scratch, EpdFontFamily::REGULAR, &source);
      ASSERT_EQ(glyph, &scratch);
      ASSERT_EQ(source.font, &builtinData);
      EXPECT_EQ(source.index, i + 1);
      EXPECT_EQ(glyph->dataLength, 2);
      const uint8_t* bitmap = fd.getBitmap(source.font, glyph, source.index);
      ASSERT_NE(bitmap, nullptr);
      EXPECT_EQ(bitmap[0], expected[i][0]) << "pass " << pass << " glyph " << i;
      EXPECT_EQ(bitmap[1], expected[i][1]) << "pass " << pass << " glyph " << i;
    }
  }
}
