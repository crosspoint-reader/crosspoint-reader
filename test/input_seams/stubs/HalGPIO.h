#pragma once

#include <Arduino.h>

#include <cstdint>

// Test double for the SDK-facing HalGPIO boundary. Its shared hold timer
// mirrors InputManager::applyStateChange(): the group timer starts when the
// first button goes down and keeps running while any button stays down. That
// is the production behaviour a brief second press used to inherit.
class HalGPIO {
 public:
  static constexpr uint8_t BTN_BACK = 0;
  static constexpr uint8_t BTN_CONFIRM = 1;
  static constexpr uint8_t BTN_LEFT = 2;
  static constexpr uint8_t BTN_RIGHT = 3;
  static constexpr uint8_t BTN_UP = 4;
  static constexpr uint8_t BTN_DOWN = 5;
  static constexpr uint8_t BTN_POWER = 6;

  enum class DeviceType : uint8_t { X4, X3 };

  void resetForTest() {
    for (bool& slot : held) slot = false;
    currentState = 0;
    pressedEvents = 0;
    releasedEvents = 0;
    pressStart = 0;
    pressFinish = 0;
    hasTouchDevice = false;
    backSwipe = false;
  }

  void press(uint8_t button) {
    if (button < 8) held[button] = true;
  }
  void release(uint8_t button) {
    if (button < 8) held[button] = false;
  }
  void setHasTouch(bool enabled) { hasTouchDevice = enabled; }
  void setBackSwipe(bool enabled) { backSwipe = enabled; }

  void update() {
    uint8_t next = 0;
    for (uint8_t i = 0; i < 8; ++i) {
      if (held[i]) next |= static_cast<uint8_t>(1u << i);
    }
    pressedEvents = static_cast<uint8_t>(next & ~currentState);
    releasedEvents = static_cast<uint8_t>(currentState & ~next);
    if (pressedEvents != 0 && currentState == 0) pressStart = millis();
    if (releasedEvents != 0 && next == 0) pressFinish = millis();
    currentState = next;
  }

  bool isPressed(uint8_t button) const { return button < 8 && (currentState & (1u << button)) != 0; }
  bool wasPressed(uint8_t button) const { return button < 8 && (pressedEvents & (1u << button)) != 0; }
  bool wasReleased(uint8_t button) const { return button < 8 && (releasedEvents & (1u << button)) != 0; }
  bool wasAnyPressed() const { return pressedEvents != 0; }
  bool wasAnyReleased() const { return releasedEvents != 0; }

  unsigned long getHeldTime() const {
    if (currentState != 0) return millis() - pressStart;
    return pressFinish - pressStart;
  }
  unsigned long getPowerButtonHeldTime() const { return getHeldTime(); }

  bool isPowerButtonPhysicallyPressed() const { return isPressed(BTN_POWER); }
  bool hasTouch() const { return hasTouchDevice; }
  bool hasHomeKey() const { return false; }
  bool wasHomeKeyTapped() const { return false; }
  bool wasHomeKeyLongPressed() const { return false; }
  bool wasHomeKeyPressed() const { return false; }

  bool wasTouchTap(float&, float&) const { return false; }
  bool wasTouchDown(float&, float&) const { return false; }
  bool isTouchTapCandidate(float&, float&, unsigned long&) const { return false; }
  bool wasTouchLongPress(float&, float&) const { return false; }
  void suppressTouchContact() {}
  bool isTouchHeldAt(float&, float&) const { return false; }
  bool wasTouchReleased() const { return false; }
  unsigned long lastTouchHeldMs() const { return 0; }

  bool wasSwipe(float& nxStart, float& nyStart, float& nxEnd, float& nyEnd) const {
    if (!backSwipe) return false;
    nxStart = 0.02f;
    nyStart = 0.5f;
    nxEnd = 0.5f;
    nyEnd = 0.5f;
    return true;
  }

  bool isCapacitivePagePressed(uint8_t) const { return false; }
  bool wasCapacitivePagePressed() const { return false; }
  bool isXteinkDevice() const { return true; }
  bool hasEdgeSideButtons() const { return true; }
  bool hasToggleSwitch() const { return false; }
  bool isToggleSwitchOn() const { return false; }

 private:
  bool held[8]{};
  uint8_t currentState = 0;
  uint8_t pressedEvents = 0;
  uint8_t releasedEvents = 0;
  unsigned long pressStart = 0;
  unsigned long pressFinish = 0;
  bool hasTouchDevice = false;
  bool backSwipe = false;
};

extern HalGPIO gpio;
