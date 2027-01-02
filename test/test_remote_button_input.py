"""Run with python3 test/test_remote_button_input.py (requires a host C++ compiler)."""

from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
source = (ROOT / "src/MappedInputManager.cpp").read_text()
settings_header = (ROOT / "src/CrossPointSettings.h").read_text()
power_actions = "enum SHORT_PWRBTN {" + settings_header.split(
    "enum SHORT_PWRBTN {", 1
)[1].split("};", 1)[0] + "};"
# Exercise production frame/dispatch methods with physical input under test control.
methods = []
for signature, following in (
    ("void MappedInputManager::update(", "bool MappedInputManager::isNavDirectionSwapped("),
    ("bool MappedInputManager::wasEdgeSwipe(", "bool MappedInputManager::wasBackGesture("),
    ("bool MappedInputManager::wasTopEdgeDownSwipe(", "bool MappedInputManager::wasLightPanelGesture("),
    ("bool MappedInputManager::injectRemoteClick(", "bool MappedInputManager::wasLongPressed("),
    ("bool MappedInputManager::isPressed(", "MappedInputManager::Labels MappedInputManager::mapLabels("),
):
    methods.append(signature + source.split(signature, 1)[1].split(following, 1)[0])
methods.append("bool MappedInputManager::wasPowerConfirmClick() const" + source.split(
    "bool MappedInputManager::wasPowerConfirmClick() const", 1
)[1].split("bool MappedInputManager::injectRemoteClick(", 1)[0])

