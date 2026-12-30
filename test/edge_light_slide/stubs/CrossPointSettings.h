#pragma once

#include <cstdint>

struct CrossPointSettings {
  uint8_t frontlightBrightness = 50;
  uint8_t frontlightWarmth = 50;
  uint8_t frontlightOn = 1;
  int saves = 0;
  void saveToFile() { ++saves; }
};

inline CrossPointSettings SETTINGS;
