#include <CrossPointSettings.h>
#include <GfxRenderer.h>
#include <HalFrontlight.h>
#include <MappedInputManager.h>
#include <gtest/gtest.h>

#include "util/EdgeLightSlide.h"

namespace {

using TouchView = MappedInputManager::TouchView;

// Screen is 480x800: the edge bands are 38 px wide, a slide needs 60 px of travel,
// and 480 px of travel covers the whole range.
constexpr int LEFT_X = 10;
constexpr int RIGHT_X = 470;
constexpr int START_Y = 400;
constexpr int BOTTOM_Y = 780;  // far enough down to reach the lowest level from any level
constexpr int TOP_Y = 200;

class EdgeLightSlideTest : public ::testing::Test {
 protected:
  void SetUp() override {
    Frontlight = {};
    SETTINGS = {};
  }

  // One input frame with the finger at (x, y); returns what the activity sees.
  TouchView touch(const int x, const int y) {
    input.down = true;
    input.touchX = x;
    input.touchY = y;
    slide.update(input, renderer);
    return input.view;
  }
  TouchView lift() {
    input.down = false;
    slide.update(input, renderer);
    return input.view;
  }
  // What a power or home button action does: it switches the light and saves.
  void buttonToggle() {
    Frontlight.setOn(!Frontlight.isOn());
    SETTINGS.frontlightOn = Frontlight.isOn() ? 1 : 0;
  }