stub = r"""
#pragma once
#include <cstdint>
struct HalGPIO {
  enum { BTN_BACK, BTN_CONFIRM, BTN_LEFT, BTN_RIGHT, BTN_UP, BTN_DOWN, BTN_POWER };
  bool pressed = false, released = false, held = false;
  bool physicalPowerHeld = false;
  uint8_t button = 0;
  unsigned long powerHeldMs = 20;
  void update() {}
  uint32_t captureAt = 1000;
  bool homePresent = false, homeTap = false, homePress = false;
  uint32_t touchFrameTime() const { return captureAt; }
  bool wasAnyPressed() const { return pressed; }
  bool wasAnyReleased() const { return released; }
  bool wasPressed(uint8_t b) const { return b == button && pressed; }
  bool wasReleased(uint8_t b) const { return b == button && released; }
  bool isPressed(uint8_t b) const { return b == button && held; }
  bool isPowerButtonPhysicallyPressed() const { return physicalPowerHeld; }
  bool hasTouch() const { return true; }
  unsigned long getHeldTime() const { return 900; }
  unsigned long getPowerButtonHeldTime() const { return powerHeldMs; }
  bool wasCapacitivePagePressed() const { return false; }
  int swipeStartY = -1;
  bool hasHomeKey() const { return homePresent; }
  bool wasHomeKeyTapped() const { return homeTap; }
  bool wasHomeKeyLongPressed() const { return false; }
  bool wasHomeKeyPressed() const { return homePress; }
  bool wasPinch(float&) const { return false; }
};
"""
harness = r"""
#include <cassert>
#include "MappedInputManager.h"
#include <FreeInkUICore.h>
namespace fui = freeink::ui;
struct GfxRenderer {
  int height = 800;
  int getScreenHeight() const { return height; }
  int getScreenWidth() const { return 480; }
};
namespace BoardConfig {
  enum class InputStyle { DigitalButtons, DigitalConfirmPowerHold };
  struct {
    InputStyle inputStyle = InputStyle::DigitalButtons;
  } ACTIVE;
  bool x4Pro = false;
  bool isX4Pro() { return x4Pro; }
  bool paperMono = false;
  bool isPaperMono() { return paperMono; }
  bool isMetalioEInk4Plus() { return false; }
}
unsigned long clockMs = 1000;
unsigned long millis() { return clockMs; }
constexpr unsigned long TOUCH_HELD_OVERRIDE_WINDOW_MS = 250;
constexpr unsigned long SHORTCUT_BUTTON_LONG_PRESS_MS = 500;
struct CrossPointSettings {
  enum { VIBRATION_OFF, VIBRATION_TOUCH_PAGE };
  POWER_ACTIONS
  int shortPwrBtn = IGNORE, doublePwrBtn = PWR_FRONTLIGHT;
  static bool hasPowerDoubleClick() {
    return BoardConfig::ACTIVE.inputStyle != BoardConfig::InputStyle::DigitalConfirmPowerHold;
  }
  uint16_t getPowerButtonDuration() const { return shortPwrBtn == SLEEP ? 10 : 400; }
  int vibration = VIBRATION_OFF, hapticIntensity = 0;
  int homeButtonTapAction = 0, homeButtonDoubleTapAction = 0, homeButtonLongPressAction = 0;
  int shortcutButtonTapAction = 0, shortcutButtonDoubleTapAction = 0, shortcutButtonLongPressAction = 0;
} SETTINGS;
struct HalHaptics {
  static void feedback(bool, bool, int) {}
  static void longPress(bool, int) {}
};
bool MappedInputManager::mapButton(Button b, bool (HalGPIO::*fn)(uint8_t) const) const {
  return (gpio.*fn)(static_cast<uint8_t>(b));
}
bool MappedInputManager::decodeSwipe(int& sx, int& sy, int& ex, int& ey) const {
  if (gpio.swipeStartY < 0) return false;
  sx = ex = 240;
  sy = gpio.swipeStartY;
  ey = sy - 150;
  return true;
}
void MappedInputManager::rememberTouchHeldTime() const {}
bool MappedInputManager::wasBackGesture() const { return false; }
MappedInputManager::SwipeDir MappedInputManager::wasSwipe(int*, int*) const { return SwipeDir::None; }
""" + "\n".join(methods) + r"""
int main() {
  HalGPIO gpio;
  GfxRenderer renderer;
  MappedInputManager input(gpio, renderer);
  using Button = MappedInputManager::Button;
#ifdef CROSSPOINT_SERIAL_TEST_HOOKS
  input.update();
  assert(input.injectRemoteClick(RemoteButton::Home));
  assert(input.wasHomeGesture() && !input.wasReleased(Button::Back));
  input.update();
  assert(!input.wasHomeGesture());
#endif
  struct Mapping { RemoteButton remote; Button button; Button other; };
  for (const auto mapping : {
      Mapping{RemoteButton::Confirm, Button::Confirm, Button::Back},
      Mapping{RemoteButton::Back, Button::Back, Button::Confirm},
      Mapping{RemoteButton::Next, Button::NavNext, Button::NavPrevious},
      Mapping{RemoteButton::Next, Button::Right, Button::Left},
      Mapping{RemoteButton::Previous, Button::NavPrevious, Button::NavNext},
      Mapping{RemoteButton::Previous, Button::Left, Button::Right}}) {
    const auto remote = mapping.remote;
    const auto button = mapping.button;
    const auto other = mapping.other;
    input.update();
    assert(input.injectRemoteClick(remote));
    assert(input.hasRemoteClick());
    assert(input.wasPressed(button) && input.wasReleased(button));
    assert(!input.wasPressed(other) && !input.wasReleased(other));
    assert(!input.isPressed(button) && input.getHeldTime() == 0);
    assert(!input.injectRemoteClick(remote));
    input.update();
    assert(!input.hasRemoteClick());
    assert(!input.wasPressed(button) && !input.wasReleased(button));
    assert(input.getHeldTime() == 900);
  }
  // Physical edges and held Confirm/Back must win over a simultaneous remote click.
  gpio.pressed = true;
  assert(!input.injectRemoteClick(RemoteButton::Confirm));
  gpio.pressed = false;
  gpio.released = true;
  assert(!input.injectRemoteClick(RemoteButton::Back));
  gpio.released = false;
  gpio.held = true;
  for (Button button : {Button::Confirm, Button::Back}) {
    gpio.button = static_cast<uint8_t>(button);
    assert(!input.injectRemoteClick(RemoteButton::Confirm));
    assert(!input.injectRemoteClick(RemoteButton::Back));
  }
  gpio.held = false;
  assert(input.injectRemoteClick(RemoteButton::Back));

  // All power-bound reader shortcuts share duration and startup qualification.
  const auto doubleAction = SETTINGS.doublePwrBtn;
  SETTINGS.doublePwrBtn = SETTINGS.IGNORE;
  gpio.button = HalGPIO::BTN_POWER;
  for (int action : {SETTINGS.PWR_BOOKMARK, SETTINGS.PWR_SYNC, SETTINGS.PWR_READER_MENU}) {
    SETTINGS.shortPwrBtn = action;
    for (bool restartHold : {false, true}) {
      input.beginPowerInput(false, restartHold);
      gpio.held = true; gpio.released = false; gpio.powerHeldMs = 100;
      input.update();
      gpio.held = false; gpio.released = true; gpio.physicalPowerHeld = true;
      input.update(true);
      assert((input.homeButtonAction() != HomeButtonAction::Ignore) == !restartHold);
      gpio.released = false; gpio.physicalPowerHeld = false;
      input.update();
      assert((input.homeButtonAction() != HomeButtonAction::Ignore) == !restartHold);
      input.update();
      assert(input.homeButtonAction() == HomeButtonAction::Ignore);
    }
    input.beginPowerInput(false, false);
    gpio.held = true; gpio.powerHeldMs = 0;
    input.update();
    gpio.held = false; gpio.released = true; gpio.powerHeldMs = 1000;
    input.update(true);
    assert(input.homeButtonAction() == HomeButtonAction::Ignore);
    gpio.released = false;
    input.update();
    assert(input.homeButtonAction() == HomeButtonAction::Ignore);
  }

  // Sticky's consumed key remains physically held before logical Power appears.
  SETTINGS.shortPwrBtn = SETTINGS.IGNORE;
  BoardConfig::ACTIVE.inputStyle = BoardConfig::InputStyle::DigitalConfirmPowerHold;
  gpio.released = false; gpio.held = false; gpio.physicalPowerHeld = true;
  input.beginPowerInput(true, true);
  input.update();
  assert(!input.powerSleepRequested() && input.suppressPowerAfterRestart());
  input.beginPowerInput(input.suppressPowerAfterRestart(), true);
  gpio.held = true; gpio.powerHeldMs = 1000;
  input.update();
  assert(!input.powerSleepRequested());
  gpio.held = false; gpio.physicalPowerHeld = false; gpio.released = true;
  input.update();
  assert(input.wasPowerReleaseConsumed() && !input.wasShortPowerReleased());
  assert(!input.powerSleepRequested());

  // Sticky Sleep emits logical Power immediately; work can delay polling until release.
  SETTINGS.shortPwrBtn = SETTINGS.SLEEP;
  input.beginPowerInput(false, false);
  gpio.released = false; gpio.held = true; gpio.powerHeldMs = 0;
  input.update();
  assert(!input.powerSleepRequested());
  gpio.held = false; gpio.released = true; gpio.powerHeldMs = 600;
  input.update();
  assert(input.powerSleepRequested());
  assert(input.wasPowerReleaseConsumed() && !input.wasShortPowerReleased());
  checkSleepDispatch(input, gpio);
  gpio.released = false;
  input.update();
  assert(!input.powerSleepRequested());

  // A shared key released before its logical Power threshold emits Confirm instead.
  SETTINGS.shortPwrBtn = SETTINGS.IGNORE;
  gpio.button = HalGPIO::BTN_CONFIRM;
  gpio.released = true;
  input.beginPowerInput(true, true);
  input.update();
  assert(input.wasPowerReleaseConsumed());
  assert(!input.wasShortPowerReleased());
  input.beginPowerInput(false, false);
  input.update();
  assert(!input.wasPowerReleaseConsumed());
  assert(input.wasReleased(Button::Confirm) && !input.wasShortPowerReleased());
  BoardConfig::ACTIVE.inputStyle = BoardConfig::InputStyle::DigitalButtons;

  SETTINGS.shortPwrBtn = SETTINGS.PWR_CONFIRM;
  gpio.button = HalGPIO::BTN_POWER;
  for (bool suppress : {false, true}) {
    input.beginPowerInput(suppress, suppress);
    gpio.held = true; gpio.released = false; gpio.powerHeldMs = 0;
    input.update();
    gpio.held = false; gpio.released = true; gpio.powerHeldMs = 100;
    input.update();
    assert(input.wasPressed(Button::Confirm) == !suppress);
    assert(input.wasReleased(Button::Confirm) == !suppress);
  }
  // Without a double-click action, a short click is Back on its own frame.
  SETTINGS.shortPwrBtn = SETTINGS.PWR_BACK;
  input.beginPowerInput(false, false);
  gpio.held = true; gpio.released = false; gpio.powerHeldMs = 0;
  input.update();
  assert(!input.wasPressed(Button::Back));
  gpio.held = false; gpio.released = true; gpio.powerHeldMs = 100;
  input.update();
  assert(input.wasPressed(Button::Back) && input.wasReleased(Button::Back));
  assert(!input.wasReleased(Button::Confirm) && input.getHeldTime() == 0);
  gpio.released = false;
  input.update();
  assert(!input.wasPressed(Button::Back) && !input.wasReleased(Button::Back));
  SETTINGS.doublePwrBtn = doubleAction;

  // HOME taps replay in one wall-clock instant but retain their capture spacing.
  gpio.held = false; gpio.released = false;
  gpio.homePresent = true;
  SETTINGS.homeButtonTapAction = static_cast<int>(HomeButtonAction::Home);
  SETTINGS.homeButtonDoubleTapAction = static_cast<int>(HomeButtonAction::ToggleFrontlight);
  const auto home = [&](uint32_t at, bool tap, bool press=false) {
    gpio.captureAt = at; gpio.homeTap = tap; gpio.homePress = press;
    input.update();
    return input.homeButtonAction();
  };
  assert(home(100, true) == HomeButtonAction::Ignore);
  assert(home(500, false, true) == HomeButtonAction::Home);
  assert(home(520, true) == HomeButtonAction::Ignore);
  assert(home(871, false) == HomeButtonAction::Home);
  assert(home(1000, true) == HomeButtonAction::Ignore);
  assert(home(1100, false, true) == HomeButtonAction::Ignore);
  assert(home(1120, true) == HomeButtonAction::ToggleFrontlight);
}
"""
harness = harness.replace("POWER_ACTIONS", power_actions)
manager_source = (ROOT / "src/activities/ActivityManager.cpp").read_text()
remote_turn = "bool ActivityManager::remoteTurn(" + manager_source.split(
    "bool ActivityManager::remoteTurn(", 1
)[1].split("bool ActivityManager::handleForcedRefresh()", 1)[0]
harness = harness.replace("int main() {", r"""
#include <atomic>
#include <memory>
#include "activities/reader/RemoteTurnGate.h"
struct RenderLock { static bool peek() { return false; } };
struct ReaderActivity {
  std::atomic<bool> pageRendered{true};
  bool menu = false;
  int pages = 0, chapters = 0;
  bool inputOverPage() const { return menu; }
  bool pageTurn(bool forward) { pages += forward ? 1 : -1; return true; }
  bool skipPages(int step) { chapters += step; return true; }
};
struct ActivityManager {
  MappedInputManager& mappedInput;
  std::unique_ptr<ReaderActivity> currentActivity = std::make_unique<ReaderActivity>();
  bool context = true, foregroundReader = true;
  bool isRemoteReaderContext() const { return context; }
  bool isForegroundReader() const { return foregroundReader; }
  bool remoteClick(RemoteButton button) { return mappedInput.injectRemoteClick(button); }
  void requestUpdate() {}
  bool remoteTurn(bool forward, bool chapter);
};
""" + remote_turn + r"""
void checkRouting(MappedInputManager& input) {
  ActivityManager manager{input};
  input.update();
  assert(manager.remoteTurn(true, false));
  assert(manager.currentActivity->pages == 1 && !input.hasRemoteClick());
  for (bool reader : {true, false}) {
    manager.foregroundReader = reader;
    manager.currentActivity->menu = true;
    for (bool forward : {true, false}) {
      input.update();
      assert(manager.remoteTurn(forward, false));
      assert(input.wasPressed(forward ? MappedInputManager::Button::NavNext
                                     : MappedInputManager::Button::NavPrevious));
      assert(manager.currentActivity->pages == 1);
      assert(!manager.remoteTurn(forward, false));
    }
    input.update();
    assert(!manager.remoteTurn(true, true));
    assert(manager.currentActivity->chapters == 0 && !input.hasRemoteClick());
  }
  manager.context = false;
  assert(!manager.remoteTurn(true, false));
}
int main() {
""")
harness = harness.replace("  using Button =", "  checkRouting(input);\n  using Button =")
# Remote dispatch must work on both the button board and X4 Pro with click classification enabled.
harness = harness.replace("int main() {", "void checkRemoteButtons() {")
picker = (ROOT / "src/activities/reader/EpubReaderFootnoteSelectActivity.cpp").read_text()
picker_confirm = "  if ((mappedInput.wasReleased(" + picker.split(
    "  if ((mappedInput.wasReleased(", 1
)[1].split(" {", 1)[0]
harness += r"""
#include <vector>
bool pickerConfirms(const MappedInputManager& mappedInput) {
  std::vector<int> footnoteLinks{1};
  PICKER_CONFIRM_CONDITION { return true; }
  return false;
}
void checkPowerClicks() {
  BoardConfig::x4Pro = true;
  SETTINGS.shortPwrBtn = CrossPointSettings::PWR_CONFIRM;
  SETTINGS.doublePwrBtn = CrossPointSettings::PAGE_TURN;
  HalGPIO gpio;
  GfxRenderer renderer;
  MappedInputManager input(gpio, renderer);
  input.beginPowerInput(false, false);
  gpio.button = HalGPIO::BTN_POWER;
  auto frame = [&](unsigned long time, bool pressed, bool held, bool released, unsigned long duration) {
    clockMs = time;
    gpio.pressed = pressed; gpio.held = held; gpio.released = released; gpio.powerHeldMs = duration;
    input.update();
  };
  frame(2000, true, true, false, 0);
  frame(2020, false, false, true, 20);
  assert(input.homeButtonAction() == HomeButtonAction::Ignore);
  frame(2521, false, false, false, 20);
  assert(input.homeButtonAction() == HomeButtonAction::Confirm);
  frame(2522, false, false, false, 20);
  assert(input.homeButtonAction() == HomeButtonAction::Ignore);
  frame(3000, true, true, false, 0);
  frame(3020, false, false, true, 20);
  frame(3100, true, true, false, 0);
  frame(3120, false, false, true, 20);
  assert(input.homeButtonAction() == HomeButtonAction::NextPage);
  assert(!input.wasPowerSingleClick());
  assert(!pickerConfirms(input));
  frame(3700, false, false, false, 20);
  assert(input.homeButtonAction() == HomeButtonAction::Ignore);
  // A long release must not become Confirm after the normal 400ms short-click limit.
  frame(4000, true, true, false, 0);
  frame(4900, false, false, true, 900);
  assert(input.homeButtonAction() == HomeButtonAction::Ignore);
  assert(!input.wasPowerSingleClick() && !pickerConfirms(input));
  for (unsigned long duration : {301ul, 350ul, 400ul, 401ul}) {
    frame(5000, true, true, false, 0);
    frame(5000 + duration, false, false, true, duration);
    assert(input.wasPowerSingleClick() == (duration <= 400));
    assert(pickerConfirms(input) == (duration <= 400));
    assert((input.homeButtonAction() == HomeButtonAction::Confirm) == (duration <= 400));
  }
  // The picker accepts a single click even when Short click is Ignore.
  SETTINGS.shortPwrBtn = CrossPointSettings::IGNORE;
  frame(6000, true, true, false, 0);
  frame(6020, false, false, true, 20);
  assert(!pickerConfirms(input));
  frame(6521, false, false, false, 20);
  assert(input.wasPowerSingleClick() && pickerConfirms(input));
  assert(input.homeButtonAction() == HomeButtonAction::Ignore);
  frame(6522, false, false, false, 20);
  assert(!input.wasPowerSingleClick());
  // Configured Sleep is still dispatched separately from the single-click marker.
  SETTINGS.shortPwrBtn = CrossPointSettings::SLEEP;
  // The Paper Mono SDK reports a PMIC click with a zero hold duration.
  BoardConfig::paperMono = true;
  const unsigned long allowSleepAt = 7200;
  frame(7000, true, true, false, 0);
  frame(7020, false, false, true, 0);
  // Input was sampled during startup, but this loop reached sleep dispatch late.
  clockMs = 7201;
  dispatchSleep(input, gpio, true, allowSleepAt, 7020);
  assert(!slept);
  // The double-click wait would end after the startup sleep guard expires.
  frame(7521, false, false, false, 0);
  dispatchSleep(input, gpio, true, allowSleepAt);
  assert(!slept);
  // A fresh click after startup still sleeps after the double-click wait.
  frame(7600, true, true, false, 0);
  frame(7620, false, false, true, 0);
  dispatchSleep(input, gpio, true, allowSleepAt);
  assert(!slept);
  frame(8121, false, false, false, 0);
  dispatchSleep(input, gpio, true, allowSleepAt);
  assert(slept && !forwardedRelease);
  BoardConfig::paperMono = false;

  // Wake and restart contacts must never enter the configurable click classifier.
  SETTINGS.shortPwrBtn = CrossPointSettings::PWR_SYNC;
  for (const bool suppress : {false, true}) {
    input.beginPowerInput(suppress, true);
    frame(8200, false, true, false, 0);
    frame(8220, false, false, true, 20);
    assert(input.wasPowerReleaseConsumed());
    assert(!input.wasPowerSingleClick() && !pickerConfirms(input));
    frame(8721, false, false, false, 20);
    assert(input.homeButtonAction() == HomeButtonAction::Ignore);
    assert(!input.powerSleepClick() && !input.wasPowerSingleClick());
  }
  // A fresh press after the suppressed contact is released still dispatches normally.
  frame(9000, true, true, false, 0);
  frame(9020, false, false, true, 20);
  frame(9521, false, false, false, 20);
  assert(input.homeButtonAction() == HomeButtonAction::Sync);

  SETTINGS.shortPwrBtn = CrossPointSettings::SLEEP;
  frame(10000, true, true, false, 0);
  frame(10600, false, false, true, 600);
  assert(input.powerSleepRequested() && input.wasPowerReleaseConsumed());
  assert(!input.powerSleepClick() && !input.wasPowerSingleClick());
  checkSleepDispatch(input, gpio);
}

void checkBottomSwipes() {
  HalGPIO gpio;
  GfxRenderer renderer;
  MappedInputManager input(gpio, renderer);
  for (int height : {480, 800, 824, 1000, 1200, 1600}) {
    renderer.height = height;
    const int homeStart = height - height * 7 / 100;
    const int menuStart = height - height * 14 / 100;
    // Probe both sides of each inclusive boundary, including fractional pixel rounding.
    for (int y : {menuStart - 1, menuStart, homeStart - 1, homeStart, height - 1}) {
      gpio.swipeStartY = y;
      gpio.homePresent = false;
      assert(input.wasHomeGesture() == (y >= homeStart));
      assert(!input.wasReaderMenuSwipeUp());
      gpio.homePresent = true;
      assert(!input.wasHomeGesture());
      assert(input.wasReaderMenuSwipeUp() == (y >= menuStart));
    }
  }
}

// Single click Confirm, double click Back, hold sleeps.
void checkPowerConfirmBack() {
  using Button = MappedInputManager::Button;
  SETTINGS.shortPwrBtn = CrossPointSettings::PWR_CONFIRM;
  SETTINGS.doublePwrBtn = CrossPointSettings::PWR_BACK;
  HalGPIO gpio;
  GfxRenderer renderer;
  MappedInputManager input(gpio, renderer);
  input.beginPowerInput(false, false);
  gpio.button = HalGPIO::BTN_POWER;
  auto frame = [&](unsigned long time, bool pressed, bool held, bool released, unsigned long duration) {
    clockMs = time;
    gpio.pressed = pressed; gpio.held = held; gpio.released = released; gpio.powerHeldMs = duration;
    input.update();
  };
  frame(2000, true, true, false, 0);
  frame(2020, false, false, true, 20);
  assert(!input.wasReleased(Button::Confirm) && !input.wasReleased(Button::Back));
  frame(2521, false, false, false, 20);
  assert(input.wasReleased(Button::Confirm) && !input.wasReleased(Button::Back));
  frame(2522, false, false, false, 20);
  assert(!input.wasReleased(Button::Confirm));
  frame(3000, true, true, false, 0);
  frame(3020, false, false, true, 20);
  frame(3100, true, true, false, 0);
  frame(3120, false, false, true, 20);
  assert(input.wasPressed(Button::Back) && input.wasReleased(Button::Back));
  assert(!input.wasReleased(Button::Confirm) && input.getHeldTime() == 0);
  frame(3700, false, false, false, 20);
  assert(!input.wasReleased(Button::Back) && !input.wasReleased(Button::Confirm));
  frame(4000, true, true, false, 0);
  frame(4600, false, true, false, 600);
  assert(input.powerSleepRequested());
  frame(4900, false, false, true, 900);
  assert(!input.wasReleased(Button::Back) && !input.wasReleased(Button::Confirm));
}

int main() {
#if FREEINK_CAP_TOUCH
  checkBottomSwipes();
#endif
  checkPowerConfirmBack();
  for (const bool x4Pro : {false, true}) {
    BoardConfig::x4Pro = x4Pro;
    checkRemoteButtons();
  }
  checkPowerClicks();
}
"""
harness = harness.replace("PICKER_CONFIRM_CONDITION", picker_confirm)
main_source = (ROOT / "src/main.cpp").read_text()
# Rejected wakes must return to sleep before any frontlight restoration.
wake_validation = main_source.index("  switch (wakeupReason) {")
wake_validation_end = main_source.index("\n  }\n", wake_validation) + len("\n  }\n")
frontlight_init = main_source.index("  Frontlight.begin(")
assert wake_validation_end < frontlight_init < main_source.index("  handleSlideSwitch();", wake_validation_end)
release_guard = main_source.split("  if (mappedInputManager.wasPowerReleaseConsumed()) {", 1)[1].split(
    "  const bool powerDoubleClickEnabled =", 1)[0]
