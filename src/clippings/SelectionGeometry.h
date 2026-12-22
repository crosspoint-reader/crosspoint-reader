#pragma once

#include <algorithm>
#include <cstdlib>
#include <utility>

#include "components/themes/BaseTheme.h"

namespace selectionGeometry {
// Consume press edges only: display refresh can outlast the input's held-state snapshot.
inline int horizontalIndex(const int selected, const int count, const bool leftPressed, const bool rightPressed,
                           const bool readingOrderRtl = false) {
  if (count <= 0) return -1;
  const int direction = static_cast<int>(rightPressed) - static_cast<int>(leftPressed);
  return std::clamp(selected + (readingOrderRtl ? -direction : direction), 0, count - 1);
}

inline int keepVisible(const int position, const int extent, const int start, const int size) {
  return position < start ? start - position : std::min(0, start + size - position - extent);
}

inline bool atBottomEdge(const Rect safe, const int lineHeight, const int x, const int y) {
  return x >= safe.x && x < safe.x + safe.width && y >= safe.y + safe.height - lineHeight;
}

inline bool nearerWord(const Rect candidate, const Rect current, const int x, const int y) {
  const auto distance = [x, y](const Rect word) {
    return std::pair{std::abs(word.y + word.height / 2 - y), std::max({word.x - x, 0, x - (word.x + word.width)})};
  };
  return distance(candidate) < distance(current);
}

inline Rect actions(const Rect safe, const int textTop, const int height, const int gap, const int preferredWidth = 0,
                    const int anchorX = 0, const int textBottom = 0, const int wordHeight = 0, const int handleSize = 0,
                    const int firstWordY = -1) {
  const int width = preferredWidth > 0 ? std::min(safe.width, preferredWidth) : safe.width;
  int popupY = textTop - height - gap;
  if (popupY < safe.y) {
    if (textBottom > 0) {
      const int startY = firstWordY >= 0 ? firstWordY : textTop;
      popupY = startY + wordHeight + handleSize + gap;
      const int below = textBottom + handleSize + gap;
      if (popupY + height + gap > textBottom - wordHeight && below + height <= safe.y + safe.height) {
        popupY = below;
      }
      popupY = std::min(popupY, safe.y + safe.height - height);
    } else {
      popupY = safe.y;
    }
  }
  popupY = std::max(safe.y, popupY);
  return Rect{std::clamp(anchorX, safe.x, safe.x + safe.width - width), popupY, width, height};
}

inline Rect button(const Rect actions, const int index, const int padding, const int count = 3) {
  const int width = (actions.width - padding * (count + 1)) / count;
  return Rect{actions.x + padding + index * (width + padding), actions.y + padding, width,
              actions.height - padding * 2};
}

inline bool contains(const Rect rect, const int x, const int y) {
  return x >= rect.x && x < rect.x + rect.width && y >= rect.y && y < rect.y + rect.height;
}

enum class HandleHit { Miss, Eligible, Start, End };

inline HandleHit handleHit(const Rect start, const Rect end, const int downX, const int downY, const int x,
                           const int y) {
  constexpr int HIT_PADDING = 10;    // Extra pixels per side for an immediate grab.
  constexpr int NEARBY_RADIUS = 30;  // Maximum distance in pixels from the padded target to start a slide-in grab.
  const auto target = [](const Rect handle) {
    if (handle.width <= 0 || handle.height <= 0) return Rect{};
    return Rect{handle.x - HIT_PADDING, handle.y - HIT_PADDING, handle.width + 2 * HIT_PADDING,
                handle.height + 2 * HIT_PADDING};
  };
  const auto pressedNearby = [downX, downY](const Rect rect) {
    if (rect.width == 0) return false;
    const int dx = downX - std::clamp(downX, rect.x, rect.x + rect.width - 1);
    const int dy = downY - std::clamp(downY, rect.y, rect.y + rect.height - 1);
    return dx * dx + dy * dy <= NEARBY_RADIUS * NEARBY_RADIUS;
  };
  const Rect startTarget = target(start);
  const Rect endTarget = target(end);
  const bool nearStart = pressedNearby(startTarget);
  const bool nearEnd = pressedNearby(endTarget);
  if (!nearStart && !nearEnd) return HandleHit::Miss;
  const bool onStart = nearStart && contains(startTarget, x, y);
  const bool onEnd = nearEnd && contains(endTarget, x, y);
  if (!onStart && !onEnd) return HandleHit::Eligible;
  if (!onStart) return HandleHit::End;
  if (!onEnd) return HandleHit::Start;

  const auto distanceSquared = [x, y](const Rect handle) {
    const int dx = handle.x + handle.width / 2 - x;
    const int dy = handle.y + handle.height / 2 - y;
    return dx * dx + dy * dy;
  };
  return distanceSquared(start) <= distanceSquared(end) ? HandleHit::Start : HandleHit::End;
}

inline int actionAt(const Rect actions, const int padding, const int x, const int y, const int count = 3) {
  for (int i = 0; i < count; ++i) {
    if (contains(button(actions, i, padding, count), x, y)) return i;
  }
  return -1;
}
}  // namespace selectionGeometry
