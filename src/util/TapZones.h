#pragma once

#include <algorithm>
#include <array>
#include <cstdint>

// Configurable 3x3 reader tap grid, the only source of reader tap behavior.
// Cells are row-major (top-left first). Action ids are persisted and double as
// the option order in the tap-zone popup (see TapZonesSettingsActivity), so
// keep both in sync; changing an id changes saved settings.
namespace tap_zones {

enum class Action : uint8_t {
  None = 0,
  Prev = 1,
  Next = 2,
  Menu = 3,
  FontSettings = 4,
  ToggleBookmark = 5,
  Bookmarks = 6,
  FullRefresh = 7,
  Back = 8,
  Count
};

constexpr int COLUMNS = 3;
constexpr int CELL_COUNT = COLUMNS * COLUMNS;

constexpr int CENTER = CELL_COUNT / 2;

using Grid = std::array<uint8_t, CELL_COUNT>;

// Only the center cell does anything: it opens the menu. Pages turn by swipe.
inline constexpr Grid DEFAULTS = [] {
  Grid cells{};
  cells[CENTER] = static_cast<uint8_t>(Action::Menu);
  return cells;
}();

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

// Grid equivalent to the old page-turn tap settings. Two tap-enabled
// directions split the page at the thirds (left column previous); one gave
// that direction the whole page. Inverted Tap swapped the two sides. The
// center cell stays the menu.
inline void fromLegacyTaps(uint8_t* cells, const bool nextTaps, const bool prevTaps, const bool inverted) {
  reset(cells);
  if (!nextTaps && !prevTaps) return;
  for (int i = 0; i < CELL_COUNT; i++) {
    if (i == CENTER) continue;
    const bool prevSide = i % COLUMNS == (inverted ? COLUMNS - 1 : 0);
    const bool prev = nextTaps && prevTaps ? prevSide : prevTaps;
    cells[i] = static_cast<uint8_t>(prev ? Action::Prev : Action::Next);
  }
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
