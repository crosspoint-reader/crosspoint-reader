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

TEST(EdgeLightLevel, OneBrightnessSlideReachesOff) {
  // No stop at the lowest level: a long slide down asks for "off".
  EXPECT_EQ(edge_light_level::brightnessTarget(100, 480, HEIGHT, true), 0);
  EXPECT_EQ(edge_light_level::brightnessTarget(40, 480, HEIGHT, true), 0);
  // From the lowest level the shortest slide down is enough.
  EXPECT_EQ(edge_light_level::brightnessTarget(1, 60, HEIGHT, true), 0);
  // Sliding back up in the same touch asks for a level again.
  EXPECT_GE(edge_light_level::brightnessTarget(1, -60, HEIGHT, true), 2);
}

TEST(EdgeLightLevel, SlideSwitchOwnedLightStopsAtLowestLevel) {
  EXPECT_EQ(edge_light_level::brightnessTarget(100, 480, HEIGHT, false), 1);
  EXPECT_EQ(edge_light_level::brightnessTarget(1, 60, HEIGHT, false), 1);
  EXPECT_EQ(edge_light_level::brightnessTarget(50, -480, HEIGHT, false), 100);
}

TEST(EdgeLightLevel, SmallScreensKeepAUsableRange) {
  EXPECT_EQ(edge_light_level::bandWidth(480), 38);
  EXPECT_EQ(edge_light_level::bandWidth(200), 32);
  // The full-range travel never drops to or below the minimum travel.
  EXPECT_EQ(edge_light_level::levelChange(60, 90), 1);
  EXPECT_EQ(edge_light_level::levelChange(61, 90), 100);
}
