// Real-seam input tests for the shared MappedInputManager and the production
// ReaderUtils page-turn policy.
//
// Only hardware/settings/UI boundaries are doubled. Zoom tests explicitly
// opt into physical release ownership; default callers retain legacy behavior.

#include <gtest/gtest.h>

#include <cstdint>

#include "MappedInputManager.h"
#include "XtcZoomBuild.h"
#include "activities/reader/ReaderUtils.h"

static_assert(XTC_ZOOM_SUPPORTED, "This target must compile as an X3/X4 zoom build");

namespace {

constexpr uint8_t kBack = HalGPIO::BTN_BACK;
constexpr uint8_t kConfirm = HalGPIO::BTN_CONFIRM;
constexpr uint8_t kLeft = HalGPIO::BTN_LEFT;
constexpr uint8_t kRight = HalGPIO::BTN_RIGHT;
constexpr uint8_t kUp = HalGPIO::BTN_UP;
constexpr uint8_t kDown = HalGPIO::BTN_DOWN;

}  // namespace

HalGPIO gpio;

class MappedInputSeamsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    gMillis = 0;
    gpio.resetForTest();
    SETTINGS = CrossPointSettings{};
    SETTINGS.frontButtonBack = kBack;
    SETTINGS.frontButtonConfirm = kConfirm;
    SETTINGS.frontButtonLeft = kLeft;
    SETTINGS.frontButtonRight = kRight;
    SETTINGS.longPressButtonBehavior = CrossPointSettings::CHAPTER_SKIP;
    SETTINGS.sideButtonLayout = CrossPointSettings::PREV_NEXT;
  }

  void at(unsigned long now) { gMillis = now; }

  // One main-loop input sample. Button levels were set before this call, so
  // gpio.update() produces the same edge set InputManager would commit.
  void sample() { input.update(); }
  auto zoomTurn() { return ReaderUtils::detectPageTurn(input, false, true); }

  GfxRenderer renderer;
  MappedInputManager input{gpio, renderer};
};

// A brief side press while a front key has been down past the threshold must
// use the side key's own age. The SDK exposes one shared group age, so the
// current wasLongPressed() sees the front's 750 ms and treats the side press as
// a chapter-skip immediately. Expected: no turn on the side press frame, one
// page on its short release.
TEST_F(MappedInputSeamsTest, brief_side_after_held_front) {
  gpio.press(kLeft);
  at(0);
  sample();
  ASSERT_TRUE(input.isPressed(MappedInputManager::Button::Left));

  at(750);
  gpio.press(kDown);
  sample();
  const auto pressFrame = zoomTurn();
  EXPECT_FALSE(pressFrame.prev);
  EXPECT_FALSE(pressFrame.next) << "brief side press inherited the held front key's shared age";

  at(800);
  gpio.release(kDown);
  sample();
  const auto releaseFrame = zoomTurn();
  EXPECT_FALSE(releaseFrame.prev);
  EXPECT_TRUE(releaseFrame.next) << "the brief side release must still turn one page";
  EXPECT_EQ(releaseFrame.heldMs, 50u) << "the page-turn decision must use the side key's own age";
}

// Non-page-turn callers keep the existing shared-age contract. Only the
// page-turn path opts into wasLongPressedByButtonAge(); a global change would
// alter Back/Confirm long-press behavior on every other screen.
TEST_F(MappedInputSeamsTest, wasLongPressed_keeps_shared_age_for_other_screens) {
  gpio.press(kLeft);
  at(0);
  sample();

  at(750);
  gpio.press(kDown);
  sample();
  EXPECT_TRUE(input.wasLongPressed(MappedInputManager::Button::PageForward, ReaderUtils::SKIP_HOLD_MS))
      << "the shared wasLongPressed() contract changed for other screens";
}

TEST_F(MappedInputSeamsTest, legacy_reader_page_turn_keeps_develop_shared_age) {
  gpio.press(kLeft);
  at(0);
  sample();
  at(750);
  gpio.press(kDown);
  sample();
  const auto turn = ReaderUtils::detectPageTurn(input, /*includeFrontButtons=*/false);
  EXPECT_TRUE(turn.next) << "EPUB/default page policy must retain the shared SDK threshold";
  EXPECT_EQ(turn.heldMs, 750u);
}

