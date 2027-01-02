"""Compile production button mapping; run with python3 test/test_side_button_orientation.py."""

from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
source = (ROOT / "src/MappedInputManager.cpp").read_text()
mapping = source[source.index("bool MappedInputManager::isNavDirectionSwapped()"):
                 source.index("namespace {", source.index("bool MappedInputManager::mapButton("))]
mapping += source[source.index("MappedInputManager::Labels MappedInputManager::mapLabels("):
                  source.index("int MappedInputManager::getPressedFrontButton()")]
settings = (ROOT / "src/CrossPointSettings.cpp").read_text()
migration_start = settings.index('  if (doc["sideButtonFollowOrientation"].isNull())')
migration = settings[migration_start:settings.index("\n  }", migration_start) + 4]

panel = (ROOT / "src/activities/util/FrontlightPanelActivity.cpp").read_text()
preview_setup = panel[panel.index("    static constexpr fui::Rotation rotations[]"):panel.index("    const fui::Rect row = screen.takeTop(kQuickControlSize)")]
preview_draw = panel[panel.index("      screen.target().bitmap(iconRect"):panel.index("      // A tile whose function")]
reader = (ROOT / "src/activities/reader/ReaderUtils.h").read_text()
detect_turn_start = reader.index("struct FrontPageTurnButtons")
detect_turn_end = reader.index("\n}\n", reader.index("inline PageTurnResult detectPageTurn", detect_turn_start)) + 3
detect_turn = reader[detect_turn_start:detect_turn_end]
long_press = source[source.index("bool MappedInputManager::wasLongPressed("):
                    source.index("unsigned long MappedInputManager::getHeldTime()")]
epub_reader = (ROOT / "src/activities/reader/EpubReaderActivity.cpp").read_text()
other_reader = (ROOT / "src/activities/reader/ReaderActivity.cpp").read_text()


def reader_step(text, end):
    # The lines that let a touch win, then the long press lines.
    touch = text.index("  const bool touchTurn = ")
    held = text.index("  const unsigned long heldMs = ", touch)
    return text[touch:text.index("  if (!prevTriggered && !nextTriggered)", touch)] + text[held:text.index(end, held)]


epub_step = reader_step(epub_reader, "  const bool sectionLoaded = ")
other_step = reader_step(other_reader, "  // A skip is navigation")
update_start = source.index("void MappedInputManager::update(")
latch_clear_start = source.index("  for (uint8_t value = 0; value <= static_cast<uint8_t>(Button::ScreenDown)", update_start)
latch_clear = source[latch_clear_start:source.index("\n}\n", update_start) + 1]

