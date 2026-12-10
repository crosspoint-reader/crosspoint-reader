// Legacy callers keep logical release suppression and shared button age,
// both on zoom-capable builds and unsupported builds.

#include <BoardConfig.h>
#include <gtest/gtest.h>

#include <cstdint>
#include <type_traits>
#include <utility>

#include "MappedInputManager.h"
#include "XtcZoomBuild.h"
#include "activities/reader/ReaderUtils.h"

#if !FREEINK_CAP_TOUCH
#error "Legacy input tests also exercise synthesized touch input"
#endif

namespace {

constexpr uint8_t kBack = HalGPIO::BTN_BACK;
constexpr uint8_t kConfirm = HalGPIO::BTN_CONFIRM;
constexpr uint8_t kLeft = HalGPIO::BTN_LEFT;
constexpr uint8_t kRight = HalGPIO::BTN_RIGHT;
constexpr uint8_t kUp = HalGPIO::BTN_UP;
constexpr uint8_t kDown = HalGPIO::BTN_DOWN;

// The baseline header exposes consumeSuppressedRelease(). Probe instead of
// naming it directly so this target still compiles against the current zoom
// header and fails on behavior, not on a missing test-double declaration.
template <typename T, typename = void>
struct HasConsumeSuppressedRelease : std::false_type {};
template <typename T>
struct HasConsumeSuppressedRelease<T, std::void_t<decltype(std::declval<const T&>().consumeSuppressedRelease())>>
    : std::true_type {};

template <typename T, typename = void>
struct HasHeldMs : std::false_type {};
template <typename T>
struct HasHeldMs<T, std::void_t<decltype(std::declval<const T&>().heldMs)>> : std::true_type {};

// Keep the test compilable if the unsupported build reverts PageTurnResult to
// the develop three-field type, but make the missing effective age explicit.
template <typename Result>
void expectSharedAgeDecision(const Result& frame, const bool expectSkip) {
  if constexpr (HasHeldMs<Result>::value) {
    if (expectSkip) {
      EXPECT_GE(frame.heldMs, ReaderUtils::SKIP_HOLD_MS);
    } else {
      EXPECT_LT(frame.heldMs, ReaderUtils::SKIP_HOLD_MS);
    }
    const bool skip = !frame.fromTilt && SETTINGS.longPressButtonBehavior == CrossPointSettings::CHAPTER_SKIP &&
                      frame.heldMs >= ReaderUtils::SKIP_HOLD_MS;
    EXPECT_EQ(skip, expectSkip) << "shared hold age must drive the chapter-skip decision";
  } else {
    ADD_FAILURE() << "PageTurnResult no longer exposes heldMs; this host seam cannot assert the "
                     "effective age. Add a compiled ReaderActivity caller test instead.";
  }
}

template <typename Input>
bool consumeSuppressedRelease(const Input& input) {
  if constexpr (HasConsumeSuppressedRelease<Input>::value) {
    return input.consumeSuppressedRelease();
  } else {
    return false;
  }
}

}  // namespace

HalGPIO gpio;

class MappedInputBaselineSeamsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    gMillis = 0;
    gpio.resetForTest();
    gpio.setHasTouch(BoardConfig::hasTouch());
    SETTINGS = CrossPointSettings{};
    SETTINGS.frontButtonBack = kBack;
    SETTINGS.frontButtonConfirm = kConfirm;
    SETTINGS.frontButtonLeft = kLeft;
    SETTINGS.frontButtonRight = kRight;
    SETTINGS.longPressButtonBehavior = CrossPointSettings::CHAPTER_SKIP;
    SETTINGS.sideButtonLayout = CrossPointSettings::PREV_NEXT;
  }

  void at(unsigned long now) { gMillis = now; }
  void sample() { input.update(); }

  GfxRenderer renderer;
  MappedInputManager input{gpio, renderer};
};

// develop reports the physical release to MappedInputManager and ActivityManager
// drops the whole frame after consuming the logical suppression.
TEST_F(MappedInputBaselineSeamsTest, long_press_keeps_activity_frame_ownership) {
  gpio.press(kBack);
  at(0);
  sample();

  at(ReaderUtils::GO_BACK_OR_HOME_MS);
  sample();
  ASSERT_TRUE(input.wasLongPressed(MappedInputManager::Button::Back, ReaderUtils::GO_BACK_OR_HOME_MS));

  at(ReaderUtils::GO_BACK_OR_HOME_MS + 50);
  gpio.release(kBack);
  sample();

  EXPECT_TRUE(input.wasReleased(MappedInputManager::Button::Back))
      << "baseline leaves the owned release visible to MappedInputManager";
  EXPECT_TRUE(consumeSuppressedRelease(input))
      << "unsupported builds must retain ActivityManager's whole-frame suppression contract";
}

