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
#include "util/EdgeLightLevel.h"
#include "util/SlideSwitch.h"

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
  const int band = edge_light_level::bandWidth(width);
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
    if (std::abs(dy) < edge_light_level::minimumTravel(height) || std::abs(dy) * 2 < std::abs(dx) * 3) {
      return State::Idle;
    }
    // With the light off, only a brightness slide up does something: it switches the light on.
    const bool usable =
        left ? (Frontlight.isOn() || (canSwitch && dy < 0)) : (Frontlight.isOn() && Frontlight.hasColorTemperature());
    if (!usable) {
      eligible = false;
      return State::Idle;
    }
    active = true;
    tookOver = true;
    lightOn = Frontlight.isOn();
    initialValue = left ? std::max<int>(1, Frontlight.brightness()) : Frontlight.warmth();
    haptic_feedback::touchAction();
  }
  // A toggle made elsewhere has saved its own state: for the rest of the
  // contact the slide leaves on/off alone.
  if (Frontlight.isOn() != lightOn) {
    lightOn = Frontlight.isOn();
    lightOnChanged = false;
    switchReleased = true;
  }
  if (!left) {
    const int target = edge_light_level::target(initialValue, dy, height);
    if (target != Frontlight.warmth()) Frontlight.setWarmth(static_cast<uint8_t>(target));
  } else {
    // Sliding below the lowest level switches the light off; sliding back up
    // in the same contact switches it on again.
    const bool maySwitch = canSwitch && !switchReleased;
    const int target = edge_light_level::brightnessTarget(initialValue, dy, height, maySwitch);
    if (target <= 0) {
      if (Frontlight.isOn()) {
        Frontlight.setBrightness(1);
        Frontlight.setOn(false);
        turnedOff = true;
        lightOnChanged = true;
        lightOn = false;
      }
    } else {
      // Only a slide that starts with the light off, or switched it off itself, switches it on.
      // A toggle made elsewhere during the slide stays.
      const bool turnOn = maySwitch && !Frontlight.isOn() && (turnedOff || tookOver);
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