TEST_F(MappedInputSeamsTest, legacy_library_long_action_keeps_whole_frame_suppression) {
  gpio.press(kConfirm);
  sample();
  at(700);
  sample();
  ASSERT_TRUE(input.wasLongPressed(MappedInputManager::Button::Confirm, 700));
  at(750);
  gpio.press(kLeft);
  gpio.release(kConfirm);
  sample();
  EXPECT_TRUE(input.wasReleased(MappedInputManager::Button::Confirm))
      << "Legacy suppression belongs to ActivityManager, not the release query";
  EXPECT_TRUE(input.wasPressed(MappedInputManager::Button::Left));
  EXPECT_TRUE(input.consumeSuppressedRelease());
  EXPECT_FALSE(input.consumeSuppressedRelease());
}

TEST_F(MappedInputSeamsTest, side_long_release_after_zoom_exit_never_turns_twice) {
  for (const auto raw : {kUp, kDown}) {
    MappedInputManager manager{gpio, renderer};
    gpio.resetForTest();
    at(0);
    gpio.press(raw);
    manager.update();
    at(700);
    manager.update();
    const auto first = ReaderUtils::detectPageTurn(manager, false, true);
    ASSERT_TRUE(first.prev || first.next);
    // Confirm enters its own hold, exits zoom, and is fully released before the side key.
    at(800);
    gpio.press(kConfirm);
    manager.update();
    at(1500);
    manager.update();
    ASSERT_TRUE(manager.wasLongPressedByButtonAge(MappedInputManager::Button::Confirm, 700));
    at(1550);
    gpio.release(kConfirm);
    manager.update();
    at(1600);
    manager.update();
    EXPECT_TRUE(manager.hasZoomOwnedInput());
    at(1650);
    gpio.release(raw);
    manager.update();
    const auto release = ReaderUtils::detectPageTurn(manager, false, manager.hasZoomOwnedInput());
    EXPECT_FALSE(release.prev || release.next) << "A zoom-owned side release repeated its long action";
    at(1700);
    manager.update();
    EXPECT_FALSE(manager.hasZoomOwnedInput()) << "Ownership must clear after the release frame";
  }
}

// A real long side hold must fire the page-turn threshold once, and the release
// that follows an owned long press must not be visible to any logical alias.
TEST_F(MappedInputSeamsTest, genuine_long_side_hold_owns_its_release) {
  gpio.press(kDown);
  at(0);
  sample();

  at(ReaderUtils::SKIP_HOLD_MS);
  sample();
  const auto heldFrame = zoomTurn();
  EXPECT_TRUE(heldFrame.next);

  at(ReaderUtils::SKIP_HOLD_MS + 50);
  gpio.release(kDown);
  sample();
  EXPECT_FALSE(input.wasReleasedForZoom(MappedInputManager::Button::PageForward))
      << "owned long-press release leaked as PageForward";
  EXPECT_FALSE(input.wasReleasedForZoom(MappedInputManager::Button::NavNext))
      << "owned long-press release leaked through the NavNext alias";
  EXPECT_FALSE(zoomTurn().next) << "owned long-press release produced a second page turn";
}

TEST_F(MappedInputSeamsTest, end_menu_ignores_owned_side_release_but_accepts_fresh_click) {
  for (const auto raw : {kUp, kDown}) {
    gpio.resetForTest();
    MappedInputManager manager{gpio, renderer};
    const auto nav = raw == kUp ? MappedInputManager::Button::NavPrevious : MappedInputManager::Button::NavNext;
    at(0);
    gpio.press(raw);
    manager.update();
    at(ReaderUtils::SKIP_HOLD_MS);
    manager.update();
    const auto turn = ReaderUtils::detectPageTurn(manager, false, true);
    ASSERT_TRUE(turn.prev || turn.next);
    at(ReaderUtils::SKIP_HOLD_MS + 50);
    gpio.release(raw);
    manager.update();
    EXPECT_FALSE(ReaderUtils::endMenuNavigationTriggered(manager, nav, false));

    at(ReaderUtils::SKIP_HOLD_MS + 100);
    gpio.press(raw);
    manager.update();
    at(ReaderUtils::SKIP_HOLD_MS + 150);
    gpio.release(raw);
    manager.update();
    EXPECT_TRUE(ReaderUtils::endMenuNavigationTriggered(manager, nav, false));
  }
}

TEST_F(MappedInputSeamsTest, end_menu_keeps_independent_release_in_owned_release_frame) {
  gpio.press(kDown);
  sample();
  at(ReaderUtils::SKIP_HOLD_MS);
  sample();
  ASSERT_TRUE(zoomTurn().next);
  gpio.press(kUp);
  at(ReaderUtils::SKIP_HOLD_MS + 10);
  sample();
  gpio.release(kDown);
  gpio.release(kUp);
  at(ReaderUtils::SKIP_HOLD_MS + 20);
  sample();
  EXPECT_FALSE(ReaderUtils::endMenuNavigationTriggered(input, MappedInputManager::Button::NavNext, false));
  EXPECT_TRUE(ReaderUtils::endMenuNavigationTriggered(input, MappedInputManager::Button::NavPrevious, false));
}

