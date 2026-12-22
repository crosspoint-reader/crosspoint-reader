#pragma once

#include <cstdint>

// The on/off state is separate from the level, as in the real HAL.
struct HalFrontlight {
  bool lit = true;
  bool colorTemperature = true;
  uint8_t level = 50;
  uint8_t warmthLevel = 50;

  bool isOn() const { return lit; }
  void setOn(const bool on) { lit = on; }
  bool hasColorTemperature() const { return colorTemperature; }
  uint8_t brightness() const { return level; }
  void setBrightness(const uint8_t value) { level = value; }
  uint8_t warmth() const { return warmthLevel; }
  void setWarmth(const uint8_t value) { warmthLevel = value; }
};

inline HalFrontlight Frontlight;
