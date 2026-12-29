#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "components/NeoHomeLayout.h"

namespace {
using namespace neo_home;

constexpr int STATUS_BAR = 44;

Bounds panel(const int width, const int height, const bool hints) {
  return {detail::rect(0, STATUS_BAR, width, height - STATUS_BAR - (hints ? 40 : 0)), hints};
}

void expectRect(const Rect& r, const int x, const int y, const int w, const int h) {
  EXPECT_EQ(r.x, x);
  EXPECT_EQ(r.y, y);
  EXPECT_EQ(r.width, w);
  EXPECT_EQ(r.height, h);
}

bool overlaps(const Rect& a, const Rect& b) {
  return a.x < b.right() && b.x < a.right() && a.y < b.bottom() && b.y < a.bottom();
}

TEST(NeoHomeLayout, MatchesTheDesignAt480x800) {
  const Bounds b = panel(480, 800, false);

  const Geometry list1 = compute(SPECS[LIST_1], b, true);
  expectRect(list1.covers[0], 24, 68, 160, 240);
  expectRect(list1.menu[0], 24, 340, 432, 68);

  const Geometry list2 = compute(SPECS[LIST_2], b, true);
  expectRect(list2.covers[0], 24, 60, 204, 306);
  expectRect(list2.covers[1], 252, 60, 204, 306);
  expectRect(list2.menu[0], 24, 438, 432, 68);

  const Geometry list3 = compute(SPECS[LIST_3], b, true);
  expectRect(list3.covers[1], 172, 66, 136, 204);
  expectRect(list3.menu[3], 24, 356 + 3 * 72, 432, 68);

  const Geometry grid1 = compute(SPECS[GRID_1], b, true);
  expectRect(grid1.covers[0], 112, 52, 256, 384);
  expectRect(grid1.details, 112, 452, 256, 122);
  expectRect(grid1.menu[3], 240, 701, 240, 96);

  const Geometry carousel = compute(SPECS[TABS_CAROUSEL], b, true);
  expectRect(carousel.covers[1], -106, carousel.covers[0].bottom() - 270, 180, 270);
  expectRect(carousel.covers[2], 406, carousel.covers[0].bottom() - 270, 180, 270);

  const Geometry grid = compute(SPECS[TABS_3X2], b, true);
  expectRect(grid.covers[0], 18, 124, 136, 204);
  expectRect(grid.covers[5], 326, 384, 136, 204);
  expectRect(grid.divider, 0, 708, 480, 2);
  expectRect(grid.menu[0], 0, 711, 120, 89);

  const Geometry current = compute(SPECS[TABS_CURRENT], b, true);
  expectRect(current.covers[0], 202, 678, 76, 114);
  expectRect(current.covers[1], 18, 124, 136, 204);
  expectRect(current.menu[2], 286, 711, 97, 89);
}

TEST(NeoHomeLayout, EveryLayoutFitsEveryPanel) {
  struct Panel {
    int width, height;
    bool hints;
  };
  const std::vector<Panel> panels = {{480, 800, false},  {480, 800, true},   {528, 792, true},
                                     {552, 768, false},  {540, 960, false},  {600, 800, false},
                                     {684, 1216, false}, {758, 1024, false}, {456, 811, false}};
  for (const Panel& p : panels) {
    for (int layout = 0; layout < LAYOUT_COUNT; ++layout) {
      for (const bool hasCurrent : {false, true}) {
        SCOPED_TRACE(std::to_string(p.width) + "x" + std::to_string(p.height) + " layout " + std::to_string(layout));
        const Bounds b = panel(p.width, p.height, p.hints);
        const Spec& spec = SPECS[layout];
        const Geometry g = compute(spec, b, hasCurrent);
        const bool currentTab = spec.shelf == Shelf::CurrentAndGrid && hasCurrent;
        std::vector<Rect> placed(g.menu.begin(), g.menu.end());
        for (int i = 0; i < g.slots; ++i) {
          Rect cover = g.covers[i];
          EXPECT_GT(cover.width, 60);
          EXPECT_NEAR(cover.width * 3, cover.height * 2, 3);
          if (g.captions && !(currentTab && i == 0)) {
            cover.height += CAPTION_GAP + CAPTION_TITLE_HEIGHT + (g.authors ? CAPTION_AUTHOR_HEIGHT : 0);
            EXPECT_GE(g.captionWidth, cover.width);
            cover.x = static_cast<int16_t>(cover.x + (cover.width - g.captionWidth) / 2);
            cover.width = g.captionWidth;
          }
          placed.push_back(cover);
        }
        if (g.details.width > 0) placed.push_back(g.details);
        for (size_t i = 0; i < placed.size(); ++i) {
          EXPECT_GE(placed[i].y, b.area.y);
          EXPECT_LE(placed[i].bottom(), b.area.bottom());
          if (spec.shelf != Shelf::Carousel) {
            EXPECT_GE(placed[i].x, 0);
            EXPECT_LE(placed[i].right(), p.width);
          }
          for (size_t j = i + 1; j < placed.size(); ++j) EXPECT_FALSE(overlaps(placed[i], placed[j])) << i << "," << j;
        }
      }
    }
  }
}

TEST(NeoHomeLayout, CarouselWrapsAroundTheSelectedBook) {
  const Spec& spec = SPECS[GRID_CAROUSEL];
  EXPECT_EQ(bookInSlot(spec, 0, 0, 5), 0);
  EXPECT_EQ(bookInSlot(spec, 1, 0, 5), 4);
  EXPECT_EQ(bookInSlot(spec, 2, 0, 5), 1);
  EXPECT_EQ(bookInSlot(spec, 2, 4, 5), 0);
  EXPECT_EQ(bookInSlot(spec, 1, 0, 2), -1);
  EXPECT_EQ(bookInSlot(spec, 2, 0, 2), 1);
  EXPECT_EQ(bookInSlot(spec, 1, 1, 2), 0);
  EXPECT_EQ(bookInSlot(spec, 2, 1, 2), -1);
  EXPECT_EQ(bookInSlot(spec, 1, 0, 1), -1);
  EXPECT_EQ(bookInSlot(spec, 0, 0, 0), -1);
  EXPECT_EQ(bookInSlot(SPECS[LIST_3], 2, 0, 2), -1);
}

TEST(NeoHomeLayout, CurrentBookSitsInTheTabBand) {
  const Spec& spec = SPECS[TABS_CURRENT];
  constexpr int BOOKS = 7;
  std::vector<int> walked;
  int selection = BOOKS;
  for (int i = 0; i < 5; ++i) {
    walked.push_back(selection);
    selection = step(spec, Band::Menu, selection, 1, BOOKS, true);
  }
  EXPECT_EQ(walked, (std::vector<int>{7, 8, 0, 9, 10}));
  EXPECT_EQ(selection, 7);
  EXPECT_EQ(step(spec, Band::Books, 0, 1, BOOKS, true), 1);
  EXPECT_EQ(step(spec, Band::Books, 1, -1, BOOKS, true), 6);
  // Without an opened book every book is in the grid.
  EXPECT_EQ(step(spec, Band::Books, 1, -1, BOOKS - 1, false), 0);
}

TEST(NeoHomeLayout, EveryReachableBookHasACover) {
  for (const Spec& spec : SPECS) {
    for (const bool hasCurrent : {false, true}) {
      const int books = bookCapacity(spec, hasCurrent);
      const Geometry g = compute(spec, panel(480, 800, true), hasCurrent);
      EXPECT_LE(books, MAX_BOOKS);
      if (spec.shelf != Shelf::Carousel) EXPECT_EQ(g.slots, books);
      int selection = books;
      for (int i = 0; i < books; ++i) {
        selection = step(spec, Band::Books, selection, 1, books, hasCurrent);
        EXPECT_LT(selection, books);
      }
    }
  }
}

TEST(NeoHomeLayout, CarouselStepsFromItsMiddle) {
  EXPECT_EQ(stepCarousel(3, 1, 7), 4);
  EXPECT_EQ(stepCarousel(6, 1, 7), 0);
  EXPECT_EQ(stepCarousel(0, -1, 7), 6);
  EXPECT_EQ(stepCarousel(0, 1, 1), 0);
  EXPECT_EQ(stepCarousel(0, 1, 0), 0);
}

TEST(NeoHomeLayout, StepEntersABandFromItsNearEnd) {
  const Spec& spec = SPECS[GRID_2X2];
  EXPECT_EQ(step(spec, Band::Menu, 2, 1, 4, true), 4);
  EXPECT_EQ(step(spec, Band::Menu, 2, -1, 4, true), 7);
  EXPECT_EQ(step(spec, Band::Books, 5, 1, 4, true), 0);
  EXPECT_EQ(step(spec, Band::Books, 4, 1, 0, false), 4);
}
}  // namespace
