#pragma once

#include <cstdint>

namespace xtczoom {

struct Viewport {
  uint16_t imageWidth = 0;
  uint16_t imageHeight = 0;
  uint16_t viewportWidth = 0;
  uint16_t viewportHeight = 0;
  uint32_t scaleNumerator = 2;
  uint32_t scaleDenominator = 1;
  uint32_t scaledWidth = 0;
  uint32_t scaledHeight = 0;
  // Scaled-image coordinate shown at destination (0, 0). Negative when the
  // scaled image is smaller than the viewport on that axis.
  int64_t offsetX = 0;
  int64_t offsetY = 0;
  // Screen coordinate of destination (0, 0). Non-zero when a status bar inset
  // moves the visible viewport.
  int32_t originX = 0;
  int32_t originY = 0;
};

namespace detail {

inline int32_t scaledDimension(uint16_t dimension) { return 2 * static_cast<int32_t>(dimension); }

inline uint32_t scaledDimension(const Viewport& viewport, uint16_t dimension) {
  if (viewport.scaleNumerator == 0 || viewport.scaleDenominator == 0) {
    return 0;
  }
  const uint64_t scaled = static_cast<uint64_t>(dimension) * viewport.scaleNumerator;
  return static_cast<uint32_t>((scaled + viewport.scaleDenominator - 1) / viewport.scaleDenominator);
}

inline void cacheScaledDimensions(Viewport& viewport) {
  viewport.scaledWidth = scaledDimension(viewport, viewport.imageWidth);
  viewport.scaledHeight = scaledDimension(viewport, viewport.imageHeight);
}

// Integer division truncates toward zero, so a negative odd difference leaves
// the extra background pixel on the right or bottom.
inline int32_t centeredOffset(uint16_t imageDimension, uint16_t viewportDimension) {
  return (scaledDimension(imageDimension) - static_cast<int32_t>(viewportDimension)) / 2;
}

// Start at the top/left edge, or center an axis that fits in the viewport.
inline int64_t minOffset(uint16_t imageDimension, uint16_t viewportDimension) {
  const int32_t scaled = scaledDimension(imageDimension);
  if (scaled <= static_cast<int32_t>(viewportDimension)) {
    return centeredOffset(imageDimension, viewportDimension);
  }
  return 0;
}

inline int64_t scaledMinOffset(uint32_t scaled, uint16_t viewport) {
  return scaled <= viewport ? (static_cast<int64_t>(scaled) - viewport) / 2 : 0;
}

inline int64_t scaledMaxOffset(uint32_t scaled, uint16_t viewport) {
  return scaled <= viewport ? scaledMinOffset(scaled, viewport) : static_cast<int64_t>(scaled) - viewport;
}

inline uint16_t halfStep(uint16_t viewport) { return static_cast<uint16_t>((static_cast<uint32_t>(viewport) + 1) / 2); }

inline bool advanceAxis(int64_t& position, int64_t min, int64_t max, uint16_t step, bool forward) {
  if (forward) {
    if (position >= max) {
      position = min;
      return true;
    }
    const int64_t next = position + step;
    position = next >= max ? max : next;
    return false;
  }
  if (position <= min) {
    position = max;
    return true;
  }
  position = min + ((position - min - 1) / step) * step;
  return false;
}

// Crossing a primary-axis edge wraps it and advances the other axis.
inline void advanceWindow(int64_t& primary, int64_t primaryMin, int64_t primaryMax, uint16_t primaryStep,
                          int64_t& secondary, int64_t secondaryMin, int64_t secondaryMax, uint16_t secondaryStep,
                          bool forward) {
  if (advanceAxis(primary, primaryMin, primaryMax, primaryStep, forward)) {
    advanceAxis(secondary, secondaryMin, secondaryMax, secondaryStep, forward);
  }
}

}  // namespace detail

inline Viewport center(uint16_t imageWidth, uint16_t imageHeight, uint16_t viewportWidth, uint16_t viewportHeight) {
  Viewport viewport;
  viewport.imageWidth = imageWidth;
  viewport.imageHeight = imageHeight;
  viewport.viewportWidth = viewportWidth;
  viewport.viewportHeight = viewportHeight;
  detail::cacheScaledDimensions(viewport);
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
  detail::cacheScaledDimensions(viewport);
  viewport.offsetX = detail::minOffset(imageWidth, viewportWidth);
  viewport.offsetY = detail::minOffset(imageHeight, viewportHeight);
  return viewport;
}

inline Viewport fitWidth(uint16_t imageWidth, uint16_t imageHeight, uint16_t viewportWidth, uint16_t viewportHeight) {
  Viewport viewport;
  viewport.imageWidth = imageWidth;
  viewport.imageHeight = imageHeight;
  viewport.viewportWidth = viewportWidth;
  viewport.viewportHeight = viewportHeight;
  viewport.scaleNumerator = viewportWidth;
  viewport.scaleDenominator = imageWidth;
  if (imageWidth == 0 || imageHeight == 0 || viewportWidth == 0 || viewportHeight == 0) {
    viewport.scaleNumerator = 0;
    viewport.scaleDenominator = 0;
    return viewport;
  }
  detail::cacheScaledDimensions(viewport);
  const int64_t scaledWidth = viewport.scaledWidth;
  const int64_t scaledHeight = viewport.scaledHeight;
  viewport.offsetX = (scaledWidth - static_cast<int32_t>(viewportWidth)) / 2;
  viewport.offsetY = scaledHeight <= viewportHeight ? (scaledHeight - viewportHeight) / 2 : 0;
  return viewport;
}

inline Viewport fitNormalWidth(uint16_t imageWidth, uint16_t imageHeight, uint16_t viewportWidth,
                               uint16_t viewportHeight) {
  Viewport viewport = fitWidth(imageWidth, imageHeight, viewportWidth, viewportHeight);
  constexpr uint32_t MAX_SMALL_OVERFLOW = 10;
  if (viewportHeight == 0 || imageHeight == 0 || viewport.scaledHeight <= viewportHeight ||
      viewport.scaledHeight - viewportHeight > MAX_SMALL_OVERFLOW) {
    return viewport;
  }
  viewport.scaleNumerator = viewportHeight;
  viewport.scaleDenominator = imageHeight;
  detail::cacheScaledDimensions(viewport);
  viewport.offsetX = (static_cast<int64_t>(viewport.scaledWidth) - viewportWidth) / 2;
  viewport.offsetY = 0;
  return viewport;
}

inline Viewport zoomFittedPage(uint16_t imageWidth, uint16_t imageHeight, uint16_t viewportWidth,
                               uint16_t viewportHeight) {
  if (imageWidth <= viewportWidth) {
    return topLeft(imageWidth, imageHeight, viewportWidth, viewportHeight);
  }
  Viewport viewport = fitNormalWidth(imageWidth, imageHeight, viewportWidth, viewportHeight);
  viewport.scaleNumerator *= 2;
  detail::cacheScaledDimensions(viewport);
  viewport.offsetX = detail::scaledMinOffset(viewport.scaledWidth, viewportWidth);
  viewport.offsetY = detail::scaledMinOffset(viewport.scaledHeight, viewportHeight);
  return viewport;
}

enum class PanDirection { Left, Right, Up, Down };

inline bool pan(Viewport& viewport, PanDirection direction) {
  if (viewport.imageWidth == 0 || viewport.imageHeight == 0 || viewport.viewportWidth == 0 ||
      viewport.viewportHeight == 0) {
    return false;
  }
  const int64_t minX = detail::scaledMinOffset(viewport.scaledWidth, viewport.viewportWidth);
  const int64_t maxX = detail::scaledMaxOffset(viewport.scaledWidth, viewport.viewportWidth);
  const int64_t minY = detail::scaledMinOffset(viewport.scaledHeight, viewport.viewportHeight);
  const int64_t maxY = detail::scaledMaxOffset(viewport.scaledHeight, viewport.viewportHeight);
  const uint16_t stepX = detail::halfStep(viewport.viewportWidth);
  const uint16_t stepY = detail::halfStep(viewport.viewportHeight);
  const int64_t oldX = viewport.offsetX;
  const int64_t oldY = viewport.offsetY;
  switch (direction) {
    case PanDirection::Left:
      detail::advanceWindow(viewport.offsetX, minX, maxX, stepX, viewport.offsetY, minY, maxY, stepY, false);
      break;
    case PanDirection::Right:
      detail::advanceWindow(viewport.offsetX, minX, maxX, stepX, viewport.offsetY, minY, maxY, stepY, true);
      break;
    case PanDirection::Up:
      detail::advanceWindow(viewport.offsetY, minY, maxY, stepY, viewport.offsetX, minX, maxX, stepX, false);
      break;
    case PanDirection::Down:
      detail::advanceWindow(viewport.offsetY, minY, maxY, stepY, viewport.offsetX, minX, maxX, stepX, true);
      break;
  }
  return viewport.offsetX != oldX || viewport.offsetY != oldY;
}

enum class PanResult { Unchanged, Moved, PreviousPage, NextPage };

inline PanResult panRotated(Viewport& viewport, bool forward) {
  if (viewport.imageWidth == 0 || viewport.imageHeight == 0 || viewport.viewportWidth == 0 ||
      viewport.viewportHeight == 0 || viewport.scaleNumerator == 0 || viewport.scaleDenominator == 0) {
    return PanResult::Unchanged;
  }
  const int64_t scaledHeight = viewport.scaledHeight;
  const int64_t minOffset = scaledHeight <= static_cast<int64_t>(viewport.viewportHeight)
                                ? (scaledHeight - static_cast<int64_t>(viewport.viewportHeight)) / 2
                                : 0;
  const int64_t maxOffset = scaledHeight <= static_cast<int64_t>(viewport.viewportHeight)
                                ? minOffset
                                : scaledHeight - static_cast<int64_t>(viewport.viewportHeight);
  if (forward) {
    if (viewport.offsetY >= maxOffset) {
      return PanResult::NextPage;
    }
    detail::advanceAxis(viewport.offsetY, minOffset, maxOffset, detail::halfStep(viewport.viewportHeight), true);
    return PanResult::Moved;
  }
  if (viewport.offsetY <= minOffset) {
    return PanResult::PreviousPage;
  }
  detail::advanceAxis(viewport.offsetY, minOffset, maxOffset, detail::halfStep(viewport.viewportHeight), false);
  return PanResult::Moved;
}

// Returns the packed source pixel for a destination pixel, or false for the
// background outside the scaled image or outside the viewport.
inline bool mapPixel(const Viewport& viewport, int32_t destX, int32_t destY, uint16_t& sourceX, uint16_t& sourceY) {
  if (destX < 0 || destY < 0 || destX >= static_cast<int32_t>(viewport.viewportWidth) ||
      destY >= static_cast<int32_t>(viewport.viewportHeight)) {
    return false;
  }
  if (viewport.imageWidth == 0 || viewport.imageHeight == 0 || viewport.scaleNumerator == 0 ||
      viewport.scaleDenominator == 0) {
    return false;
  }

  if (viewport.scaledWidth == 0 || viewport.scaledHeight == 0) {
    return false;
  }

  if (viewport.scaleNumerator == 2 && viewport.scaleDenominator == 1) {
    const int32_t scaledX = static_cast<int32_t>(viewport.offsetX) + destX;
    const int32_t scaledY = static_cast<int32_t>(viewport.offsetY) + destY;
    if (scaledX < 0 || scaledY < 0 || scaledX >= static_cast<int32_t>(viewport.scaledWidth) ||
        scaledY >= static_cast<int32_t>(viewport.scaledHeight)) {
      return false;
    }
    sourceX = static_cast<uint16_t>(scaledX / 2);
    sourceY = static_cast<uint16_t>(scaledY / 2);
    return true;
  }

  const int64_t scaledWidth = viewport.scaledWidth;
  const int64_t scaledHeight = viewport.scaledHeight;
  const int64_t scaledX = viewport.offsetX + destX;
  const int64_t scaledY = viewport.offsetY + destY;
  if (scaledX < 0 || scaledY < 0 || scaledX >= scaledWidth || scaledY >= scaledHeight) {
    return false;
  }

  sourceX = static_cast<uint16_t>(static_cast<uint64_t>(scaledX) * viewport.scaleDenominator / viewport.scaleNumerator);
  sourceY = static_cast<uint16_t>(static_cast<uint64_t>(scaledY) * viewport.scaleDenominator / viewport.scaleNumerator);
  return true;
}

enum class Mode { Normal, Zoom, Rotation };
enum class Rotation { Clockwise, CounterClockwise };
enum class Action { None, EnterZoom, EnterRotation, ExitMode, ToggleRotation, PanLeft, PanRight, PanUp, PanDown };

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
    case Action::None:
    case Action::EnterZoom:
    case Action::EnterRotation:
    case Action::ExitMode:
    case Action::ToggleRotation:
      return false;
  }
  return false;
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
  PanResult panResult = PanResult::Unchanged;
};

