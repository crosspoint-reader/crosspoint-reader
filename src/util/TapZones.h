#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <utility>

// Configurable 3x3 reader tap grid. Cells are row-major (top-left first).
// Action ids are persisted: append new actions, never renumber.
namespace tap_zones {

enum class Action : uint8_t {
  None = 0,
  Prev = 1,
  Menu = 2,
  Next = 3,
  Back = 4,
  FullRefresh = 5,
  Bookmarks = 6,
  FontSettings = 7,
  ToggleBookmark = 8,
  Count
};

constexpr int COLUMNS = 3;
constexpr int CELL_COUNT = COLUMNS * COLUMNS;

// Matches the built-in tap layout: left column previous, center cell menu,
// everything else next.
using Grid = std::array<uint8_t, CELL_COUNT>;

inline constexpr Grid DEFAULTS = {
    static_cast<uint8_t>(Action::Prev), static_cast<uint8_t>(Action::Next), static_cast<uint8_t>(Action::Next),
    static_cast<uint8_t>(Action::Prev), static_cast<uint8_t>(Action::Menu), static_cast<uint8_t>(Action::Next),
    static_cast<uint8_t>(Action::Prev), static_cast<uint8_t>(Action::Next), static_cast<uint8_t>(Action::Next)};

inline bool isValidAction(const uint8_t value) { return value < static_cast<uint8_t>(Action::Count); }

// Every cell is a known action and at least one cell opens the menu, so the
// user can never lock themselves out of the reader menu.
inline bool isValid(const uint8_t* cells) {
  bool hasMenu = false;
  for (int i = 0; i < CELL_COUNT; i++) {
    if (!isValidAction(cells[i])) return false;
    hasMenu = hasMenu || cells[i] == static_cast<uint8_t>(Action::Menu);
  }
  return hasMenu;
}

inline bool isDefault(const uint8_t* cells) { return std::equal(cells, cells + CELL_COUNT, DEFAULTS.begin()); }

inline void reset(uint8_t* cells) { std::copy(DEFAULTS.begin(), DEFAULTS.end(), cells); }

// Sets one cell unless that would leave the grid invalid.
inline bool set(uint8_t* cells, const int index, const Action action) {
  if (index < 0 || index >= CELL_COUNT || action >= Action::Count) return false;
  uint8_t next[CELL_COUNT];
  std::copy(cells, cells + CELL_COUNT, next);
  next[index] = static_cast<uint8_t>(action);
  if (!isValid(next)) return false;
  cells[index] = next[index];
  return true;
}

// Swaps the left and right columns in place.
inline void mirror(uint8_t* cells) {
  for (int row = 0; row < COLUMNS; row++) std::swap(cells[row * COLUMNS], cells[row * COLUMNS + COLUMNS - 1]);
}

// Grid cell index for a tap at (x, y) on a w x h page. Out-of-range points
// clamp. Mirrored reads the grid with left and right swapped (RTL books).
inline int hit(const int x, const int y, const int w, const int h, const bool mirrored = false) {
  if (w <= 0 || h <= 0) return 0;
  int col = std::clamp(x * COLUMNS / w, 0, COLUMNS - 1);
  if (mirrored) col = COLUMNS - 1 - col;
  const int row = std::clamp(y * COLUMNS / h, 0, COLUMNS - 1);
  return row * COLUMNS + col;
}

}  // namespace tap_zones
