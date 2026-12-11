#include "LightEdgeGesture.h"

#include <HalFrontlight.h>

#include <algorithm>
#include <cstdint>
#include <cstdlib>

#include "CrossPointSettings.h"
#include "MappedInputManager.h"
#include "util/SlideSwitch.h"

namespace {

// Width of the active strip on each side, as a share of the screen width.
constexpr int EDGE_PERCENT = 8;
constexpr int EDGE_MIN_PX = 40;
// Vertical travel before the contact becomes a light drag (below it the touch
// is still a tap / ordinary swipe and is left alone).
constexpr int DRAG_START_PX = 24;
// Share of the screen height that sweeps the whole 0..100 range.
constexpr int FULL_RANGE_HEIGHT_PERCENT = 60;
// The dimmest setting, matching the control center (0 would just be "off").
constexpr int MIN_BRIGHTNESS = 1;

enum class Phase : uint8_t { Idle, Armed, Dragging };
enum class Side : uint8_t { Left, Right };

Phase phase = Phase::Idle;
Side side = Side::Left;
int startX = 0;
int startY = 0;
int startValue = 0;
int lastValue = -1;
bool lightTurnedOn = false;

void persist() {
  bool changed = false;
  if (SETTINGS.frontlightBrightness != Frontlight.brightness()) {
    SETTINGS.frontlightBrightness = Frontlight.brightness();
    changed = true;
  }
  if (SETTINGS.frontlightWarmth != Frontlight.warmth()) {
    SETTINGS.frontlightWarmth = Frontlight.warmth();
    changed = true;
  }
  if (lightTurnedOn && SETTINGS.frontlightOn == 0) {
    SETTINGS.frontlightOn = 1;
    changed = true;
  }
  if (changed) SETTINGS.saveToFile();
}

void apply(const int value) {
  const int percent = std::clamp(value, side == Side::Left ? MIN_BRIGHTNESS : 0, 100);
  if (percent == lastValue) return;
  lastValue = percent;
  if (side == Side::Left) {
    Frontlight.setBrightness(static_cast<uint8_t>(percent));
    // Dragging brightness while the light is off switches it on, like the
    // control-center slider does (unless the slide switch owns on/off).
    if (!Frontlight.isOn() && !slideSwitchOwnsLight()) {
      Frontlight.setOn(true);
      lightTurnedOn = true;
    }
  } else {
    if (Frontlight.hasColorTemperature()) Frontlight.setWarmth(static_cast<uint8_t>(percent));
  }
}

}  // namespace

namespace LightEdgeGesture {

bool update(MappedInputManager& input, const int screenWidth, const int screenHeight) {
  if (!input.hasTouch() || !Frontlight.present()) return false;

  int x = 0;
  int y = 0;

  if (input.wasScreenTouchPressed(x, y)) {
    phase = Phase::Idle;
    const int band = std::max(EDGE_MIN_PX, screenWidth * EDGE_PERCENT / 100);
    if (x < band) {
      side = Side::Left;
      phase = Phase::Armed;
    } else if (x >= screenWidth - band) {
      side = Side::Right;
      // No warm/cool LEDs on this board: leave the right edge to other gestures.
      if (Frontlight.hasColorTemperature()) phase = Phase::Armed;
    }
    startX = x;
    startY = y;
    lightTurnedOn = false;
    lastValue = -1;
  }

  if (phase == Phase::Idle) return false;

  if (input.isScreenTouchHeld(x, y)) {
    const int dx = x - startX;
    const int dy = y - startY;
    if (phase == Phase::Armed) {
      if (std::abs(dy) < DRAG_START_PX) return false;
      if (std::abs(dx) > std::abs(dy)) {
        // Mostly horizontal: that is the Back swipe, not ours.
        phase = Phase::Idle;
        return false;
      }
      phase = Phase::Dragging;
      startValue = side == Side::Left ? Frontlight.brightness() : Frontlight.warmth();
    }
    // Sweeping FULL_RANGE_HEIGHT_PERCENT of the screen height covers 0..100.
    const int fullRangePx = std::max(1, screenHeight * FULL_RANGE_HEIGHT_PERCENT / 100);
    apply(startValue + (-dy * 100) / fullRangePx);
    return true;
  }

  // Finger is no longer down.
  const bool wasDragging = phase == Phase::Dragging;
  phase = Phase::Idle;
  if (wasDragging) {
    persist();
    return true;  // swallow the release frame so no swipe/tap fires from it
  }
  return false;
}

}  // namespace LightEdgeGesture
