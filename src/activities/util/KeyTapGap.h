#pragma once

#include <FreeInkUI.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>

// The keyboard draws a gap between its keys, but a tap in that gap should still
// type. Moves a point within one gap of a key onto the nearest key, so the keys'
// targets meet in the middle of the gap. A point on a key, or farther than one
// gap from every key, is left alone. `keys` holds enabled keys only.
inline void snapTapToKey(const freeink::ui::Interaction* keys, const size_t count, const int gap, int& x, int& y) {
  int bestDistance = gap * 2 + 1;
  int bestX = x;
  int bestY = y;
  for (size_t i = 0; i < count; ++i) {
    const freeink::ui::Rect& rect = keys[i].rect;
    if (rect.empty()) continue;
    const int nearX = std::clamp<int>(x, rect.x, rect.right() - 1);
    const int nearY = std::clamp<int>(y, rect.y, rect.bottom() - 1);
    const int dx = std::max(x - nearX, nearX - x);
    const int dy = std::max(y - nearY, nearY - y);
    if (dx > gap || dy > gap || dx + dy >= bestDistance) continue;
    bestDistance = dx + dy;
    bestX = nearX;
    bestY = nearY;
  }
  x = bestX;
  y = bestY;
}