// The whole-frame gate drops an independent release that shares the frame with
// the owned release. This is the baseline trade-off the zoom work removed for
// X3/X4 only.
TEST_F(MappedInputBaselineSeamsTest, independent_release_in_suppressed_frame_matches_baseline) {
  gpio.press(kBack);
  at(0);
  sample();

  gpio.press(kDown);
  at(900);
  sample();

  at(ReaderUtils::GO_BACK_OR_HOME_MS);
  sample();
  ASSERT_TRUE(input.wasLongPressed(MappedInputManager::Button::Back, ReaderUtils::GO_BACK_OR_HOME_MS));

  at(ReaderUtils::GO_BACK_OR_HOME_MS + 50);
  gpio.release(kBack);
  gpio.release(kDown);
  sample();

  EXPECT_TRUE(input.wasReleased(MappedInputManager::Button::Back)) << "baseline reports the owned physical release";
  EXPECT_TRUE(input.wasReleased(MappedInputManager::Button::PageForward))
      << "baseline reports the independent side release";
  EXPECT_TRUE(consumeSuppressedRelease(input))
      << "ActivityManager drops the whole frame, including the independent release";
}

// develop suppresses one logical role. It does not mask the physical input, so
// another logical alias of the same raw button still reports its release; the
// activity-frame gate is what hides the frame.
TEST_F(MappedInputBaselineSeamsTest, baseline_suppression_is_logical_not_physical) {
  SETTINGS.sideButtonLayout = CrossPointSettings::NEXT_NEXT;

  gpio.press(kUp);
  at(0);
  sample();

  at(ReaderUtils::SKIP_HOLD_MS);
  sample();
  ASSERT_TRUE(input.wasLongPressed(MappedInputManager::Button::PageForward, ReaderUtils::SKIP_HOLD_MS));

  at(ReaderUtils::SKIP_HOLD_MS + 50);
  gpio.release(kUp);
  sample();

  EXPECT_TRUE(input.wasReleased(MappedInputManager::Button::PageForward))
      << "baseline keeps the logical release visible until consumeSuppressedRelease()";
  EXPECT_TRUE(input.wasReleased(MappedInputManager::Button::NavPrevious))
      << "baseline does not physically mask another role on the same raw BTN_UP";
  EXPECT_TRUE(consumeSuppressedRelease(input)) << "the whole frame is dropped on unsupported builds";
}

TEST_F(MappedInputBaselineSeamsTest, baseline_front_mapping_and_remap_match_develop) {
  gpio.press(kLeft);
  sample();
  EXPECT_TRUE(input.isPressed(MappedInputManager::Button::Left));
  EXPECT_TRUE(input.wasPressed(MappedInputManager::Button::Left));
  EXPECT_FALSE(input.isPressed(MappedInputManager::Button::Right));

  gpio.release(kLeft);
  sample();
  EXPECT_TRUE(input.wasReleased(MappedInputManager::Button::Left));

  SETTINGS.frontButtonBack = kLeft;
  SETTINGS.frontButtonLeft = kBack;
  gpio.press(kLeft);
  sample();
  EXPECT_TRUE(input.isPressed(MappedInputManager::Button::Back));
  EXPECT_FALSE(input.isPressed(MappedInputManager::Button::Left));

  gpio.release(kLeft);
  sample();
  EXPECT_TRUE(input.wasReleased(MappedInputManager::Button::Back));
}

TEST_F(MappedInputBaselineSeamsTest, baseline_side_aliases_match_develop) {
  SETTINGS.sideButtonLayout = CrossPointSettings::NEXT_NEXT;

  gpio.press(kUp);
  sample();
  EXPECT_TRUE(input.isPressed(MappedInputManager::Button::PageForward));
  EXPECT_TRUE(input.isPressed(MappedInputManager::Button::NavPrevious));
  EXPECT_FALSE(input.isPressed(MappedInputManager::Button::PageBack));

  gpio.release(kUp);
  sample();
  EXPECT_TRUE(input.wasReleased(MappedInputManager::Button::PageForward));
  EXPECT_TRUE(input.wasReleased(MappedInputManager::Button::NavPrevious));
}