// A short side click is still a release-triggered page turn.
TEST_F(MappedInputSeamsTest, short_side_press_turns_once_on_release) {
  gpio.press(kDown);
  at(0);
  sample();
  EXPECT_FALSE(zoomTurn().next);

  at(50);
  gpio.release(kDown);
  sample();
  const auto releaseFrame = zoomTurn();
  EXPECT_TRUE(releaseFrame.next);
  EXPECT_FALSE(releaseFrame.prev);
}

// Releasing the previously held front key must not carry the shared age into a
// side key that is still down. The side key's own age is 650 ms here, so it is
// not a chapter skip yet; 50 ms later it is.
TEST_F(MappedInputSeamsTest, side_hold_age_starts_at_its_own_press_after_front_release) {
  gpio.press(kLeft);
  at(0);
  sample();

  gpio.press(kDown);
  at(750);
  sample();

  gpio.release(kLeft);
  at(800);
  sample();

  at(1400);
  sample();
  EXPECT_FALSE(zoomTurn().next) << "side key inherited the front key's shared age after the front was released";

  at(1450);
  sample();
  EXPECT_TRUE(zoomTurn().next) << "side key did not reach its own long-press threshold";
}

TEST_F(MappedInputSeamsTest, remote_click_is_not_a_physical_long_press) {
  at(0);
  sample();
  ASSERT_TRUE(input.injectRemoteClick(RemoteButton::Confirm));
  EXPECT_TRUE(input.wasPressed(MappedInputManager::Button::Confirm));
  EXPECT_TRUE(input.wasReleased(MappedInputManager::Button::Confirm));
  EXPECT_FALSE(input.wasLongPressed(MappedInputManager::Button::Confirm, ReaderUtils::SKIP_HOLD_MS));
}

// A long Back (zoom exit) and an independent side release land in the same
// frame. The Back release is owned and must be hidden; the side release is a
// separate physical input and must stay available to the activity.
TEST_F(MappedInputSeamsTest, side_edge_suppressed_release) {
  gpio.press(kBack);
  at(0);
  sample();

  gpio.press(kDown);
  at(900);
  sample();

  at(ReaderUtils::GO_BACK_OR_HOME_MS);
  sample();
  ASSERT_TRUE(input.wasLongPressedByButtonAge(MappedInputManager::Button::Back, ReaderUtils::GO_BACK_OR_HOME_MS));

  at(ReaderUtils::GO_BACK_OR_HOME_MS + 50);
  gpio.release(kBack);
  gpio.release(kDown);
  sample();
  EXPECT_FALSE(input.wasReleasedForZoom(MappedInputManager::Button::Back));
  EXPECT_FALSE(input.consumeSuppressedRelease()) << "Zoom ownership must not drop the side-input frame";
  EXPECT_TRUE(input.wasReleased(MappedInputManager::Button::PageForward))
      << "independent side release was hidden together with the owned Back release";
  EXPECT_TRUE(input.wasReleased(MappedInputManager::Button::NavNext))
      << "independent side release was hidden from the NavNext alias";
}

// Suppression is physical, not logical. Long-pressing PageBack (BTN_UP) must
// hide NavPrevious, which maps to the same physical BTN_UP.
TEST_F(MappedInputSeamsTest, suppressed_release_is_hidden_for_every_alias_of_the_same_raw_input) {
  gpio.press(kUp);
  at(0);
  sample();

  at(ReaderUtils::SKIP_HOLD_MS);
  sample();
  ASSERT_TRUE(input.wasLongPressedByButtonAge(MappedInputManager::Button::PageBack, ReaderUtils::SKIP_HOLD_MS));

  at(ReaderUtils::SKIP_HOLD_MS + 50);
  gpio.release(kUp);
  sample();
  EXPECT_FALSE(input.wasReleasedForZoom(MappedInputManager::Button::PageBack));
  EXPECT_FALSE(input.wasReleasedForZoom(MappedInputManager::Button::NavPrevious))
      << "NavPrevious aliases the same physical BTN_UP and leaked the owned release";
}

