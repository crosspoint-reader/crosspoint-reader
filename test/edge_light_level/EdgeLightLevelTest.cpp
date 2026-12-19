#include <gtest/gtest.h>

#include "util/EdgeLightLevel.h"

namespace {
constexpr int HEIGHT = 800;  // minimum travel 60, full range at 480
}

TEST(EdgeLightLevel, ShortTravelDoesNothing) {
  EXPECT_EQ(edge_light_level::minimumTravel(HEIGHT), 60);
  EXPECT_EQ(edge_light_level::levelChange(59, HEIGHT), 0);
  EXPECT_EQ(edge_light_level::levelChange(60, HEIGHT), 1);
  EXPECT_EQ(edge_light_level::target(50, -59, HEIGHT), 50);
}

TEST(EdgeLightLevel, SixtyPercentOfTheHeightCoversTheRange) {
  EXPECT_EQ(edge_light_level::levelChange(480, HEIGHT), 100);
  EXPECT_EQ(edge_light_level::levelChange(799, HEIGHT), 100);
  EXPECT_EQ(edge_light_level::target(0, -480, HEIGHT), 100);
  EXPECT_EQ(edge_light_level::target(100, 480, HEIGHT), 0);
}

TEST(EdgeLightLevel, UpRaisesAndDownLowers) {
  EXPECT_GT(edge_light_level::target(50, -200, HEIGHT), 50);
  EXPECT_LT(edge_light_level::target(50, 200, HEIGHT), 50);
  EXPECT_EQ(edge_light_level::target(90, -480, HEIGHT), 100);
}

TEST(EdgeLightLevel, SmallScreensKeepAUsableRange) {
  EXPECT_EQ(edge_light_level::bandWidth(480), 38);
  EXPECT_EQ(edge_light_level::bandWidth(200), 32);
  // The full-range travel never drops to or below the minimum travel.
  EXPECT_EQ(edge_light_level::levelChange(60, 90), 1);
  EXPECT_EQ(edge_light_level::levelChange(61, 90), 100);
}