stub = r"""
#pragma once
#include <cstdint>
struct HalGPIO {
  enum { BTN_BACK, BTN_CONFIRM, BTN_LEFT, BTN_RIGHT, BTN_UP, BTN_DOWN, BTN_POWER };
  int pressed = -1;
  int alsoPressed = -1;
  // A hold in progress: the button is down with no press or release edge.
  bool holdOnly = false;
  int released = -1;
  unsigned long heldTime = 0;
  bool touch = false;
  bool hasTouch() const { return touch; }
  bool wasPressed(uint8_t b) const { return !holdOnly && pressed == b; }
  bool wasReleased(uint8_t b) const { return (!holdOnly && pressed == b) || released == b; }
  bool isPressed(uint8_t b) const { return pressed == b || alsoPressed == b; }
  bool isCapacitivePagePressed(uint8_t) const { return false; }
  bool wasPinch(float&) const { return false; }
  bool isPowerButtonPhysicallyPressed() const { return isPressed(BTN_POWER); }
};
"""
harness = r"""
#include <cassert>
#include <cstdint>
#include <initializer_list>
#include <FreeInkUICore.h>
namespace fui = freeink::ui;
namespace BoardConfig {
  bool onePage = false;
  bool isOnePage() { return onePage; }
  bool isMetalioEInk4Plus() { return false; }
}
#define private public
#include "MappedInputManager.h"
#undef private
class GfxRenderer {
 public:
  enum Orientation { Portrait, LandscapeClockwise, PortraitInverted, LandscapeCounterClockwise };
  Orientation orientation = Portrait;
  Orientation getOrientation() const { return orientation; }
};
struct CrossPointSettings {
  enum { PORTRAIT, LANDSCAPE_CW, INVERTED, LANDSCAPE_CCW, ORIENTATION_COUNT };
  enum { OFF, CHAPTER_SKIP, ORIENTATION_CHANGE };
  enum { VIBRATION_TOUCH_PAGE = 1 };
  uint8_t vibration = 0, hapticIntensity = 0;
  enum SHORT_PWRBTN { PAGE_TURN };
  uint8_t orientation = PORTRAIT, longPressButtonBehavior = OFF, shortPwrBtn = 255;
  bool tiltPageTurn = false;
  enum { PREV_NEXT, NEXT_PREV, SIDE_BUTTONS_DISABLED, NEXT_NEXT, PREV_PREV };
  uint8_t frontButtonBack = 0, frontButtonConfirm = 1, frontButtonLeft = 2, frontButtonRight = 3;
  uint8_t frontButtonFollowOrientation = 0, sideButtonFollowOrientation = 0, sideButtonLayout = PREV_NEXT;
} SETTINGS;
struct SavedValue {
  bool missing;
  bool isNull() const { return missing; }
};
struct Document {
  bool missing;
  SavedValue operator[](const char*) const { return {missing}; }
};
bool migrate(bool missing, uint8_t savedSide) {
  Document doc{missing};
  uint8_t sideButtonFollowOrientation = savedSide;
  bool needsResave = false;
""" + migration + r"""
  assert(sideButtonFollowOrientation == (missing ? 0 : savedSide));
  return needsResave;
}
""" + mapping + r"""
bool MappedInputManager::wasPressed(Button b) const { return mapButton(b, &HalGPIO::wasPressed); }
bool MappedInputManager::wasReleased(Button b) const { return mapButton(b, &HalGPIO::wasReleased); }
unsigned long MappedInputManager::getHeldTime() const { return gpio.heldTime; }
// update() itself needs the whole board; only its latch handling matters here.
void MappedInputManager::update(bool) const {
""" + latch_clear + r"""}
struct HalHaptics {
  static void longPress(bool, uint8_t) {}
};
""" + long_press + r"""
struct {
  bool wasTiltedForward() const { return false; }
  bool wasTiltedBack() const { return false; }
} halTiltSensor;
namespace ReaderUtils {
constexpr unsigned long SKIP_HOLD_MS = 700;
""" + detect_turn + r"""
}
using namespace ReaderUtils;

// Record the bitmap rotation and underline actually sent to the draw target.
struct PreviewScreen {
  fui::Rotation rotation{};
  fui::Rect underline{};
  PreviewScreen& target() { return *this; }
  void bitmap(fui::Rect, fui::BitmapRef, fui::BitmapMode, fui::Paint, fui::Rotation r) { rotation = r; }
  void fill(fui::Rect rect, fui::Paint) { underline = rect; }
};
void checkPreview(GfxRenderer& renderer) {
  using R = fui::Rotation;
  // Rows are the open panel, columns the requested reading orientation.
  constexpr R expected[4][4] = {
      {R::None, R::CCW90, R::R180, R::CW90}, {R::CW90, R::None, R::CCW90, R::R180},
      {R::R180, R::CW90, R::None, R::CCW90}, {R::CCW90, R::R180, R::CW90, R::None},
  };
  constexpr fui::Rect iconRect{0, 0, 32, 32};
  constexpr int id = 2;
  const fui::BitmapRef icons[3]{};
  const fui::Paint foreground{}, ink{};
  for (int active = 0; active < 4; ++active) {
    renderer.orientation = static_cast<GfxRenderer::Orientation>(active);
    for (int selected = 0; selected < 4; ++selected) {
      SETTINGS.orientation = selected;
      PreviewScreen screen;
""" + preview_setup + preview_draw + r"""
      const R rotation = expected[active][selected];
      assert(screen.rotation == rotation);
      const auto line = screen.underline;
      switch (rotation) {
        case R::None:  assert(line.x == 4 && line.y == 29 && line.width == 24 && line.height == 3); break;
        case R::CW90:  assert(line.x == 0 && line.y == 4 && line.width == 3 && line.height == 24); break;
        case R::R180:  assert(line.x == 4 && line.y == 0 && line.width == 24 && line.height == 3); break;
        case R::CCW90: assert(line.x == 29 && line.y == 4 && line.width == 3 && line.height == 24); break;
      }
    }
  }
}
namespace haptic_feedback {
void touchAction(bool) {}
}
struct TouchTurn {
  bool prev = false, next = false;
  unsigned long heldMs = 0;
};
struct Outcome {
  int step = 0;     // rotation steps
  int skipped = 0;  // chapter skip direction
};
// The EPUB reader's own long press lines: chapter skip, then the rotation with applyOrientation() and
// consumeHeldButtons().
void epubLongPress(GfxRenderer& renderer, MappedInputManager& mappedInput, const PageTurnResult turn,
                   const TouchTurn touch, int& skipped) {
  auto [prevTriggered, nextTriggered, noHold] = turn;
  const auto applyOrientation = [&renderer](const uint8_t orientation) {
    SETTINGS.orientation = orientation;
    renderer.orientation = static_cast<GfxRenderer::Orientation>(orientation);
  };
  const auto skipPages = [&skipped](const int amount) {
    skipped = amount;
    return true;
  };
  const auto notePageTurn = [](bool, bool) {};
  const auto requestUpdate = [] {};
""" + epub_step + r"""}
Outcome longPress(GfxRenderer& renderer, MappedInputManager& input, const PageTurnResult turn,
                  const TouchTurn touch = {}) {
  const uint8_t before = SETTINGS.orientation;
  Outcome outcome;
  epubLongPress(renderer, input, turn, touch, outcome.skipped);
  outcome.step = (SETTINGS.orientation - before + 4) % 4;
  return outcome;
}
int rotate(GfxRenderer& renderer, MappedInputManager& input, const PageTurnResult turn, const TouchTurn touch = {}) {
  return longPress(renderer, input, turn, touch).step;
}
// The same for the other readers: the pages moved, 10 at a time for a skip.
int otherReaderPages(MappedInputManager& mappedInput, const PageTurnResult turn, const TouchTurn touch = {}) {
  auto [prevTriggered, nextTriggered, noHold] = turn;
  int pages = 0;
  const auto skipPages = [&pages](const int amount) {
    pages = amount;
    return true;
  };
  const auto pageTurn = [&pages](const bool forward) {
    pages = forward ? 1 : -1;
    return true;
  };
""" + other_step + r"""
  return changed ? pages : 0;
}
// Long press to rotate: the reader's own step, then what its loop does around it.
int rotateByHold(HalGPIO& gpio, GfxRenderer& renderer, MappedInputManager& mappedInput, const int physical,
                 const bool leaveReaderBeforeRelease = false) {
  gpio.pressed = physical;
  gpio.holdOnly = true;
  gpio.heldTime = SKIP_HOLD_MS;
  const auto turn = detectPageTurn(mappedInput);
  assert(turn.prev != turn.next);
  const int step = rotate(renderer, mappedInput, turn);
  // Still held under the new mapping: no second rotation.
  gpio.heldTime += 100;
  const auto held = detectPageTurn(mappedInput);
  assert(!held.prev && !held.next);
  // Only the button that is down is latched. Physical and logical buttons have the same order here.
  assert(mappedInput.suppressedReleaseButtons == 1u << physical);
  // Leaving the reader puts the screen back to portrait while the button is
  // still down; its release must still clear every latch.
  const auto rotated = renderer.orientation;
  if (leaveReaderBeforeRelease) renderer.orientation = GfxRenderer::Portrait;
  // The release is swallowed, as ActivityManager::loop() does.
  gpio.pressed = -1;
  gpio.holdOnly = false;
  gpio.released = physical;
  mappedInput.update();
  assert(mappedInput.longPressFiredButtons == 0);
  assert(mappedInput.consumeSuppressedRelease());
  assert(mappedInput.suppressedReleaseButtons == 0);
  renderer.orientation = rotated;
  // A short press afterwards turns one page.
  gpio.released = physical;
  gpio.heldTime = 100;
  assert(!mappedInput.consumeSuppressedRelease());
  const auto shortPress = detectPageTurn(mappedInput);
  assert(shortPress.prev != shortPress.next);
  gpio.released = -1;
  return step;
}
// The hold passes the threshold between two loops and the button is up at the next one.
int rotateOnRelease(HalGPIO& gpio, GfxRenderer& renderer, MappedInputManager& mappedInput, const int physical) {
  gpio.pressed = -1;
  gpio.holdOnly = false;
  gpio.released = physical;
  gpio.heldTime = SKIP_HOLD_MS;
  assert(!mappedInput.consumeSuppressedRelease());
  const auto turn = detectPageTurn(mappedInput);
  assert(turn.prev != turn.next);
  const int step = rotate(renderer, mappedInput, turn);
  // Nothing is held, so nothing stays latched.
  assert(mappedInput.longPressFiredButtons == 0 && mappedInput.suppressedReleaseButtons == 0);
  gpio.released = -1;
  return step;
}
// Power set to turn pages is clicked in this frame.
void clickPower(HalGPIO& gpio, MappedInputManager& input) {
  SETTINGS.shortPwrBtn = CrossPointSettings::PAGE_TURN;
  input.powerButtonInput.begin(false, false);
  input.powerButtonInput.update(true, false, 100, 400);
  input.powerButtonInput.update(false, true, 200, 400);
  gpio.released = HalGPIO::BTN_POWER;
  assert(input.wasPowerSingleClick());
}
void endPowerClick(HalGPIO& gpio, MappedInputManager& input) {
  gpio.released = -1;
  input.powerButtonInput.update(false, false, 0, 400);
  SETTINGS.shortPwrBtn = 255;
}
// A second button is down when a page button rotates the screen by step, or is pressed afterwards.
void checkSecondHeldButton(HalGPIO& gpio, GfxRenderer& renderer, MappedInputManager& input, const int physical,
                           const int step) {
  using Button = MappedInputManager::Button;
  const auto rotateWith = [&](const int other) {
    gpio.pressed = physical;
    gpio.alsoPressed = other;
    gpio.holdOnly = true;
    gpio.heldTime = SKIP_HOLD_MS;
    const auto turn = detectPageTurn(input);
    return rotate(renderer, input, turn);
  };
  const auto release = [&](int& button) {
    gpio.released = button;
    button = -1;
    input.update();
    const bool swallowed = input.consumeSuppressedRelease();
    gpio.released = -1;
    return swallowed;
  };
  // Back, Confirm and Power keep their role: their release still acts.
  for (int other : {HalGPIO::BTN_BACK, HalGPIO::BTN_CONFIRM, HalGPIO::BTN_POWER}) {
    rotateWith(other);
    assert(!release(gpio.alsoPressed));
    assert(release(gpio.pressed));
  }
  // A Power click set to turn pages turns one page and does not rotate again.
  rotateWith(HalGPIO::BTN_POWER);
  gpio.alsoPressed = -1;
  clickPower(gpio, input);
  assert(!input.consumeSuppressedRelease());
  const auto click = detectPageTurn(input);
  assert(click.next && !click.prev && click.noHold);
  assert(rotate(renderer, input, click) == 0);
  SETTINGS.longPressButtonBehavior = CrossPointSettings::CHAPTER_SKIP;
  assert(longPress(renderer, input, click).skipped == 0);
  assert(otherReaderPages(input, click) == 1);
  SETTINGS.longPressButtonBehavior = CrossPointSettings::ORIENTATION_CHANGE;
  endPowerClick(gpio, input);
  assert(release(gpio.pressed));
  // The click ends in the frame in which the hold reaches the threshold: the hold still counts.
  clickPower(gpio, input);
  assert(rotateWith(-1) == step);
  endPowerClick(gpio, input);
  assert(release(gpio.pressed));
  SETTINGS.longPressButtonBehavior = CrossPointSettings::CHAPTER_SKIP;
  gpio.pressed = physical;
  clickPower(gpio, input);
  const auto skip = detectPageTurn(input);
  assert(skip.prev != skip.next);
  assert(longPress(renderer, input, skip).skipped == (skip.next ? 1 : -1));
  assert(otherReaderPages(input, skip) == (skip.next ? 10 : -10));
  endPowerClick(gpio, input);
  assert(release(gpio.pressed));
  SETTINGS.longPressButtonBehavior = CrossPointSettings::ORIENTATION_CHANGE;
  // A release that was already suppressed stays suppressed.
  input.suppressNextRelease(Button::Confirm);
  rotateWith(HalGPIO::BTN_CONFIRM);
  assert(release(gpio.alsoPressed));
  assert(release(gpio.pressed));
  // A second page button neither rotates again nor turns a page.
  for (int other : {HalGPIO::BTN_LEFT, HalGPIO::BTN_RIGHT, HalGPIO::BTN_UP, HalGPIO::BTN_DOWN}) {
    if (other == physical) continue;
    rotateWith(other);
    const auto held = detectPageTurn(input);
    assert(!held.prev && !held.next);
    assert(release(gpio.alsoPressed));
    assert(release(gpio.pressed));
  }
  // The same for one pressed after the rotation. The held time is the first button's, so even a tap
  // arrives as a long press, and it stays so if the first button is let go before the second.
  for (int other : {HalGPIO::BTN_LEFT, HalGPIO::BTN_RIGHT, HalGPIO::BTN_UP, HalGPIO::BTN_DOWN}) {
    if (other == physical) continue;
    for (bool firstUpFirst : {false, true}) {
      assert(rotateWith(-1) == step);
      gpio.alsoPressed = other;
      gpio.heldTime = SKIP_HOLD_MS + 300;
      input.update();
      assert(!input.consumeSuppressedRelease());
      auto turn = detectPageTurn(input);
      assert(!turn.prev && !turn.next);
      assert(release(firstUpFirst ? gpio.pressed : gpio.alsoPressed));
      input.update();
      turn = detectPageTurn(input);
      assert(!turn.prev && !turn.next);
      assert(release(firstUpFirst ? gpio.alsoPressed : gpio.pressed));
      input.update();
      assert(!input.pageHoldConsumed);
      // With both up, the next press counts again.
      gpio.alsoPressed = other;
      gpio.heldTime = SKIP_HOLD_MS;
      input.update();
      turn = detectPageTurn(input);
      assert(turn.prev != turn.next);
      assert(release(gpio.alsoPressed));
    }
    // It replaces the first button within one frame, so the held time never restarts.
    assert(rotateWith(-1) == step);
    gpio.alsoPressed = other;
    assert(release(gpio.pressed));
    const auto replaced = detectPageTurn(input);
    assert(!replaced.prev && !replaced.next);
    // The first button comes back the same way, as when a front button is tapped over another one that
    // shares its ADC pin.
    gpio.pressed = physical;
    assert(release(gpio.alsoPressed));
    const auto back = detectPageTurn(input);
    assert(!back.prev && !back.next);
    assert(release(gpio.pressed));
    input.update();
    assert(!input.pageHoldConsumed);
    // A screenshot skips the activity loop, so this release is never consumed. The next one still counts.
    assert(rotateWith(-1) == step);
    gpio.alsoPressed = other;
    input.update();
    gpio.released = other;
    gpio.alsoPressed = -1;
    input.update();
    gpio.released = -1;
    input.update();
    assert(release(gpio.pressed));
    gpio.alsoPressed = other;
    input.update();
    assert(!release(gpio.alsoPressed));
  }
  assert(input.longPressFiredButtons == 0 && input.suppressedReleaseButtons == 0);
  gpio.holdOnly = false;
}
// A long touch rotates by its own direction, with or without a button down or a Power click.
void checkTouchRotation(HalGPIO& gpio, GfxRenderer& renderer, MappedInputManager& input) {
  for (int start = 0; start < 4; ++start) {
    for (int held : {-1, int(HalGPIO::BTN_LEFT), int(HalGPIO::BTN_RIGHT), int(HalGPIO::BTN_UP), int(HalGPIO::BTN_DOWN)}) {
      for (bool next : {false, true}) {
        for (bool powerClick : {false, true}) {
          const TouchTurn touch{!next, next, SKIP_HOLD_MS};
          gpio.heldTime = 0;
          SETTINGS.orientation = start;
          renderer.orientation = static_cast<GfxRenderer::Orientation>(start);
          gpio.pressed = held;
          gpio.holdOnly = true;
          if (powerClick) clickPower(gpio, input);
          const auto turn = detectPageTurn(input);
          assert(!turn.prev && turn.next == powerClick);
          SETTINGS.longPressButtonBehavior = CrossPointSettings::CHAPTER_SKIP;
          assert(longPress(renderer, input, turn, touch).skipped == (next ? 1 : -1));
          assert(otherReaderPages(input, turn, touch) == (next ? 10 : -10));
          SETTINGS.longPressButtonBehavior = CrossPointSettings::ORIENTATION_CHANGE;
          assert(rotate(renderer, input, turn, touch) == (next ? 3 : 1));
          // A page button or a tilt the other way in the same frame does not change that.
          for (bool noHold : {false, true}) {
            const PageTurnResult opposite{next, !next, noHold};
            SETTINGS.longPressButtonBehavior = CrossPointSettings::CHAPTER_SKIP;
            assert(longPress(renderer, input, opposite, touch).skipped == (next ? 1 : -1));
            assert(otherReaderPages(input, opposite, touch) == (next ? 10 : -10));
            SETTINGS.longPressButtonBehavior = CrossPointSettings::ORIENTATION_CHANGE;
            assert(rotate(renderer, input, opposite, touch) == (next ? 3 : 1));
          }
          endPowerClick(gpio, input);
          gpio.pressed = -1;
          input.update();
          assert(input.suppressedReleaseButtons == 0);
        }
      }
    }
  }
  gpio.holdOnly = false;
}
int checkLongPressRotation(HalGPIO& gpio, GfxRenderer& renderer, MappedInputManager& input) {
  int holds = 0;
  SETTINGS.longPressButtonBehavior = CrossPointSettings::ORIENTATION_CHANGE;
  for (bool touch : {false, true}) {
    gpio.touch = touch;
    for (uint8_t front : {0, 1}) {
      SETTINGS.frontButtonFollowOrientation = front;
      for (uint8_t side : {0, 1}) {
        SETTINGS.sideButtonFollowOrientation = side;
        for (uint8_t layout : {CrossPointSettings::PREV_NEXT, CrossPointSettings::NEXT_PREV,
                               CrossPointSettings::NEXT_NEXT, CrossPointSettings::PREV_PREV}) {
          SETTINGS.sideButtonLayout = layout;
          for (int physical : {HalGPIO::BTN_LEFT, HalGPIO::BTN_RIGHT, HalGPIO::BTN_UP, HalGPIO::BTN_DOWN}) {
            SETTINGS.orientation = CrossPointSettings::PORTRAIT;
            renderer.orientation = GfxRenderer::Portrait;
            // One button turns the same way every time, so four holds visit all four orientations.
            const int step = rotateByHold(gpio, renderer, input, physical);
            assert(step == 1 || step == 3);
            for (int hold = 1; hold < 4; ++hold) assert(rotateByHold(gpio, renderer, input, physical) == step);
            assert(SETTINGS.orientation == CrossPointSettings::PORTRAIT);
            for (int hold = 0; hold < 4; ++hold) assert(rotateByHold(gpio, renderer, input, physical, true) == step);
            assert(SETTINGS.orientation == CrossPointSettings::PORTRAIT);
            // From portrait a next-page button steps back and a previous-page button forward, as before.
            if (!touch && !front && !side && layout == CrossPointSettings::PREV_NEXT) {
              const bool next = physical == HalGPIO::BTN_RIGHT || physical == HalGPIO::BTN_DOWN;
              assert(step == (next ? 3 : 1));
            }
            // A long press seen on the release turns the same way.
            for (int hold = 0; hold < 4; ++hold) assert(rotateOnRelease(gpio, renderer, input, physical) == step);
            assert(SETTINGS.orientation == CrossPointSettings::PORTRAIT);
            holds += 12;
            checkSecondHeldButton(gpio, renderer, input, physical, step);
          }
          checkTouchRotation(gpio, renderer, input);
        }
      }
    }
  }
  SETTINGS = CrossPointSettings{};
  renderer.orientation = GfxRenderer::Portrait;
  gpio = HalGPIO{};
  return holds;
}
int main() {
  HalGPIO gpio;
  GfxRenderer renderer;
  checkPreview(renderer);
  {
    MappedInputManager rotationInput(gpio, renderer);
    assert(checkLongPressRotation(gpio, renderer, rotationInput) == 1536);
  }
  MappedInputManager input(gpio, renderer);
  using Button = MappedInputManager::Button;
  int checks = 0;
  // Columns: portrait, landscape CW, upside-down portrait, landscape CCW.
  constexpr bool expectedSideSwaps[2][4] = {
      {false, false, true, false},
      {false, true, true, true},
  };
  for (bool touch : {false, true}) {
    gpio.touch = touch;
    for (bool front : {false, true}) {
      SETTINGS.frontButtonFollowOrientation = front;
      for (uint8_t side : {0, 1}) {
        SETTINGS.sideButtonFollowOrientation = side;
        assert(migrate(true, side));
        assert(!migrate(false, side));
        for (int orientation = 0; orientation < 4; ++orientation) {
          renderer.orientation = static_cast<GfxRenderer::Orientation>(orientation);
          const bool swapSide = expectedSideSwaps[side][orientation];
          const bool swapNav = (touch || front) && (renderer.orientation == GfxRenderer::PortraitInverted ||
                                                   renderer.orientation == GfxRenderer::LandscapeCounterClockwise);
          assert(input.isNavDirectionSwapped() == swapNav);
          const char* previous = "previous";
          const char* next = "next";
          const auto labels = input.mapLabels("back", "confirm", previous, next);
          assert(labels.btn3 == (swapNav ? next : previous));
          assert(labels.btn4 == (swapNav ? previous : next));
          BoardConfig::onePage = true;
          const auto onePageLabels = input.mapLabels("back", "confirm", previous, next);
          assert(onePageLabels.btn1 == labels.btn1);
          assert(onePageLabels.btn2 == labels.btn3);
          assert(onePageLabels.btn3 == labels.btn4);
          assert(onePageLabels.btn4 == labels.btn2);
          BoardConfig::onePage = false;
          for (uint8_t layout = 0; layout < 5; ++layout) {
            SETTINGS.sideButtonLayout = layout;
            for (int physical = 0; physical < 7; ++physical) {
              gpio.pressed = physical;
              const bool up = physical == HalGPIO::BTN_UP;
              const bool down = physical == HalGPIO::BTN_DOWN;
              bool prev = false, next = false;
              switch (layout) {
                case CrossPointSettings::PREV_NEXT:
                  prev = swapSide ? down : up;
                  next = swapSide ? up : down;
                  break;
                case CrossPointSettings::NEXT_PREV:
                  prev = swapSide ? up : down;
                  next = swapSide ? down : up;
                  break;
                case CrossPointSettings::NEXT_NEXT: next = up || down; break;
                case CrossPointSettings::PREV_PREV: prev = up || down; break;
                default: break;
              }
              const auto turn = detectPageTurn(input);
              assert(turn.prev == (prev || physical == (swapNav ? HalGPIO::BTN_RIGHT : HalGPIO::BTN_LEFT)));
              assert(turn.next == (next || physical == (swapNav ? HalGPIO::BTN_LEFT : HalGPIO::BTN_RIGHT)));
              for (auto query : {&HalGPIO::wasPressed, &HalGPIO::wasReleased, &HalGPIO::isPressed}) {
                assert(input.mapButton(Button::PageBack, query) == prev);
                assert(input.mapButton(Button::PageForward, query) == next);
                assert(input.mapButton(Button::Up, query) == up);
                assert(input.mapButton(Button::Down, query) == down);
                const bool navPrevious = swapNav ? (down || physical == HalGPIO::BTN_RIGHT)
                                                 : (up || physical == HalGPIO::BTN_LEFT);
                const bool navNext = swapNav ? (up || physical == HalGPIO::BTN_LEFT)
                                             : (down || physical == HalGPIO::BTN_RIGHT);
                assert(input.mapButton(Button::NavPrevious, query) == navPrevious);
                assert(input.mapButton(Button::NavNext, query) == navNext);
                ++checks;
              }
            }
          }
        }
      }
    }
  }
  assert(checks == 3360);
}
"""
with tempfile.TemporaryDirectory() as directory:
    tmp = Path(directory)
    (tmp / "HalGPIO.h").write_text(stub)
    (tmp / "orientation.cpp").write_text(harness)
    subprocess.run(["c++", "-std=c++20", "-Wall", "-Wextra", "-Werror", "-I" + directory,
                    "-I" + str(ROOT / "src"), "-I" + str(ROOT / "freeink-sdk/libs/ui/FreeInkUI/include"), str(tmp / "orientation.cpp"), "-o", str(tmp / "orientation")], check=True)
    subprocess.run([str(tmp / "orientation")], check=True)
print("Passed: front/side page turns, 3,360 button mappings, 1,536 long-press rotations, second held or later pressed buttons, long touches, Power clicks, legacy settings, and all 16 rotation previews")
