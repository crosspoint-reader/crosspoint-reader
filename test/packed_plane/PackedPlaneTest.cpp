#include <GfxRenderer/PackedPlane.h>
#include <gtest/gtest.h>

#include <random>
#include <vector>

namespace {
constexpr size_t ROW = 100, ROWS = 480, BAND = 48;
const auto always = [](size_t) { return true; };

bool pack(PackedPlane& plane, const std::vector<uint32_t>& page) {
  auto copy = page;
  auto* bytes = reinterpret_cast<uint8_t*>(copy.data());
  for (size_t y = 0; y < ROWS; y += BAND) {
    if (!plane.add(bytes + y * ROW, BAND * ROW, ROW, always)) return false;
  }
  return true;
}

TEST(PackedPlaneTest, ReturnsThePageThatWasAdded) {
  std::mt19937 random(1);
  for (int percent = 0; percent <= 25; percent += 5) {
    std::vector<uint32_t> page(ROW * ROWS / 4), out(page.size());
    for (size_t i = 0; i < ROW * ROWS; ++i) {
      reinterpret_cast<uint8_t*>(page.data())[i] = static_cast<int>(random() % 100) < percent ? random() : 0xFF;
    }
    PackedPlane plane;
    ASSERT_TRUE(pack(plane, page)) << percent;
    EXPECT_EQ(plane.length(), ROW * ROWS);
    plane.unpack(reinterpret_cast<uint8_t*>(out.data()), ROW);
    EXPECT_EQ(out, page) << percent;
  }
}

TEST(PackedPlaneTest, KeepsStripesSmall) {
  std::vector<uint32_t> page(ROW * ROWS / 4, 0x0F0F0F0Fu), out(page.size());
  PackedPlane plane;
  ASSERT_TRUE(pack(plane, page));
  EXPECT_EQ(plane.memory(), PackedPlane::CHUNK);
  plane.unpack(reinterpret_cast<uint8_t*>(out.data()), ROW);
  EXPECT_EQ(out, page);
}

TEST(PackedPlaneTest, IsEmptyWhenThePageIsTooLargeOrMemoryIsShort) {
  std::mt19937 random(2);
  std::vector<uint32_t> page(ROW * ROWS / 4);
  for (auto& word : page) word = random();
  PackedPlane plane;
  EXPECT_FALSE(pack(plane, page));
  EXPECT_EQ(plane.length(), 0u);
  EXPECT_EQ(plane.memory(), 0u);
  EXPECT_FALSE(plane.add(reinterpret_cast<uint8_t*>(page.data()), BAND * ROW, ROW, [](size_t) { return false; }));
  EXPECT_EQ(plane.memory(), 0u);
}
}  // namespace
