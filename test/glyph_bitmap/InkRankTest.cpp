#include <gtest/gtest.h>

#include <algorithm>
#include <random>
#include <vector>

#include "lib/GfxRenderer/InkRank.h"

// Packs random shades and black lines, then compares the rebuilt planes with planes drawn directly.
TEST(InkRank, RebuildsGraysAndBlackLines) {
  constexpr size_t BYTES = 4800;
  std::mt19937 random(7);
  for (int round = 0; round < 20; ++round) {
    std::vector<uint8_t> base(BYTES), lsb(BYTES), msb(BYTES);
    for (auto& b : base) b = random() % 4 ? 0xFF : random();
    const size_t ink = inkplane::countInk(base.data(), BYTES);
    std::vector<uint32_t> directory(inkplane::Rank::directoryBytes(BYTES) / 4);
    std::vector<uint8_t> packed(inkplane::packedBytes(ink));
    inkplane::Rank rank{base.data(), reinterpret_cast<uint8_t*>(directory.data()), packed.data(), BYTES, packed.size()};
    ASSERT_TRUE(rank.init(directory.size() * 4, ink));

    std::vector<uint8_t> shades(BYTES * 8);
    for (int i = 0; i < 20000; ++i) {
      const int bit = random() % (BYTES * 8);
      const bool marked = !(base[bit / 8] & (128 >> (bit & 7)));
      if (random() % 3 == 0) {
        rank.clear(bit);  // Allowed anywhere
        shades[bit] = 0;
      } else if (marked) {
        const uint8_t shade = 1 + random() % 2;
        rank.paint(bit, shade);
        shades[bit] = std::max(shades[bit], shade);
      }
    }
    ASSERT_TRUE(rank.valid);

    inkplane::ShadeReader reader{packed.data(), packed.size()};
    ASSERT_TRUE(reader.unpack(base.data(), lsb.data(), msb.data(), BYTES));
    for (size_t bit = 0; bit < BYTES * 8; ++bit) {
      const int mask = 128 >> (bit & 7);
      ASSERT_EQ((lsb[bit / 8] & mask) != 0, shades[bit] == 2) << bit;
      ASSERT_EQ((msb[bit / 8] & mask) != 0, shades[bit] != 0) << bit;
    }
  }
}

TEST(InkRank, RefusesGrayWhereTheFrameIsWhite) {
  const std::vector<uint8_t> base(96, 0xFE);
  uint32_t directory[2];
  uint8_t packed[20];
  inkplane::Rank rank{base.data(), reinterpret_cast<uint8_t*>(directory), packed, base.size(), sizeof(packed)};
  ASSERT_TRUE(rank.init(sizeof(directory), 96));
  rank.paint(7, 1);
  EXPECT_TRUE(rank.valid);
  rank.paint(6, 1);
  EXPECT_FALSE(rank.valid);
}
