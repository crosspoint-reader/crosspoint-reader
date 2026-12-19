#include <gtest/gtest.h>

#include <string>
#include <string_view>

#include "util/QrEncoding.h"

namespace {

std::string chunkString(const std::string_view text, const QrEncoding::ChunkSpan span) {
  return std::string(text.substr(span.offset, span.length));
}

bool isValidUtf8(const std::string_view s) {
  size_t i = 0;
  while (i < s.size()) {
    const uint8_t b = static_cast<uint8_t>(s[i]);
    size_t seqLen = 0;
    if ((b & 0x80) == 0) {
      seqLen = 1;
    } else if ((b & 0xE0) == 0xC0) {
      seqLen = 2;
    } else if ((b & 0xF0) == 0xE0) {
      seqLen = 3;
    } else if ((b & 0xF8) == 0xF0) {
      seqLen = 4;
    } else {
      return false;
    }
    if (i + seqLen > s.size()) return false;
    for (size_t j = 1; j < seqLen; ++j) {
      if ((static_cast<uint8_t>(s[i + j]) & 0xC0) != 0x80) return false;
    }
    i += seqLen;
  }
  return true;
}

}  // namespace

TEST(QrEncodingTest, PickVersionMatchesExactByteModeCapacities) {
  EXPECT_EQ(QrEncoding::pickVersion(0), 1);
  EXPECT_EQ(QrEncoding::pickVersion(1), 1);
  EXPECT_EQ(QrEncoding::pickVersion(17), 1);
  EXPECT_EQ(QrEncoding::pickVersion(18), 2);
  EXPECT_EQ(QrEncoding::pickVersion(32), 2);
  EXPECT_EQ(QrEncoding::pickVersion(33), 3);
  EXPECT_EQ(QrEncoding::pickVersion(78), 4);
  EXPECT_EQ(QrEncoding::pickVersion(79), 5);
  EXPECT_EQ(QrEncoding::pickVersion(114), 6);
  EXPECT_EQ(QrEncoding::pickVersion(271), 10);
  EXPECT_EQ(QrEncoding::pickVersion(272), 11);
  EXPECT_EQ(QrEncoding::pickVersion(367), 12);
  EXPECT_EQ(QrEncoding::pickVersion(368), 13);
  EXPECT_EQ(QrEncoding::pickVersion(858), 20);
  EXPECT_EQ(QrEncoding::pickVersion(859), QrEncoding::MAX_QR_VERSION);
  EXPECT_EQ(QrEncoding::pickVersion(3000), QrEncoding::MAX_QR_VERSION);
}

TEST(QrEncodingTest, SelectedVersionNeverUnderestimatesCapacity) {
  for (size_t len = 1; len <= QrEncoding::MAX_BYTE_CAPACITY; ++len) {
    const uint8_t version = QrEncoding::pickVersion(len);
    ASSERT_GE(version, 1);
    ASSERT_LE(version, QrEncoding::MAX_QR_VERSION);
    EXPECT_GE(QrEncoding::BYTE_CAPACITY_LOW[version - 1], len);
    if (version > 1) {
      EXPECT_LT(QrEncoding::BYTE_CAPACITY_LOW[version - 2], len);
    }
  }
}

TEST(QrEncodingTest, SplitChunksHandlesEmptyAndWhitespace) {
  EXPECT_TRUE(QrEncoding::splitChunks("").empty());
  EXPECT_TRUE(QrEncoding::splitChunks("   \n\r\t  ").empty());
  const auto single = QrEncoding::splitChunks("  hello world  ");
  ASSERT_EQ(single.size(), 1u);
  EXPECT_EQ(chunkString("  hello world  ", single[0]), "hello world");
}

TEST(QrEncodingTest, SplitChunksBreaksOnWordBoundaries) {
  std::string text;
  for (int i = 0; i < 120; ++i) {
    if (i > 0) text += ' ';
    text += "passage";
  }

  const auto chunks = QrEncoding::splitChunks(text);
  ASSERT_GT(chunks.size(), 2u);

  std::string reassembled;
  for (size_t i = 0; i < chunks.size(); ++i) {
    EXPECT_LE(chunks[i].length, QrEncoding::MAX_QR_CHUNK_BYTES);
    EXPECT_LE(QrEncoding::pickVersion(chunks[i].length), 12);
    const std::string part = chunkString(text, chunks[i]);
    ASSERT_FALSE(part.empty());
    EXPECT_NE(part.front(), ' ');
    EXPECT_NE(part.back(), ' ');
    if (i > 0) reassembled += ' ';
    reassembled += part;
  }
  EXPECT_EQ(reassembled, text);
}

TEST(QrEncodingTest, SplitChunksPreservesMultibyteUtf8Boundaries) {
  // Mix 2-byte, 3-byte (CJK), and 4-byte (emoji) UTF-8 sequences with no spaces so
  // every split exercises utf8SafeTruncateBuffer().
  std::string text;
  for (int i = 0; i < 60; ++i) {
    text += "\xC3\xA9\xE4\xB8\xAD\xF0\x9F\x93\x96";  // "é中📖" (9 bytes)
  }

  const auto chunks = QrEncoding::splitChunks(text, 40);
  ASSERT_GT(chunks.size(), 5u);

  std::string reassembled;
  for (const auto span : chunks) {
    EXPECT_LE(span.length, 40u);
    const std::string_view view = std::string_view(text).substr(span.offset, span.length);
    EXPECT_TRUE(isValidUtf8(view));
    reassembled += view;
  }
  EXPECT_EQ(reassembled, text);
}

TEST(QrEncodingTest, SplitChunksPreservesParagraphNewlines) {
  const std::string text = std::string(200, 'a') + "\n" + std::string(200, 'b');
  const auto chunks = QrEncoding::splitChunks(text);
  ASSERT_EQ(chunks.size(), 2u);
  EXPECT_LE(chunks[0].length, QrEncoding::MAX_QR_CHUNK_BYTES);
  EXPECT_LE(chunks[1].length, QrEncoding::MAX_QR_CHUNK_BYTES);
  EXPECT_EQ(chunkString(text, chunks[0]) + chunkString(text, chunks[1]), text);

  // Also verify when the newline sits right at the maxBytes boundary.
  const std::string exactBoundary = std::string(QrEncoding::MAX_QR_CHUNK_BYTES, 'x') + "\n" + std::string(50, 'y');
  const auto boundaryChunks = QrEncoding::splitChunks(exactBoundary);
  ASSERT_EQ(boundaryChunks.size(), 2u);
  EXPECT_EQ(chunkString(exactBoundary, boundaryChunks[0]) + chunkString(exactBoundary, boundaryChunks[1]),
            exactBoundary);
}