sleep_dispatch = main_source.split("  const bool awaitingClickWindow =", 1)[1].split(
    "#if FREEINK_DEVICE_PAPERMONO", 1)[0]
dispatch_harness = r"""
bool slept = false, forwardedRelease = false;
void enterDeepSleep() { slept = true; }
#define LOG_DBG(...) ((void)0)
void dispatchSleep(MappedInputManager& mappedInputManager, HalGPIO& gpio,
                   bool powerDoubleClickEnabled, unsigned long allowSleepAt,
                   unsigned long loopStartTime = millis()) {
  slept = forwardedRelease = false;
  if (mappedInputManager.wasPowerReleaseConsumed()) {
""" + release_guard + "  const bool awaitingClickWindow =" + sleep_dispatch + r"""
  forwardedRelease = true;
}
void checkSleepDispatch(MappedInputManager& input, HalGPIO& gpio) {
  dispatchSleep(input, gpio, false, 0);
  assert(slept && !forwardedRelease);
  dispatchSleep(input, gpio, true, 0);  // A long release is not a double-click candidate.
  assert(slept && !forwardedRelease);
  dispatchSleep(input, gpio, false, millis() + 1);
  assert(!slept && !forwardedRelease);  // Startup delay still consumes the release.
  input.beginPowerInput(true, true);
  input.update();
  dispatchSleep(input, gpio, false, 0);
  assert(!slept && !forwardedRelease);
  input.beginPowerInput(false, false);
  gpio.powerHeldMs = 150;
  input.update();
  dispatchSleep(input, gpio, true, 0);
  assert(!slept);  // Short click still waits for X4 Pro's double-click window.
}
"""
harness = harness.replace("void checkRemoteButtons() {", dispatch_harness + "void checkRemoteButtons() {")
with tempfile.TemporaryDirectory() as directory:
    directory = Path(directory)
    (directory / "HalGPIO.h").write_text(stub)
    cpp = directory / "remote_input.cpp"
    executable = directory / "remote_input"
    cpp.write_text("#include <initializer_list>\n" + harness)
    for hook_flags in ([], ["-DCROSSPOINT_SERIAL_TEST_HOOKS"]):
        for touch in (0, 1):
            subprocess.run([
                "c++", "-std=c++20", *hook_flags, f"-DFREEINK_CAP_TOUCH={touch}", "-I", str(directory),
                "-I", str(ROOT / "freeink-sdk/libs/ui/FreeInkUI/include"),
                "-I", str(ROOT / "src"), str(cpp), "-o", str(executable),
            ], check=True)
            subprocess.run([str(executable)], check=True)
print("Remote button and bottom swipe regression checks passed")
