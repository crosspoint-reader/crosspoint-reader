#pragma once

#include <algorithm>
#include <cstdlib>

// Level arithmetic for the edge light slide (EdgeLightSlide). No hardware
// access, so the host tests cover it.
namespace edge_light_level {

// Width of the left and right screen-edge bands a slide must stay inside.
inline int bandWidth(const int screenWidth) { return std::max(32, screenWidth * 8 / 100); }

// Shortest vertical travel that counts as a slide.
inline int minimumTravel(const int screenHeight) { return std::max(60, screenHeight * 6 / 100); }

// The shortest slide changes the level by one; a slide over 60% of the height covers the whole range.
inline int levelChange(const int travel, const int screenHeight) {
  const int minimum = minimumTravel(screenHeight);
  if (travel < minimum) return 0;
  const int maximum = std::max(minimum + 1, screenHeight * 60 / 100);
  return 1 + (std::min(travel, maximum) - minimum) * 99 / (maximum - minimum);
}

// Level a slide asks for, 0-100. dy is the finger's vertical movement since
// the touch began; up (negative) raises the level.
inline int target(const int initialLevel, const int dy, const int screenHeight) {
  const int change = levelChange(std::abs(dy), screenHeight);
  return std::clamp(initialLevel + (dy < 0 ? change : -change), 0, 100);
}

// Brightness a slide asks for. Brightness runs 1-100 with a separate on/off
// state: 0 means "switch the light off". A slide that may not switch the
// light stops at the lowest level instead.
inline int brightnessTarget(const int initialLevel, const int dy, const int screenHeight, const bool canSwitch) {
  const int level = target(initialLevel, dy, screenHeight);
  return canSwitch ? level : std::max(1, level);
}

}  // namespace edge_light_level
