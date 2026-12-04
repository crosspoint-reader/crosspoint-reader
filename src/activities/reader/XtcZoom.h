#pragma once

#include <cstdint>

namespace xtczoom {

struct Viewport {
  uint16_t imageWidth = 0;
  uint16_t imageHeight = 0;
  uint16_t viewportWidth = 0;
  uint16_t viewportHeight = 0;
  // Scaled-image coordinate shown at destination (0, 0). Negative when the
  // scaled image is smaller than the viewport on that axis.
  int32_t offsetX = 0;
  int32_t offsetY = 0;
  // Screen coordinate of destination (0, 0). Non-zero when a status bar inset
  // moves the visible viewport.
  int32_t originX = 0;
  int32_t originY = 0;
};

namespace detail {

inline int32_t scaledDimension(uint16_t dimension) { return 2 * static_cast<int32_t>(dimension); }

// Integer division truncates toward zero, so a negative odd difference leaves
// the extra background pixel on the right or bottom.
inline int32_t centeredOffset(uint16_t imageDimension, uint16_t viewportDimension) {
  return (scaledDimension(imageDimension) - static_cast<int32_t>(viewportDimension)) / 2;
}

// A 2x image has exactly four corner windows when an axis is larger than the
// viewport: offset 0 (top/left) and scaled - viewport (bottom/right). When the
// scaled axis fits inside the viewport there is a single centered position.
inline int32_t minOffset(uint16_t imageDimension, uint16_t viewportDimension) {
  const int32_t scaled = scaledDimension(imageDimension);
  if (scaled <= static_cast<int32_t>(viewportDimension)) {
    return centeredOffset(imageDimension, viewportDimension);
  }
  return 0;
}

inline int32_t maxOffset(uint16_t imageDimension, uint16_t viewportDimension) {
  const int32_t scaled = scaledDimension(imageDimension);
  if (scaled <= static_cast<int32_t>(viewportDimension)) {
    return centeredOffset(imageDimension, viewportDimension);
  }
  return scaled - static_cast<int32_t>(viewportDimension);
}

// Crossing a primary-axis edge wraps it and advances the other axis.
inline void advanceCorner(int32_t& primary, int32_t primaryMin, int32_t primaryMax, int32_t& secondary,
                          int32_t secondaryMin, int32_t secondaryMax, bool forward) {
  const int32_t target = forward ? primaryMax : primaryMin;
  if (primary != target) {
    primary = target;
    return;
  }
  primary = forward ? primaryMin : primaryMax;
  secondary = secondary == secondaryMin ? secondaryMax : secondaryMin;
}

}  // namespace detail

inline Viewport center(uint16_t imageWidth, uint16_t imageHeight, uint16_t viewportWidth, uint16_t viewportHeight) {
  Viewport viewport;
  viewport.imageWidth = imageWidth;
  viewport.imageHeight = imageHeight;
  viewport.viewportWidth = viewportWidth;
  viewport.viewportHeight = viewportHeight;
  viewport.offsetX = detail::centeredOffset(imageWidth, viewportWidth);
  viewport.offsetY = detail::centeredOffset(imageHeight, viewportHeight);
  return viewport;
}

// Starts at the top-left corner window (offset 0 on each axis, or the centered
// position when the doubled axis fits inside the viewport).
inline Viewport topLeft(uint16_t imageWidth, uint16_t imageHeight, uint16_t viewportWidth, uint16_t viewportHeight) {
  Viewport viewport;
  viewport.imageWidth = imageWidth;
  viewport.imageHeight = imageHeight;
  viewport.viewportWidth = viewportWidth;
  viewport.viewportHeight = viewportHeight;
  viewport.offsetX = detail::minOffset(imageWidth, viewportWidth);
  viewport.offsetY = detail::minOffset(imageHeight, viewportHeight);
  return viewport;
}

enum class PanDirection { Left, Right, Up, Down };

inline bool pan(Viewport& viewport, PanDirection direction) {
  if (viewport.imageWidth == 0 || viewport.imageHeight == 0 || viewport.viewportWidth == 0 ||
      viewport.viewportHeight == 0) {
    return false;
  }
  const int32_t minX = detail::minOffset(viewport.imageWidth, viewport.viewportWidth);
  const int32_t maxX = detail::maxOffset(viewport.imageWidth, viewport.viewportWidth);
  const int32_t minY = detail::minOffset(viewport.imageHeight, viewport.viewportHeight);
  const int32_t maxY = detail::maxOffset(viewport.imageHeight, viewport.viewportHeight);
  const int32_t oldX = viewport.offsetX;
  const int32_t oldY = viewport.offsetY;
  switch (direction) {
    case PanDirection::Left:
      detail::advanceCorner(viewport.offsetX, minX, maxX, viewport.offsetY, minY, maxY, false);
      break;
    case PanDirection::Right:
      detail::advanceCorner(viewport.offsetX, minX, maxX, viewport.offsetY, minY, maxY, true);
      break;
    case PanDirection::Up:
      detail::advanceCorner(viewport.offsetY, minY, maxY, viewport.offsetX, minX, maxX, false);
      break;
    case PanDirection::Down:
      detail::advanceCorner(viewport.offsetY, minY, maxY, viewport.offsetX, minX, maxX, true);
      break;
  }
  return viewport.offsetX != oldX || viewport.offsetY != oldY;
}

// Returns the packed source pixel for a destination pixel, or false for the
// background outside the scaled image or outside the viewport.
inline bool mapPixel(const Viewport& viewport, int32_t destX, int32_t destY, uint16_t& sourceX, uint16_t& sourceY) {
  if (destX < 0 || destY < 0 || destX >= static_cast<int32_t>(viewport.viewportWidth) ||
      destY >= static_cast<int32_t>(viewport.viewportHeight)) {
    return false;
  }
  if (viewport.imageWidth == 0 || viewport.imageHeight == 0) {
    return false;
  }

  const int32_t scaledWidth = detail::scaledDimension(viewport.imageWidth);
  const int32_t scaledHeight = detail::scaledDimension(viewport.imageHeight);
  const int32_t scaledX = viewport.offsetX + destX;
  const int32_t scaledY = viewport.offsetY + destY;
  if (scaledX < 0 || scaledY < 0 || scaledX >= scaledWidth || scaledY >= scaledHeight) {
    return false;
  }

  sourceX = static_cast<uint16_t>(scaledX / 2);
  sourceY = static_cast<uint16_t>(scaledY / 2);
  return true;
}

enum class Action { None, EnterZoom, ExitZoom, PanLeft, PanRight, PanUp, PanDown };

// Maps a pan action to its direction; returns false for non-pan actions.
inline bool panDirectionFor(Action action, PanDirection& direction) {
  switch (action) {
    case Action::PanLeft:
      direction = PanDirection::Left;
      return true;
    case Action::PanRight:
      direction = PanDirection::Right;
      return true;
    case Action::PanUp:
      direction = PanDirection::Up;
      return true;
    case Action::PanDown:
      direction = PanDirection::Down;
      return true;
    default:
      return false;
  }
}

enum class Button { Back, Confirm, FrontLeft, FrontRight };

struct ButtonEvent {
  Button button = Button::Back;
  bool pressed = false;
  bool released = false;
  bool longPress = false;
  unsigned long heldMs = 0;
};

struct Decision {
  Action action = Action::None;
  bool consumed = false;
  bool viewportChanged = false;
};

struct ViewState {
  bool active = false;
  Viewport viewport;
};

inline void reset(ViewState& state) {
  state.active = false;
  state.viewport = Viewport{};
}

// Updates the current page geometry. An active zoom restarts at the top-left
// corner; otherwise the dimensions are retained for the next entry.
inline void setPage(ViewState& state, uint16_t imageWidth, uint16_t imageHeight, uint16_t viewportWidth,
                    uint16_t viewportHeight) {
  state.viewport = topLeft(imageWidth, imageHeight, viewportWidth, viewportHeight);
}

namespace detail {

inline bool longGesture(const ButtonEvent& event, unsigned long longPressMs) {
  return event.longPress || (event.released && event.heldMs >= longPressMs);
}

}  // namespace detail

// Classifies only ownership and the intended action. It receives whether zoom
// is active rather than the viewport, so it cannot read or mutate page state.
// viewportChanged always stays false here; handleButton sets it from the actual
// mutation.
inline Decision classifyButton(bool active, const ButtonEvent& event, unsigned long longPressMs) {
  Decision decision;
  const bool isLong = detail::longGesture(event, longPressMs);

  switch (event.button) {
    case Button::Back:
      if (!active) {
        return decision;  // Shared Back navigation owns normal-mode Back.
      }
      if (isLong) {
        decision.action = Action::ExitZoom;
        decision.consumed = true;
        return decision;
      }
      if (event.released) {
        decision.action = Action::PanLeft;
        decision.consumed = true;
      }
      return decision;

    case Button::Confirm:
      if (isLong) {
        decision.action = active ? Action::ExitZoom : Action::EnterZoom;
        decision.consumed = true;
        return decision;
      }
      if (!active) {
        return decision;  // Shared chapter selection owns normal-mode Confirm.
      }
      if (event.released) {
        decision.action = Action::PanRight;
        decision.consumed = true;
      }
      return decision;

    case Button::FrontLeft:
    case Button::FrontRight:
      if (!active) {
        return decision;  // Shared page turn owns normal-mode front buttons.
      }
      // Consume the press as well as the release: default front page turns fire
      // on press and must not leak into page navigation while zoomed.
      decision.consumed = true;
      if (event.released) {
        decision.action = event.button == Button::FrontLeft ? Action::PanUp : Action::PanDown;
      }
      return decision;
  }

  return decision;
}

// Applies a classified decision exactly once. This is the only path that
// mutates the view state for a button event.
inline Decision handleButton(ViewState& state, const ButtonEvent& event, unsigned long longPressMs) {
  Decision decision = classifyButton(state.active, event, longPressMs);
  if (!decision.consumed) {
    return decision;
  }

  switch (decision.action) {
    case Action::EnterZoom: {
      state.active = true;
      const int32_t originX = state.viewport.originX;
      const int32_t originY = state.viewport.originY;
      state.viewport = topLeft(state.viewport.imageWidth, state.viewport.imageHeight, state.viewport.viewportWidth,
                               state.viewport.viewportHeight);
      state.viewport.originX = originX;
      state.viewport.originY = originY;
      decision.viewportChanged = true;
      break;
    }

    case Action::ExitZoom:
      state.active = false;
      decision.viewportChanged = true;
      break;

    case Action::PanLeft:
    case Action::PanRight:
    case Action::PanUp:
    case Action::PanDown: {
      PanDirection direction = PanDirection::Left;
      if (panDirectionFor(decision.action, direction)) {
        decision.viewportChanged = pan(state.viewport, direction);
      }
      break;
    }

    case Action::None:
      break;
  }

  return decision;
}

}  // namespace xtczoom
