#pragma once

#include <cstdint>

// Host clock for the production MappedInputManager.cpp translation unit.
inline unsigned long gMillis = 0;

inline unsigned long millis() { return gMillis; }