TEST_F(MappedInputBaselineSeamsTest, baseline_remote_clicks_match_develop) {
  at(0);
  sample();

  ASSERT_TRUE(input.injectRemoteClick(RemoteButton::Confirm));
  EXPECT_TRUE(input.wasPressed(MappedInputManager::Button::Confirm));
  EXPECT_TRUE(input.wasReleased(MappedInputManager::Button::Confirm));
  EXPECT_FALSE(input.wasLongPressed(MappedInputManager::Button::Confirm, ReaderUtils::SKIP_HOLD_MS));

  sample();
  ASSERT_TRUE(input.injectRemoteClick(RemoteButton::Next));
  EXPECT_TRUE(input.wasPressed(MappedInputManager::Button::NavNext));
  EXPECT_TRUE(input.wasPressed(MappedInputManager::Button::Right));
  EXPECT_TRUE(input.wasReleased(MappedInputManager::Button::NavNext));

  sample();
  ASSERT_TRUE(input.injectRemoteClick(RemoteButton::Previous));
  EXPECT_TRUE(input.wasPressed(MappedInputManager::Button::NavPrevious));
  EXPECT_TRUE(input.wasPressed(MappedInputManager::Button::Left));
  EXPECT_TRUE(input.wasReleased(MappedInputManager::Button::NavPrevious));
}

TEST_F(MappedInputBaselineSeamsTest, baseline_remote_click_is_refused_during_physical_input) {
  gpio.press(kBack);
  sample();
  EXPECT_FALSE(input.injectRemoteClick(RemoteButton::Confirm))
      << "baseline refuses a remote click while a physical edge is present";
}

TEST_F(MappedInputBaselineSeamsTest, baseline_touch_back_matches_develop) {
  gpio.setHasTouch(true);
  gpio.setBackSwipe(true);
  at(0);
  sample();

  EXPECT_TRUE(input.hasTouch());
  EXPECT_TRUE(input.wasBackGesture());
  EXPECT_TRUE(input.wasPressed(MappedInputManager::Button::Back));
  EXPECT_TRUE(input.wasReleased(MappedInputManager::Button::Back));
}

// develop's wasLongPressed() uses the SDK's shared group age. Keeping this on
// unsupported builds is what makes the baseline whole-frame contract coherent.
TEST_F(MappedInputBaselineSeamsTest, baseline_long_press_uses_shared_group_age) {
  gpio.press(kBack);
  at(0);
  sample();

  at(ReaderUtils::SKIP_HOLD_MS);
  gpio.press(kDown);
  sample();

  EXPECT_TRUE(input.wasLongPressed(MappedInputManager::Button::PageForward, ReaderUtils::SKIP_HOLD_MS))
      << "unsupported builds must keep the shared group hold age";
}

// develop's page-turn policy therefore treats a side press that arrives while a
// non-page front key is already held as a long action immediately. Zoom builds
// intentionally use the side key's own age instead.
TEST_F(MappedInputBaselineSeamsTest, baseline_page_turn_uses_shared_group_age) {
  gpio.press(kBack);
  at(0);
  sample();

  at(ReaderUtils::SKIP_HOLD_MS);
  gpio.press(kDown);
  sample();

  const auto frame = ReaderUtils::detectPageTurn(input);
  EXPECT_TRUE(frame.next) << "unsupported page-turn policy must keep develop's shared-age decision";
  EXPECT_FALSE(frame.prev);
  EXPECT_FALSE(frame.fromTilt);

  // The unsupported result type must expose the effective hold age in heldMs.
  // ReaderActivity uses that field for the skip-versus-turn decision, so this
  // asserts the production decision input rather than recomputing an age here.
  expectSharedAgeDecision(frame, /*expectSkip=*/true);
}

// The contrast case: a short side release owns its own 50 ms age and is a
// single page turn, not a chapter skip.
TEST_F(MappedInputBaselineSeamsTest, baseline_page_turn_short_press_turns) {
  gpio.press(kDown);
  at(0);
  sample();

  at(50);
  gpio.release(kDown);
  sample();

  const auto frame = ReaderUtils::detectPageTurn(input);
  EXPECT_TRUE(frame.next);
  EXPECT_FALSE(frame.prev);
  EXPECT_FALSE(frame.fromTilt);

  expectSharedAgeDecision(frame, /*expectSkip=*/false);
}
