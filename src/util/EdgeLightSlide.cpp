#include "EdgeLightSlide.h"

#if FREEINK_CAP_TOUCH && FREEINK_CAP_FRONTLIGHT

#include <FreeInkUICore.h>
#include <GfxRenderer.h>
#include <HalFrontlight.h>

#include <algorithm>
#include <cstdlib>

#include "CrossPointSettings.h"
#include "HapticFeedback.h"
#include "MappedInputManager.h"

namespace {

// Width of the left and right screen-edge bands a slide must stay inside.
int bandWidth(const int screenWidth) { return std::max(32, screenWidth * 8 / 100); }

// Shortest vertical travel that counts as a slide.
int minimumTravel(const int screenHeight) { return std::max(60, screenHeight * 6 / 100); }

// The shortest slide changes the level by one; a slide over 60% of the height covers the whole range.
int levelChange(const int travel, const int screenHeight) {
  const int minimum = minimumTravel(screenHeight);
  if (travel < minimum) return 0;
  const int maximum = std::max(minimum + 1, screenHeight * 60 / 100);
  return 1 + (std::min(travel, maximum) - minimum) * 99 / (maximum - minimum);
}

// Level a slide asks for, 0-100. dy is the finger's vertical movement since
// the touch began; up (negative) raises the level.
int targetLevel(const int initialLevel, const int dy, const int screenHeight) {
  const int change = levelChange(std::abs(dy), screenHeight);
  return std::clamp(initialLevel + (dy < 0 ? change : -change), 0, 100);
}

}  // namespace

void EdgeLightSlide::finish() {
  if (active) {
    // Only the level this slide controls: the other may have a newer saved value.
    uint8_t& saved = left ? SETTINGS.frontlightBrightness : SETTINGS.frontlightWarmth;
    const uint8_t level = left ? Frontlight.brightness() : Frontlight.warmth();
    if (saved != level) {
      saved = level;
      SETTINGS.saveToFile();
    }
  }
  active = false;
  eligible = false;
}

void EdgeLightSlide::cancel(const MappedInputManager& mappedInput) {
  mappedInput.setTouchView(MappedInputManager::TouchView::Live);
  if (!tracking) return;
  if (active) mappedInput.suppressTouchContact();  // the next screen must not see the rest of the contact
  finish();
  *this = {};
}

void EdgeLightSlide::update(const MappedInputManager& mappedInput, const GfxRenderer& renderer) {
  mappedInput.setTouchView(MappedInputManager::TouchView::Live);
  const int width = renderer.getScreenWidth();
  const int height = renderer.getScreenHeight();
  const int band = bandWidth(width);
  int x = 0;
  int y = 0;
  if (!mappedInput.isScreenTouchHeld(x, y)) {
    if (active) mappedInput.suppressTouchContact();  // the lift is neither a tap nor a swipe
    finish();
    *this = {};
    return;
  }
  if (!tracking) {
    *this = {};
    tracking = true;
    left = x < band;
    // The top and bottom edges keep their own swipes (light panel, menu, Home).
    const int edgeZone = static_cast<int>(height * freeink::ui::EDGE_SWIPE_TOP_BOTTOM_FRAC);
    eligible = (left || x >= width - band) && y > edgeZone && y < height - edgeZone;
    startX = x;
    startY = y;
    return;
  }
  if (!eligible) return;
  const bool driftedInward = left ? x >= band : x < width - band;
  if (driftedInward || (active && !Frontlight.isOn())) {
    // Drifting inward, or another control switching the light off, ends the
    // slide at its last level. The rest of the contact stays suppressed if the
    // slide had already taken it.
    if (active) mappedInput.suppressTouchContact();
    finish();
    return;
  }
  const int dx = x - startX;
  const int dy = y - startY;
  bool tookOver = false;
  if (!active) {
    if (std::abs(dy) < minimumTravel(height) || std::abs(dy) * 2 < std::abs(dx) * 3) {
      return;
    }
    if (!Frontlight.isOn() || (!left && !Frontlight.hasColorTemperature())) {
      eligible = false;
      return;
    }
    active = true;
    tookOver = true;
    initialValue = left ? Frontlight.brightness() : Frontlight.warmth();
    haptic_feedback::touchAction();
  }
  const int target = targetLevel(initialValue, dy, height);
  if (left) {
    // The lowest level is 1%, as in the light panel.
    const int level = std::max(1, target);
    if (level != Frontlight.brightness()) Frontlight.setBrightness(static_cast<uint8_t>(level));
  } else if (target != Frontlight.warmth()) {
    Frontlight.setWarmth(static_cast<uint8_t>(target));
  }
  mappedInput.setTouchView(tookOver ? MappedInputManager::TouchView::Released : MappedInputManager::TouchView::Hidden);
}

#endif