// NEXT_NEXT maps PageForward to BTN_UP/BTN_DOWN, and NavPrevious also includes
// BTN_UP. The owned BTN_UP release must be hidden for both roles, because
// masking only the logical PageForward bit would leak the same physical
// release through NavPrevious.
TEST_F(MappedInputSeamsTest, suppressed_release_covers_aliases_on_a_shared_side_layout) {
  SETTINGS.sideButtonLayout = CrossPointSettings::NEXT_NEXT;

  gpio.press(kUp);
  at(0);
  sample();

  at(ReaderUtils::SKIP_HOLD_MS);
  sample();
  ASSERT_TRUE(input.wasLongPressedByButtonAge(MappedInputManager::Button::PageForward, ReaderUtils::SKIP_HOLD_MS));

  at(ReaderUtils::SKIP_HOLD_MS + 50);
  gpio.release(kUp);
  sample();
  EXPECT_FALSE(input.wasReleasedForZoom(MappedInputManager::Button::PageForward));
  EXPECT_FALSE(input.wasReleasedForZoom(MappedInputManager::Button::NavPrevious))
      << "the same physical BTN_UP release leaked through the NavPrevious alias";
}

TEST_F(MappedInputSeamsTest, shared_side_release_uses_released_key_age_not_held_key_age) {
  SETTINGS.sideButtonLayout = CrossPointSettings::NEXT_NEXT;
  gpio.press(kUp);
  at(0);
  sample();
  at(700);
  sample();
  ASSERT_TRUE(zoomTurn().next);
  gpio.press(kDown);
  at(800);
  sample();
  gpio.release(kDown);
  at(850);
  sample();
  const auto turn = zoomTurn();
  EXPECT_TRUE(turn.next);
  EXPECT_EQ(turn.heldMs, 50u);
}

TEST_F(MappedInputSeamsTest, shared_side_release_ignores_simultaneous_hidden_release_age) {
  SETTINGS.sideButtonLayout = CrossPointSettings::NEXT_NEXT;
  gpio.press(kUp);
  at(0);
  sample();
  at(700);
  sample();
  ASSERT_TRUE(zoomTurn().next);
  gpio.press(kDown);
  at(800);
  sample();
  gpio.release(kUp);
  gpio.release(kDown);
  at(850);
  sample();
  const auto turn = zoomTurn();
  EXPECT_TRUE(turn.next);
  EXPECT_EQ(turn.heldMs, 50u);
}

// Remapping moves the owned gesture's physical identity. Long-pressing Back
// while Back is mapped to BTN_LEFT must hide the BTN_LEFT release, while an
// independent BTN_BACK release still reaches whatever role now owns it.
TEST_F(MappedInputSeamsTest, suppressed_release_follows_the_remapped_physical_button) {
  SETTINGS.frontButtonBack = kLeft;
  SETTINGS.frontButtonLeft = kBack;

  gpio.press(kLeft);
  gpio.press(kBack);
  at(0);
  sample();

  at(ReaderUtils::SKIP_HOLD_MS);
  sample();
  ASSERT_TRUE(input.wasLongPressedByButtonAge(MappedInputManager::Button::Back, ReaderUtils::SKIP_HOLD_MS));

  at(ReaderUtils::SKIP_HOLD_MS + 50);
  gpio.release(kLeft);
  gpio.release(kBack);
  sample();
  EXPECT_FALSE(input.wasReleasedForZoom(MappedInputManager::Button::Back)) << "remapped Back release was not hidden";
  EXPECT_TRUE(input.wasReleased(MappedInputManager::Button::Left))
      << "an independent physical BTN_BACK release was hidden by the BTN_LEFT mask";
}

// The owned release must not repeat, and the next independent click of the same
// key must work normally.
TEST_F(MappedInputSeamsTest, owned_release_is_not_remembered_for_the_next_click) {
  gpio.press(kUp);
  at(0);
  sample();

  at(ReaderUtils::SKIP_HOLD_MS);
  sample();
  ASSERT_TRUE(input.wasLongPressedByButtonAge(MappedInputManager::Button::PageBack, ReaderUtils::SKIP_HOLD_MS));

  at(ReaderUtils::SKIP_HOLD_MS + 50);
  gpio.release(kUp);
  sample();
  EXPECT_FALSE(input.wasReleasedForZoom(MappedInputManager::Button::PageBack));

  at(ReaderUtils::SKIP_HOLD_MS + 100);
  sample();
  EXPECT_FALSE(input.wasReleasedForZoom(MappedInputManager::Button::PageBack))
      << "owned release repeated on the next frame";

  gpio.press(kUp);
  at(ReaderUtils::SKIP_HOLD_MS + 200);
  sample();
  EXPECT_FALSE(input.wasReleased(MappedInputManager::Button::PageBack));

  at(ReaderUtils::SKIP_HOLD_MS + 250);
  gpio.release(kUp);
  sample();
  EXPECT_TRUE(input.wasReleased(MappedInputManager::Button::PageBack))
      << "a new short press stayed masked after the owned release";
}

