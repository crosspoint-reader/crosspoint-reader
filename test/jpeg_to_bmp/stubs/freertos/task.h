#pragma once

#include <Arduino.h>

inline void vTaskDelay(unsigned) { ++JpegTestClock::vTaskDelayCalls; }
