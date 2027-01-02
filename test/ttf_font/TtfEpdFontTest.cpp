#include <ShapingTokens.h>
#include <TtfEpdFont.h>
#include <esp_heap_caps.h>
#include <gtest/gtest.h>

#include <fstream>

namespace {
struct Stream {
  std::ifstream file{TTF_FIXTURE, std::ios::binary | std::ios::ate};
  size_t reads = 0;

  static unsigned long read(void* ctx, unsigned long offset, unsigned char* data, unsigned long count) {
    auto& stream = *static_cast<Stream*>(ctx);
    if (!count) return 0;
    ++stream.reads;
    stream.file.seekg(offset);
    stream.file.read(reinterpret_cast<char*>(data), count);
    return stream.file.gcount();
  }
};

TEST(TtfEpdFont, SupplementaryAdvanceDefersDrawingAndReusesTheRenderedGlyph) {
  Stream stream;
  ASSERT_TRUE(stream.file);
  TtfEpdFont font;
  font.addStreamSource(TtfEpdFont::Regular, Stream::read, &stream, stream.file.tellg());
  ASSERT_TRUE(font.load(14));
  const auto family = font.family();
  constexpr uint32_t CP = 0x1F600;  // Supplementary character in the SDK's DejaVu Sans fixture.

  heapChecks = 0;
  const auto advance = family.getAdvance(CP);
  ASSERT_GT(advance, 0);
  EXPECT_EQ(heapChecks, 0u);

  stream.reads = 0;
  const auto glyph = family.getGlyph(CP);
  ASSERT_TRUE(glyph);
  EXPECT_GT(glyph->dataLength, 0u);
  EXPECT_EQ(glyph->advanceX, advance);
  EXPECT_GT(stream.reads, 0u);

  stream.reads = 0;
  EXPECT_EQ(family.getAdvance(CP), advance);
  EXPECT_EQ(stream.reads, 0u);

  const auto* face = family.getData();
  for (auto cp : {shaping::glyphToken(1), shaping::advanceToken(16), shaping::OFFSET_TOKEN_BASE}) {
    EXPECT_EQ(face->advanceHandler(face->glyphMissCtx, cp), 0xFFFF);
  }
  EXPECT_EQ(stream.reads, 0u);
}
}  // namespace
