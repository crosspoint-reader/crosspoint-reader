#pragma once

#include <BoardConfig.h>

#include <cstdint>

constexpr uint8_t scaledFontPointSize(const int base) {
  return static_cast<uint8_t>(base * BoardConfig::DEFAULT_DEVICE.uiScale + 0.5f);
}

// Keep small vector sizes available on every board.
inline constexpr uint8_t MIN_VECTOR_READER_POINT_SIZE = 8;
inline constexpr uint8_t MAX_VECTOR_READER_POINT_SIZE = scaledFontPointSize(22);
