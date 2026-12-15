#include <gtest/gtest.h>

#include "src/util/TapZones.h"

using namespace tap_zones;

TEST(TapZones, DefaultsAreValidAndDefault) {
  uint8_t cells[CELL_COUNT];
  reset(cells);
  EXPECT_TRUE(isValid(cells));
  EXPECT_TRUE(isDefault(cells));
}

TEST(TapZones, LastMenuCellCannotBeRemoved) {
  uint8_t cells[CELL_COUNT];
  reset(cells);
  EXPECT_FALSE(set(cells, 4, Action::Next));
  EXPECT_EQ(cells[4], static_cast<uint8_t>(Action::Menu));
  EXPECT_TRUE(set(cells, 0, Action::Menu));
  EXPECT_TRUE(set(cells, 4, Action::Next));
  EXPECT_FALSE(isDefault(cells));
}

TEST(TapZones, RejectsUnknownActionsAndIndexes) {
  uint8_t cells[CELL_COUNT];
  reset(cells);
  EXPECT_FALSE(set(cells, CELL_COUNT, Action::None));
  EXPECT_FALSE(set(cells, -1, Action::None));
  EXPECT_FALSE(set(cells, 0, Action::Count));
  cells[3] = static_cast<uint8_t>(Action::Count);
  EXPECT_FALSE(isValid(cells));
}

TEST(TapZones, HitMapsRowMajorAndClamps) {
  EXPECT_EQ(hit(0, 0, 300, 300), 0);
  EXPECT_EQ(hit(150, 150, 300, 300), 4);
  EXPECT_EQ(hit(299, 299, 300, 300), 8);
  EXPECT_EQ(hit(100, 0, 300, 300), 1);
  EXPECT_EQ(hit(0, 200, 300, 300), 6);
  EXPECT_EQ(hit(-5, 400, 300, 300), 6);
  EXPECT_EQ(hit(10, 10, 0, 0), 0);
}

TEST(TapZones, ToggleBookmarkActionIdIsPersistedAndValid) {
  EXPECT_EQ(static_cast<uint8_t>(Action::ToggleBookmark), 8);
  uint8_t cells[CELL_COUNT];
  reset(cells);
  EXPECT_TRUE(set(cells, 0, Action::ToggleBookmark));
  EXPECT_EQ(cells[0], static_cast<uint8_t>(Action::ToggleBookmark));
  EXPECT_TRUE(isValid(cells));
  EXPECT_FALSE(isDefault(cells));
}
