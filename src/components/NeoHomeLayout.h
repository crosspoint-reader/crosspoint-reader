#pragma once
#include <FreeInkUICore.h>

#include <algorithm>
#include <array>
#include <cstdint>

// Where everything sits on the Neo Home screen. A layout is one menu combined
// with one book area. Plain arithmetic, so host tests cover every combination.
namespace neo_home {

using Rect = freeink::ui::Rect;

enum class Menu : uint8_t { List, Grid, Tabs };
enum class Shelf : uint8_t { Row, Hero, Carousel, Grid, CurrentAndGrid };

struct Spec {
  Menu menu;
  Shelf shelf;
  uint8_t columns;
  uint8_t rows;
  // Books the layout can use. The carousel shows three of them at a time.
  uint8_t books;
};

// Stored in settings.json as homeLayout: append only.
enum Layout : uint8_t {
  LIST_1,
  LIST_2,
  LIST_3,
  GRID_1,
  GRID_CAROUSEL,
  GRID_2X2,
  GRID_3X2,
  TABS_1,
  TABS_CAROUSEL,
  TABS_2X2,
  TABS_3X2,
  TABS_CURRENT,
  LAYOUT_COUNT
};

inline constexpr int MAX_BOOKS = 7;
// The menu, in the order it is drawn.
enum MenuItem : uint8_t { MENU_LIBRARY, MENU_TRANSFER, MENU_APPS, MENU_SETTINGS, MENU_ITEMS };

inline constexpr std::array<Spec, LAYOUT_COUNT> SPECS = {{
    {Menu::List, Shelf::Hero, 1, 1, 1},
    {Menu::List, Shelf::Row, 2, 1, 2},
    {Menu::List, Shelf::Row, 3, 1, 3},
    {Menu::Grid, Shelf::Hero, 1, 1, 1},
    {Menu::Grid, Shelf::Carousel, 3, 1, MAX_BOOKS},
    {Menu::Grid, Shelf::Grid, 2, 2, 4},
    {Menu::Grid, Shelf::Grid, 3, 2, 6},
    {Menu::Tabs, Shelf::Hero, 1, 1, 1},
    {Menu::Tabs, Shelf::Carousel, 3, 1, MAX_BOOKS},
    {Menu::Tabs, Shelf::Grid, 2, 2, 4},
    {Menu::Tabs, Shelf::Grid, 3, 2, 6},
    {Menu::Tabs, Shelf::CurrentAndGrid, 3, 2, 7},
}};

// The area Home may use: below the status bar, above the button hints.
struct Bounds {
  Rect area;
  bool buttonHints = false;
};

struct Geometry {
  // Cover slots. Slot 0 is the current book in Hero, Carousel (centre) and
  // CurrentAndGrid (in the tab bar); carousel slots 1 and 2 are its neighbours.
  std::array<Rect, MAX_BOOKS> covers{};
  uint8_t slots = 0;
  // Rows, cells or tabs, in menu order.
  std::array<Rect, MENU_ITEMS> menu{};
  // Rule above the tab bar.
  Rect divider{};
  // Hero and Carousel: title, author, percentage and bar, top to bottom.
  Rect details{};
  bool detailsBeside = false;
  // Row and Grid: a title (and in Row an author) below each cover.
  bool captions = false;
  int16_t captionWidth = 0;
  bool authors = false;
};

inline constexpr int TITLE_HEIGHT = 32;
inline constexpr int AUTHOR_HEIGHT = 22;
inline constexpr int PERCENT_HEIGHT = 36;
inline constexpr int BAR_HEIGHT = 12;
inline constexpr int DETAILS_HEIGHT = 122;         // under a cover
inline constexpr int DETAILS_BESIDE_HEIGHT = 130;  // right of a cover
inline constexpr int CAPTION_GAP = 10;
// Smallest space between two captions side by side.
inline constexpr int CAPTION_SPACING = 10;
inline constexpr int CAPTION_TITLE_HEIGHT = 24;
inline constexpr int CAPTION_AUTHOR_HEIGHT = 18;
inline constexpr int LIST_ROW_HEIGHT = 68;
inline constexpr int LIST_ROW_PITCH = 72;
inline constexpr int TAB_HEIGHT = 89;
inline constexpr int CURRENT_TAB_WIDTH = 92;
inline constexpr int CURRENT_TAB_RISE = 37;  // how far the current cover stands above the tab bar

namespace detail {

inline Rect rect(const int x, const int y, const int width, const int height) {
  return freeink::ui::makeRect(x, y, width, height);
}

// Panels no larger than the design's own sizes keep its cover sizes; larger
// ones let the covers grow into the space.
inline bool isDesignSize(const Rect& area) { return area.width <= 552 && area.bottom() <= 800; }

inline void placeListMenu(Geometry& g, const Rect& area, const int top) {
  for (int i = 0; i < MENU_ITEMS; ++i) {
    g.menu[i] = rect(area.x + 24, top + i * LIST_ROW_PITCH, area.width - 48, LIST_ROW_HEIGHT);
  }
}

// Returns the bottom of the space left for the books.
inline int placeGridMenu(Geometry& g, const Bounds& bounds) {
  const Rect& area = bounds.area;
  const int rowHeight = bounds.buttonHints ? 80 : (area.bottom() < 790 ? 88 : 96);
  const int top = area.bottom() - (bounds.buttonHints ? 10 : 3) - 2 * rowHeight;
  const int width = area.width / 2;
  for (int i = 0; i < MENU_ITEMS; ++i) {
    g.menu[i] = rect(area.x + (i % 2) * width, top + (i / 2) * rowHeight, width, rowHeight);
  }
  return top - 4;
}

inline int placeTabs(Geometry& g, const Bounds& bounds, const bool currentTab) {
  const Rect& area = bounds.area;
  const int top = area.bottom() - TAB_HEIGHT;
  const int middle = currentTab ? CURRENT_TAB_WIDTH : 0;
  const int width = (area.width - middle) / MENU_ITEMS;
  const int left = area.x + (area.width - middle - MENU_ITEMS * width) / 2;
  for (int i = 0; i < MENU_ITEMS; ++i) {
    g.menu[i] = rect(left + i * width + (i >= MENU_ITEMS / 2 ? middle : 0), top, width, TAB_HEIGHT);
  }
  g.divider = rect(area.x, top - 3, area.width, 2);
  if (currentTab) {
    g.covers[0] = rect(area.x + area.width / 2 - 38, top - CURRENT_TAB_RISE + 4, 76, 114);
  }
  return top - 3;
}

inline void placeHeroBeside(Geometry& g, const Rect& area) {
  // 24 above the cover, 32 between it and the menu, 24 below the menu.
  const float byHeight = (area.height - 24 - 32 - MENU_ITEMS * LIST_ROW_PITCH - 24) / 240.0f;
  const float byWidth = isDesignSize(area) ? 1.0f : std::max(1.0f, (area.width - 48) * 0.38f / 160);
  const float scale = std::min(byWidth, byHeight);
  const int height = std::max(1, static_cast<int>(240 * scale));
  g.covers[0] = rect(area.x + 24, area.y + 24, height * 2 / 3, height);
  const int left = g.covers[0].right() + 22;
  const int space = area.x + area.width - 24 - left;
  const int width = std::min(space, 360);
  g.details = rect(left + (space - width) / 2, area.y + 24 + (height - DETAILS_BESIDE_HEIGHT) / 2, width,
                   DETAILS_BESIDE_HEIGHT);
  g.detailsBeside = true;
  placeListMenu(g, area, area.y + 24 + height + 32);
}

inline void placeHero(Geometry& g, const Rect& area, const int bottom, const bool carousel, const bool centred) {
  constexpr int GAP = 16;
  const int available = bottom - area.y;
  const float byHeight = (available - 8 - GAP - DETAILS_HEIGHT) / 384.0f;
  const float byWidth = (area.width - 48) / (carousel ? 556.0f : 256.0f);
  const float scale = isDesignSize(area) ? std::min(1.0f, byHeight) : std::min(byHeight, std::max(1.0f, byWidth));
  const int height = std::max(1, static_cast<int>(384 * scale));
  const int width = height * 2 / 3;
  const int blockHeight = height + GAP + DETAILS_HEIGHT;
  const int top = area.y + (centred ? (available - blockHeight) / 2 : std::min(8, available - blockHeight));
  const int left = area.x + (area.width - width) / 2;
  g.covers[0] = rect(left, top, width, height);
  if (carousel) {
    const int sideHeight = height * 270 / 384;
    const int sideWidth = sideHeight * 2 / 3;
    const int gap = 38 * height / 384;
    g.covers[1] = rect(left - gap - sideWidth, top + height - sideHeight, sideWidth, sideHeight);
    g.covers[2] = rect(left + width + gap, top + height - sideHeight, sideWidth, sideHeight);
  }
  g.details = rect(left, top + height + GAP, width, DETAILS_HEIGHT);
}

inline void placeRow(Geometry& g, const Rect& area, const int columns) {
  const int textHeight = CAPTION_GAP + CAPTION_TITLE_HEIGHT + CAPTION_AUTHOR_HEIGHT + 4;
  const int side = columns == 2 ? 24 : 18;
  const int gutter = columns == 2 ? 24 : 18;
  const int available = area.height - MENU_ITEMS * LIST_ROW_PITCH - 32 - 12 - textHeight;
  const int width =
      std::max(1, std::min((area.width - 2 * side - (columns - 1) * gutter) / columns, available * 2 / 3));
  const int height = width * 3 / 2;
  const int top = area.y + (columns == 2 ? 16 : 22);
  const int left = area.x + (area.width - columns * width - (columns - 1) * gutter) / 2;
  for (int i = 0; i < columns; ++i) g.covers[i] = rect(left + i * (width + gutter), top, width, height);
  g.captions = g.authors = true;
  placeListMenu(g, area, top + height + textHeight + (columns == 2 ? 16 : 30));
}

inline void placeGrid(Geometry& g, const Bounds& bounds, const int bottom, const Spec& spec, const int firstSlot) {
  const Rect& area = bounds.area;
  // A title and the space to the next row, then the last row's title.
  constexpr int ROW_TEXT = 56;
  constexpr int LAST_ROW_TEXT = 40;
  const int available = bottom - area.y;
  const int text = (spec.rows - 1) * ROW_TEXT + LAST_ROW_TEXT;
  // Gutters scale with the covers: 154 to 172 px between columns of 136 px covers.
  const int designGutter = spec.columns == 2 ? 36 : 18;
  const int designWidth = spec.columns * 136 + (spec.columns - 1) * designGutter;
  const float byWidth = static_cast<float>(area.width - 36) / designWidth;
  const float byHeight = static_cast<float>(available - text - 24) / (spec.rows * 204);
  float scale = std::min(byWidth, byHeight);
  if (spec.columns == 2 && isDesignSize(area)) {
    const float designScale = spec.menu != Menu::Tabs ? 1.0f : (bounds.buttonHints ? 1.15f : 1.22f);
    scale = std::min(scale, designScale);
  }
  const int height = std::max(1, static_cast<int>(204 * scale + 0.5f));
  const int width = height * 2 / 3;
  const int gutter = static_cast<int>(designGutter * scale + 0.5f);
  const int top = area.y + std::max(0, (available - spec.rows * height - text) / 2);
  const int left = area.x + (area.width - spec.columns * width - (spec.columns - 1) * gutter) / 2;
  for (int i = 0; i < spec.columns * spec.rows; ++i) {
    g.covers[firstSlot + i] = rect(left + (i % spec.columns) * (width + gutter),
                                   top + (i / spec.columns) * (height + ROW_TEXT), width, height);
  }
  g.captions = true;
}

}  // namespace detail

// hasCurrent: a book was opened before, so CurrentAndGrid has a cover for its tab.
inline Geometry compute(const Spec& spec, const Bounds& bounds, const bool hasCurrent) {
  Geometry g;
  const bool currentTab = spec.shelf == Shelf::CurrentAndGrid && hasCurrent;
  int bottom = bounds.area.bottom();
  if (spec.menu == Menu::Grid) bottom = detail::placeGridMenu(g, bounds);
  if (spec.menu == Menu::Tabs) bottom = detail::placeTabs(g, bounds, currentTab);
  switch (spec.shelf) {
    case Shelf::Hero:
    case Shelf::Carousel:
      if (spec.menu == Menu::List) {
        detail::placeHeroBeside(g, bounds.area);
      } else {
        detail::placeHero(g, bounds.area, bottom, spec.shelf == Shelf::Carousel, spec.menu == Menu::Tabs);
      }
      g.slots = spec.shelf == Shelf::Carousel ? 3 : 1;
      break;
    case Shelf::Row:
      detail::placeRow(g, bounds.area, spec.columns);
      g.slots = spec.columns;
      break;
    case Shelf::Grid:
    case Shelf::CurrentAndGrid:
      detail::placeGrid(g, bounds, bottom, spec, currentTab ? 1 : 0);
      g.slots = static_cast<uint8_t>(spec.columns * spec.rows + (currentTab ? 1 : 0));
      break;
  }
  if (g.captions) {
    // Captions borrow the free space beside narrow covers, up to the screen edge.
    const auto& left = g.covers[g.slots - spec.columns];
    const int pitch = g.covers[g.slots - 1].x - g.covers[g.slots - 2].x;
    g.captionWidth = static_cast<int16_t>(std::min(pitch, left.width + 2 * (left.x - bounds.area.x)) - CAPTION_SPACING);
  }
  return g;
}

// Books the layout has a cover for. Without an opened book the tab bar is empty.
inline int bookCapacity(const Spec& spec, const bool hasCurrent) {
  return spec.shelf == Shelf::CurrentAndGrid && !hasCurrent ? spec.books - 1 : spec.books;
}

// The next or previous book of the carousel, from the one in its middle.
inline int stepCarousel(const int centre, const int direction, const int bookCount) {
  return bookCount > 0 ? (centre + bookCount + direction) % bookCount : 0;
}

// Book shown in a cover slot, or -1. selected is the book in the middle of the
// carousel; its neighbours wrap around the list.
inline int bookInSlot(const Spec& spec, const int slot, const int selected, const int bookCount) {
  if (spec.shelf != Shelf::Carousel) return slot < bookCount ? slot : -1;
  if (bookCount <= 0) return -1;
  const int centre = std::clamp(selected, 0, bookCount - 1);
  if (slot == 0) return centre;
  if (bookCount == 1) return -1;
  // With two books the other one shows once, on the side it follows from.
  if (bookCount == 2) return (slot == 2) == (centre == 0) ? 1 - centre : -1;
  return slot == 1 ? (centre + bookCount - 1) % bookCount : (centre + 1) % bookCount;
}

// The selection counts books first, then the menu items. On Grid and Tabs the
// side buttons walk one band and the front buttons the other; the current book
// in the tab bar belongs to the menu band, between the second and third tab.
enum class Band : uint8_t { Books, Menu };

inline int step(const Spec& spec, const Band band, const int selection, const int direction, const int bookCount,
                const bool hasCurrent) {
  const bool currentTab = spec.shelf == Shelf::CurrentAndGrid && hasCurrent && bookCount > 0;
  std::array<int, MAX_BOOKS + MENU_ITEMS> order{};
  int count = 0;
  if (band == Band::Books) {
    for (int i = currentTab ? 1 : 0; i < bookCount && i < MAX_BOOKS; ++i) order[count++] = i;
  } else {
    for (int i = 0; i < MENU_ITEMS; ++i) {
      if (currentTab && i == MENU_ITEMS / 2) order[count++] = 0;
      order[count++] = bookCount + i;
    }
  }
  if (count == 0) return selection;
  const auto end = order.begin() + count;
  const auto found = std::find(order.begin(), end, selection);
  if (found == end) return direction > 0 ? order[0] : order[count - 1];
  const int index = static_cast<int>(found - order.begin());
  return order[(index + count + direction) % count];
}

}  // namespace neo_home