  MappedInputManager input;
  GfxRenderer renderer;
  EdgeLightSlide slide;
};

TEST_F(EdgeLightSlideTest, BrightnessFollowsTheFingerAndIsSavedOnceOnLift) {
  EXPECT_EQ(touch(LEFT_X, START_Y), TouchView::Live);
  EXPECT_EQ(touch(LEFT_X, START_Y - 30), TouchView::Live);  // too short to be a slide
  EXPECT_EQ(touch(LEFT_X, TOP_Y), TouchView::Released);
  EXPECT_GT(Frontlight.brightness(), 50);
  EXPECT_EQ(touch(LEFT_X, TOP_Y), TouchView::Hidden);
  EXPECT_EQ(SETTINGS.saves, 0);

  EXPECT_EQ(lift(), TouchView::Live);
  EXPECT_EQ(input.suppressed, 1);  // the lift is neither a tap nor a swipe
  EXPECT_EQ(SETTINGS.saves, 1);
  EXPECT_EQ(SETTINGS.frontlightBrightness, Frontlight.brightness());
  EXPECT_EQ(SETTINGS.frontlightOn, 1);
  EXPECT_EQ(lift(), TouchView::Live);
  EXPECT_EQ(SETTINGS.saves, 1);
}

TEST_F(EdgeLightSlideTest, WarmthFollowsTheFingerOnTheRightEdge) {
  touch(RIGHT_X, START_Y);
  EXPECT_EQ(touch(RIGHT_X, TOP_Y), TouchView::Released);
  EXPECT_GT(Frontlight.warmth(), 50);
  EXPECT_EQ(Frontlight.brightness(), 50);
  lift();
  EXPECT_EQ(SETTINGS.frontlightWarmth, Frontlight.warmth());
}

TEST_F(EdgeLightSlideTest, BrightnessStopsAtOneAndTheLightStaysOn) {
  touch(LEFT_X, START_Y);
  touch(LEFT_X, BOTTOM_Y);
  EXPECT_TRUE(Frontlight.isOn());
  EXPECT_EQ(Frontlight.brightness(), 1);
  lift();
  EXPECT_EQ(SETTINGS.frontlightBrightness, 1);
  EXPECT_EQ(SETTINGS.frontlightOn, 1);
}

TEST_F(EdgeLightSlideTest, WithTheLightOffNoSlideIsTaken) {
  Frontlight.setOn(false);
  for (const int x : {LEFT_X, RIGHT_X}) {
    touch(x, START_Y);
    EXPECT_EQ(touch(x, TOP_Y), TouchView::Live);
    lift();
  }
  EXPECT_FALSE(Frontlight.isOn());
  EXPECT_EQ(Frontlight.brightness(), 50);
  EXPECT_EQ(Frontlight.warmth(), 50);
  EXPECT_EQ(SETTINGS.saves, 0);
}

TEST_F(EdgeLightSlideTest, SwitchingTheLightOffEndsTheSlideAtItsLastLevel) {
  touch(LEFT_X, START_Y);
  touch(LEFT_X, START_Y + 100);
  const auto level = Frontlight.brightness();
  buttonToggle();  // off
  EXPECT_EQ(touch(LEFT_X, TOP_Y), TouchView::Live);
  EXPECT_EQ(input.suppressed, 1);
  EXPECT_EQ(SETTINGS.frontlightBrightness, level);

  buttonToggle();  // on again, with the finger still down
  touch(LEFT_X, TOP_Y);
  EXPECT_EQ(Frontlight.brightness(), level);
  EXPECT_EQ(SETTINGS.frontlightOn, 1);
}

// Sleep switches the light off and then cancels the slide.
TEST_F(EdgeLightSlideTest, CancelSavesTheLevelAndLeavesOnOffAlone) {
  touch(LEFT_X, START_Y);
  touch(LEFT_X, TOP_Y);
  const auto level = Frontlight.brightness();
  Frontlight.setOn(false);
  slide.cancel(input);
  EXPECT_EQ(SETTINGS.frontlightBrightness, level);
  EXPECT_EQ(SETTINGS.frontlightOn, 1);
  EXPECT_EQ(input.suppressed, 1);
  EXPECT_EQ(input.view, TouchView::Live);
}

TEST_F(EdgeLightSlideTest, ASlideSavesOnlyTheLevelItControls) {
  SETTINGS.frontlightBrightness = 80;  // saved from the web page, not applied yet
  touch(RIGHT_X, START_Y);
  touch(RIGHT_X, TOP_Y);
  lift();
  EXPECT_EQ(SETTINGS.frontlightWarmth, Frontlight.warmth());
  EXPECT_EQ(SETTINGS.frontlightBrightness, 80);
}

TEST_F(EdgeLightSlideTest, DriftingInwardEndsTheSlideAndSuppressesTheContact) {
  touch(LEFT_X, START_Y);
  touch(LEFT_X, TOP_Y);
  const auto level = Frontlight.brightness();
  EXPECT_EQ(touch(200, TOP_Y), TouchView::Live);
  EXPECT_EQ(input.suppressed, 1);
  EXPECT_EQ(SETTINGS.frontlightBrightness, level);
  EXPECT_EQ(touch(200, START_Y), TouchView::Live);
  EXPECT_EQ(Frontlight.brightness(), level);
}

TEST_F(EdgeLightSlideTest, MinimumTravelChangesTheLevelByOne) {
  touch(LEFT_X, START_Y);
  EXPECT_EQ(touch(LEFT_X, START_Y - 59), TouchView::Live);
  EXPECT_EQ(Frontlight.brightness(), 50);
  touch(LEFT_X, START_Y - 60);
  EXPECT_EQ(Frontlight.brightness(), 51);
}

TEST_F(EdgeLightSlideTest, SixtyPercentOfTheHeightCoversTheRange) {
  Frontlight.setWarmth(0);
  touch(RIGHT_X, 650);
  touch(RIGHT_X, 650 - 479);
  EXPECT_EQ(Frontlight.warmth(), 99);
  touch(RIGHT_X, 650 - 480);
  EXPECT_EQ(Frontlight.warmth(), 100);
}

TEST_F(EdgeLightSlideTest, SmallScreensKeepAUsableRange) {
  renderer.width = 200;  // the band keeps its 32 px minimum
  renderer.height = 90;
  Frontlight.setWarmth(0);
  touch(168, 75);
  touch(168, 75 - 60);
  EXPECT_EQ(Frontlight.warmth(), 1);
  touch(168, 75 - 61);
  EXPECT_EQ(Frontlight.warmth(), 100);
}

}  // namespace
