#pragma once

#include <cstdint>

namespace freeink {
namespace ui {

enum class ScreenEdge : uint8_t { Left, Right, Top, Bottom };
enum class SwipeDir { None, Left, Right, Up, Down };

inline SwipeDir swipeDirection(int, int, int, int) { return SwipeDir::None; }

inline bool edgeSwipe(ScreenEdge, int, int, int, int, int, int) { return true; }

}  // namespace ui
}  // namespace freeink
