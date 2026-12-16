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
#include "util/SlideSwitch.h"

namespace {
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
}  // namespace

void EdgeLightSlide::finish(const bool lightIsFinal) {
  if (active) {
    // On a lift the light is final, so a toggle made during the slide wins.
    // Sleep switches the light off before it cancels the slide, so that path
    // saves the state the slide chose.
    const uint8_t on = (lightIsFinal ? Frontlight.isOn() : lightOn) ? 1 : 0;
    if (SETTINGS.frontlightBrightness != Frontlight.brightness() || SETTINGS.frontlightWarmth != Frontlight.warmth() ||
        (lightOnChanged && SETTINGS.frontlightOn != on)) {
      SETTINGS.frontlightBrightness = Frontlight.brightness();
      SETTINGS.frontlightWarmth = Frontlight.warmth();
      if (lightOnChanged) SETTINGS.frontlightOn = on;
      SETTINGS.saveToFile();
    }
  }
  active = false;
  eligible = false;
}

void EdgeLightSlide::cancel(const MappedInputManager& mappedInput) {
  mappedInput.setTouchTakenOver(false);
  if (!tracking) return;
  if (active) mappedInput.suppressTouchContact();  // the next screen must not see the rest of the contact
  finish(false);
  *this = {};
}

EdgeLightSlide::State EdgeLightSlide::update(const MappedInputManager& mappedInput, const GfxRenderer& renderer) {
  mappedInput.setTouchTakenOver(false);
  const int width = renderer.getScreenWidth();
  const int height = renderer.getScreenHeight();
  const int band = bandWidth(width);
  int x = 0;
  int y = 0;
  if (!mappedInput.isScreenTouchHeld(x, y)) {
    const bool wasActive = active;
    if (wasActive) {
      mappedInput.suppressTouchContact();  // the lift is neither a tap nor a swipe
      finish(true);
    }
    *this = {};
    return wasActive ? State::Active : State::Idle;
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
    return State::Idle;
  }
  if (!eligible) return State::Idle;
  if (left ? x >= band : x < width - band) {
    // Drifting inward ends the slide at its last level. The rest of the
    // contact stays suppressed if the slide had already taken it.
    const bool wasActive = active;
    finish(true);
    if (wasActive) mappedInput.suppressTouchContact();
    return wasActive ? State::Active : State::Idle;
  }
  const int dx = x - startX;
  const int dy = y - startY;
  // The slide leaves on/off alone while the slide switch owns it.
  const bool canSwitch = !slideSwitchOwnsLight();
  bool tookOver = false;
  if (!active) {
    if (std::abs(dy) < minimumTravel(height) || std::abs(dy) * 2 < std::abs(dx) * 3) return State::Idle;
    // With the light off, only a brightness slide up does something: it switches the light on.
    const bool usable = left ? (Frontlight.isOn() || (canSwitch && dy < 0)) : Frontlight.hasColorTemperature();
    if (!usable) {
      eligible = false;
      return State::Idle;
    }
    active = true;
    tookOver = true;
    initialValue = left ? std::max<int>(1, Frontlight.brightness()) : Frontlight.warmth();
    haptic_feedback::touchAction();
  }
  const int change = levelChange(std::abs(dy), height);
  int target = std::clamp(initialValue + (dy < 0 ? change : -change), 0, 100);
  if (!left) {
    if (target != Frontlight.warmth()) Frontlight.setWarmth(static_cast<uint8_t>(target));
  } else {
    // Brightness runs 1-100 with a separate on/off state. Sliding below the
    // lowest level switches the light off; sliding back up in the same
    // contact switches it on again.
    if (!canSwitch && target < 1) target = 1;
    if (target <= 0) {
      if (Frontlight.isOn()) {
        Frontlight.setBrightness(1);
        Frontlight.setOn(false);
        turnedOff = true;
        lightOnChanged = true;
        lightOn = false;
      }
    } else {
      const bool turnOn = canSwitch && !Frontlight.isOn() && (turnedOff || dy < 0);
      if (target != Frontlight.brightness()) Frontlight.setBrightness(static_cast<uint8_t>(target));
      if (turnOn) {
        Frontlight.setOn(true);
        turnedOff = false;
        lightOnChanged = true;
        lightOn = true;
      }
    }
  }
  if (!tookOver) return State::Active;
  mappedInput.setTouchTakenOver(true);
  return State::TookOver;
}

#endif