struct ViewState {
  Mode mode = Mode::Normal;
  Rotation rotation = Rotation::CounterClockwise;
  Viewport viewport;
};

inline void reset(ViewState& state) {
  state.mode = Mode::Normal;
  state.rotation = Rotation::CounterClockwise;
  state.viewport = Viewport{};
}

// Updates the current page geometry. Zoom restarts at the top-left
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

// Classifies ownership and intended action without reading or mutating viewport state.
// viewportChanged always stays false here; handleButton sets it from the actual
// mutation.
inline Decision classifyButton(Mode mode, const ButtonEvent& event, unsigned long longPressMs,
                               Mode entryMode = Mode::Zoom) {
  Decision decision;
  const bool isLong = detail::longGesture(event, longPressMs);

  switch (event.button) {
    case Button::Back:
      switch (mode) {
        case Mode::Normal:
          return decision;
        case Mode::Zoom:
          if (isLong) {
            decision.action = Action::ExitMode;
          } else if (event.released) {
            decision.action = Action::PanLeft;
          }
          break;
        case Mode::Rotation:
          if (isLong) {
            decision.action = Action::ExitMode;
          } else if (event.released) {
            decision.action = Action::ToggleRotation;
          }
          break;
      }
      if (decision.action != Action::None) {
        decision.consumed = true;
      }
      return decision;

    case Button::Confirm:
      if (isLong) {
        switch (mode) {
          case Mode::Normal:
            decision.action = entryMode == Mode::Rotation ? Action::EnterRotation : Action::EnterZoom;
            break;
          case Mode::Zoom:
          case Mode::Rotation:
            decision.action = Action::ExitMode;
            break;
        }
        decision.consumed = true;
        return decision;
      }
      switch (mode) {
        case Mode::Normal:
          return decision;
        case Mode::Zoom:
          if (event.released) {
            decision.action = Action::PanRight;
          }
          break;
        case Mode::Rotation:
          if (event.released) {
            decision.action = Action::ToggleRotation;
          }
          break;
      }
      if (decision.action != Action::None) {
        decision.consumed = true;
      }
      return decision;

    case Button::FrontLeft:
    case Button::FrontRight:
      switch (mode) {
        case Mode::Normal:
          return decision;
        case Mode::Zoom:
        case Mode::Rotation:
          break;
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
inline Decision handleButton(ViewState& state, const ButtonEvent& event, unsigned long longPressMs,
                             Mode entryMode = Mode::Zoom) {
  Decision decision = classifyButton(state.mode, event, longPressMs, entryMode);
  if (!decision.consumed) {
    return decision;
  }

  const auto enterMode = [&](Mode mode) {
    state.mode = mode;
    state.rotation = Rotation::CounterClockwise;
    switch (mode) {
      case Mode::Normal:
      case Mode::Rotation:
        break;
      case Mode::Zoom: {
        const int32_t originX = state.viewport.originX;
        const int32_t originY = state.viewport.originY;
        state.viewport = topLeft(state.viewport.imageWidth, state.viewport.imageHeight, state.viewport.viewportWidth,
                                 state.viewport.viewportHeight);
        state.viewport.originX = originX;
        state.viewport.originY = originY;
        break;
      }
    }
    decision.viewportChanged = true;
  };

  switch (decision.action) {
    case Action::EnterZoom:
      enterMode(Mode::Zoom);
      break;

    case Action::EnterRotation:
      enterMode(Mode::Rotation);
      break;

    case Action::ExitMode:
      state.mode = Mode::Normal;
      decision.viewportChanged = true;
      break;

    case Action::ToggleRotation:
      state.rotation = state.rotation == Rotation::Clockwise ? Rotation::CounterClockwise : Rotation::Clockwise;
      {
        const int64_t scaledHeight = detail::scaledDimension(state.viewport, state.viewport.imageHeight);
        state.viewport.offsetY = scaledHeight <= state.viewport.viewportHeight
                                     ? (scaledHeight - static_cast<int64_t>(state.viewport.viewportHeight)) / 2
                                     : 0;
      }
      decision.viewportChanged = true;
      break;

    case Action::PanLeft:
    case Action::PanRight:
    case Action::PanUp:
    case Action::PanDown: {
      switch (state.mode) {
        case Mode::Normal:
          break;
        case Mode::Zoom: {
          PanDirection direction = PanDirection::Left;
          if (panDirectionFor(decision.action, direction)) {
            decision.viewportChanged = pan(state.viewport, direction);
            decision.panResult = decision.viewportChanged ? PanResult::Moved : PanResult::Unchanged;
          }
          break;
        }
        case Mode::Rotation:
          switch (decision.action) {
            case Action::PanUp:
              decision.panResult = panRotated(state.viewport, false);
              break;
            case Action::PanDown:
              decision.panResult = panRotated(state.viewport, true);
              break;
            case Action::PanLeft:
            case Action::PanRight:
            case Action::None:
            case Action::EnterZoom:
            case Action::EnterRotation:
            case Action::ExitMode:
            case Action::ToggleRotation:
              break;
          }
          decision.viewportChanged = decision.panResult == PanResult::Moved;
          break;
      }
      break;
    }

    case Action::None:
      break;
  }

  return decision;
}

}  // namespace xtczoom
