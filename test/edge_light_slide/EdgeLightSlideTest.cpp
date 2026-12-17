#include <CrossPointSettings.h>
#include <GfxRenderer.h>
#include <HalFrontlight.h>
#include <MappedInputManager.h>
#include <gtest/gtest.h>
#include <util/SlideSwitch.h>

#include "util/EdgeLightSlide.h"

namespace {

// Screen is 480x800: the edge bands are 38 px wide, a slide needs 60 px of travel,
// and 480 px of travel covers the whole range.
constexpr int LEFT_X = 10;
constexpr int RIGHT_X = 470;
constexpr int START_Y = 400;
constexpr int BOTTOM_Y = 780;  // far enough down to ask for "off" from any level
constexpr int TOP_Y = 200;

class EdgeLightSlideTest : public ::testing::Test {
 protected:
  void SetUp() override {
    Frontlight = {};
    SETTINGS = {};
    testSlideSwitchOwnsLight = false;
  }

  // One input frame with the finger at (x, y).
  EdgeLightSlide::State touch(const int x, const int y) {
    input.down = true;
    input.touchX = x;
    input.touchY = y;
    return slide.update(input, renderer);
  }
  EdgeLightSlide::State lift() {
    input.down = false;
    return slide.update(input, renderer);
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
  EXPECT_EQ(touch(LEFT_X, START_Y), EdgeLightSlide::State::Idle);
  EXPECT_EQ(touch(LEFT_X, START_Y - 30), EdgeLightSlide::State::Idle);  // too short to be a slide
  EXPECT_EQ(touch(LEFT_X, TOP_Y), EdgeLightSlide::State::TookOver);
  EXPECT_TRUE(input.takenOver);
  EXPECT_GT(Frontlight.brightness(), 50);
  EXPECT_EQ(touch(LEFT_X, TOP_Y), EdgeLightSlide::State::Active);
  EXPECT_EQ(SETTINGS.saves, 0);

  EXPECT_EQ(lift(), EdgeLightSlide::State::Active);
  EXPECT_EQ(input.suppressed, 1);  // the lift is neither a tap nor a swipe
  EXPECT_EQ(SETTINGS.saves, 1);
  EXPECT_EQ(SETTINGS.frontlightBrightness, Frontlight.brightness());
  EXPECT_EQ(SETTINGS.frontlightOn, 1);
  EXPECT_EQ(lift(), EdgeLightSlide::State::Idle);
  EXPECT_EQ(SETTINGS.saves, 1);
}

TEST_F(EdgeLightSlideTest, SlidingDownSwitchesOffAndBackUpSwitchesOn) {
  touch(LEFT_X, START_Y);
  touch(LEFT_X, BOTTOM_Y);
  EXPECT_FALSE(Frontlight.isOn());
  EXPECT_EQ(Frontlight.brightness(), 1);
  touch(LEFT_X, START_Y - 100);
  EXPECT_TRUE(Frontlight.isOn());
  touch(LEFT_X, BOTTOM_Y);
  EXPECT_FALSE(Frontlight.isOn());

  lift();
  EXPECT_EQ(SETTINGS.frontlightOn, 0);
}

TEST_F(EdgeLightSlideTest, WithTheLightOffOnlyASlideUpOnTheLeftEdgeIsTaken) {
  Frontlight.setOn(false);
  SETTINGS.frontlightOn = 0;

  touch(RIGHT_X, START_Y);
  EXPECT_EQ(touch(RIGHT_X, TOP_Y), EdgeLightSlide::State::Idle);
  EXPECT_EQ(Frontlight.warmth(), 50);
  lift();

  touch(LEFT_X, START_Y);
  EXPECT_EQ(touch(LEFT_X, BOTTOM_Y), EdgeLightSlide::State::Idle);
  lift();
  EXPECT_FALSE(Frontlight.isOn());

  touch(LEFT_X, START_Y);
  EXPECT_EQ(touch(LEFT_X, TOP_Y), EdgeLightSlide::State::TookOver);
  EXPECT_TRUE(Frontlight.isOn());
  lift();
  EXPECT_EQ(SETTINGS.frontlightOn, 1);
}

TEST_F(EdgeLightSlideTest, WarmthFollowsTheFingerOnTheRightEdge) {
  touch(RIGHT_X, START_Y);
  EXPECT_EQ(touch(RIGHT_X, TOP_Y), EdgeLightSlide::State::TookOver);
  EXPECT_GT(Frontlight.warmth(), 50);
  EXPECT_EQ(Frontlight.brightness(), 50);
  lift();
  EXPECT_EQ(SETTINGS.frontlightWarmth, Frontlight.warmth());
}

// A button toggles the light before the slide has switched anything.
TEST_F(EdgeLightSlideTest, ButtonToggleBeforeTheSlideSwitchesStays) {
  touch(LEFT_X, START_Y);
  touch(LEFT_X, START_Y + 100);
  ASSERT_TRUE(Frontlight.isOn());

  buttonToggle();  // off
  touch(LEFT_X, START_Y - 100);
  EXPECT_FALSE(Frontlight.isOn());  // sliding up does not switch it back on

  touch(LEFT_X, BOTTOM_Y);
  buttonToggle();  // on, with the finger at the bottom
  touch(LEFT_X, BOTTOM_Y);
  EXPECT_TRUE(Frontlight.isOn());         // the slide does not switch it off again
  EXPECT_EQ(Frontlight.brightness(), 1);  // it stops at the lowest level instead

  lift();
  EXPECT_EQ(SETTINGS.frontlightOn, 1);
}

// A button toggles the light after the slide switched it off.
TEST_F(EdgeLightSlideTest, ButtonToggleAfterTheSlideSwitchedOffStays) {
  touch(LEFT_X, START_Y);
  touch(LEFT_X, BOTTOM_Y);
  ASSERT_FALSE(Frontlight.isOn());

  buttonToggle();  // on
  touch(LEFT_X, BOTTOM_Y);
  EXPECT_TRUE(Frontlight.isOn());

  buttonToggle();  // off again
  touch(LEFT_X, START_Y - 100);
  EXPECT_FALSE(Frontlight.isOn());  // sliding up does not switch it back on

  lift();
  EXPECT_FALSE(Frontlight.isOn());
  EXPECT_EQ(SETTINGS.frontlightOn, 0);
}

// A cancelled slide (screen change) must not save its own on/off choice over the button's.
TEST_F(EdgeLightSlideTest, CancelAfterAButtonToggleKeepsTheButtonState) {
  Frontlight.setOn(false);
  SETTINGS.frontlightOn = 0;
  touch(LEFT_X, START_Y);
  touch(LEFT_X, TOP_Y);
  ASSERT_TRUE(Frontlight.isOn());

  buttonToggle();  // off
  touch(LEFT_X, TOP_Y);
  slide.cancel(input);
  EXPECT_EQ(SETTINGS.frontlightOn, 0);
  EXPECT_FALSE(input.takenOver);
}

TEST_F(EdgeLightSlideTest, SlideSwitchKeepsOnOffAndTheSlideStopsAtTheLowestLevel) {
  testSlideSwitchOwnsLight = true;
  touch(LEFT_X, START_Y);
  touch(LEFT_X, BOTTOM_Y);
  EXPECT_TRUE(Frontlight.isOn());
  EXPECT_EQ(Frontlight.brightness(), 1);
  lift();
  EXPECT_EQ(SETTINGS.frontlightOn, 1);
}

TEST_F(EdgeLightSlideTest, DriftingInwardEndsTheSlideAndSuppressesTheContact) {
  touch(LEFT_X, START_Y);
  touch(LEFT_X, TOP_Y);
  const auto level = Frontlight.brightness();
  EXPECT_EQ(touch(200, TOP_Y), EdgeLightSlide::State::Active);
  EXPECT_EQ(input.suppressed, 1);
  EXPECT_EQ(SETTINGS.frontlightBrightness, level);
  EXPECT_EQ(touch(200, START_Y), EdgeLightSlide::State::Idle);
  EXPECT_EQ(Frontlight.brightness(), level);
}

}  // namespace