// An activity transition resets Home/power gesture state. The physical release
// owned by a long press must stay masked across that reset so it cannot leak
// into the newly opened screen.
TEST_F(MappedInputSeamsTest, owned_release_survives_a_screen_transition_reset) {
  gpio.press(kUp);
  at(0);
  sample();

  at(ReaderUtils::SKIP_HOLD_MS);
  sample();
  ASSERT_TRUE(input.wasLongPressedByButtonAge(MappedInputManager::Button::PageBack, ReaderUtils::SKIP_HOLD_MS));

  input.resetHomeButtonInput();
  at(ReaderUtils::SKIP_HOLD_MS + 50);
  gpio.release(kUp);
  sample();
  EXPECT_FALSE(input.wasReleasedForZoom(MappedInputManager::Button::PageBack))
      << "screen transition reset dropped the owned physical release mask";
}

// A touch Back gesture is not a physical button release and must survive a
// simultaneous physical long-press mask.
TEST_F(MappedInputSeamsTest, touch_back_release_is_not_hidden_by_a_physical_side_mask) {
  gpio.press(kUp);
  at(0);
  sample();

  at(ReaderUtils::SKIP_HOLD_MS);
  sample();
  ASSERT_TRUE(input.wasLongPressedByButtonAge(MappedInputManager::Button::PageBack, ReaderUtils::SKIP_HOLD_MS));

  gpio.setBackSwipe(true);
  at(ReaderUtils::SKIP_HOLD_MS + 50);
  gpio.release(kUp);
  sample();
  EXPECT_FALSE(input.wasReleasedForZoom(MappedInputManager::Button::PageBack));
  EXPECT_TRUE(input.wasReleased(MappedInputManager::Button::Back))
      << "physical suppression hid an unrelated touch Back gesture";
}

// The held front key here is Back, which is not a page-turn role. Only the
// brief side key may trigger the turn, and it must use its own age.
TEST_F(MappedInputSeamsTest, brief_side_after_held_back) {
  gpio.press(kBack);
  at(0);
  sample();

  at(750);
  gpio.press(kDown);
  sample();
  const auto pressFrame = zoomTurn();
  EXPECT_FALSE(pressFrame.prev);
  EXPECT_FALSE(pressFrame.next) << "brief side press inherited the held Back key's shared age";

  at(800);
  gpio.release(kDown);
  sample();
  const auto releaseFrame = zoomTurn();
  EXPECT_TRUE(releaseFrame.next) << "the brief side release must still turn one page";
  EXPECT_EQ(releaseFrame.heldMs, 50u);
}

// An owned side long press releases in the same frame as a fresh Confirm
// press. The owned release stays hidden, but Confirm is observed with its own
// age and is not claimed by the side key's gesture.
TEST_F(MappedInputSeamsTest, missed_confirm_after_owned_side_release) {
  gpio.press(kDown);
  at(0);
  sample();

  at(ReaderUtils::SKIP_HOLD_MS);
  sample();
  ASSERT_TRUE(input.wasLongPressedByButtonAge(MappedInputManager::Button::PageForward, ReaderUtils::SKIP_HOLD_MS));

  at(ReaderUtils::SKIP_HOLD_MS + 50);
  gpio.release(kDown);
  gpio.press(kConfirm);
  sample();

  EXPECT_FALSE(input.wasReleasedForZoom(MappedInputManager::Button::PageForward))
      << "owned side release leaked into the brief Confirm frame";
  EXPECT_TRUE(input.wasPressed(MappedInputManager::Button::Confirm))
      << "a fresh Confirm press in the owned-release frame was dropped";
  EXPECT_TRUE(input.isPressed(MappedInputManager::Button::Confirm));
  EXPECT_FALSE(input.wasLongPressedByButtonAge(MappedInputManager::Button::Confirm, ReaderUtils::SKIP_HOLD_MS))
      << "Confirm inherited the held side key's shared age";

  at(ReaderUtils::SKIP_HOLD_MS + 100);
  gpio.release(kConfirm);
  sample();
  EXPECT_TRUE(input.wasReleased(MappedInputManager::Button::Confirm))
      << "the brief Confirm release must reach chapter selection";
}
