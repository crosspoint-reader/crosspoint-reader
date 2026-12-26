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
  EXPECT_EQ(static_cast<uint8_t>(Action::ToggleBookmark), 5);
  uint8_t cells[CELL_COUNT];
  reset(cells);
  EXPECT_TRUE(set(cells, 0, Action::ToggleBookmark));
  EXPECT_EQ(cells[0], static_cast<uint8_t>(Action::ToggleBookmark));
  EXPECT_TRUE(isValid(cells));
  EXPECT_FALSE(isDefault(cells));
}

TEST(TapZones, MirroredHitSwapsColumnsOnly) {
  EXPECT_EQ(hit(0, 0, 300, 300, true), 2);
  EXPECT_EQ(hit(150, 150, 300, 300, true), 4);
  EXPECT_EQ(hit(299, 200, 300, 300, true), 6);
}

TEST(TapZones, LegacyTapsSplitPageAtThirdsAndKeepCenterMenu) {
  uint8_t cells[CELL_COUNT];
  fromLegacyTaps(cells, true, true, false);
  for (int row = 0; row < COLUMNS; row++) {
    EXPECT_EQ(cells[row * COLUMNS], static_cast<uint8_t>(Action::Prev));
    EXPECT_EQ(cells[row * COLUMNS + 2], static_cast<uint8_t>(Action::Next));
  }
  EXPECT_EQ(cells[CENTER], static_cast<uint8_t>(Action::Menu));
  EXPECT_TRUE(isValid(cells));
}

TEST(TapZones, LegacyInvertedTapSwapsSidesOnlyWhenSplit) {
  uint8_t cells[CELL_COUNT];
  fromLegacyTaps(cells, true, true, true);
  EXPECT_EQ(cells[0], static_cast<uint8_t>(Action::Next));
  EXPECT_EQ(cells[1], static_cast<uint8_t>(Action::Next));
  EXPECT_EQ(cells[2], static_cast<uint8_t>(Action::Prev));
  EXPECT_EQ(cells[7], static_cast<uint8_t>(Action::Next));

  fromLegacyTaps(cells, true, false, true);
  EXPECT_EQ(cells[0], static_cast<uint8_t>(Action::Next));
  EXPECT_EQ(cells[2], static_cast<uint8_t>(Action::Next));
}

TEST(TapZones, LegacyLoneDirectionOwnsWholePageAndNoTapsIsDefault) {
  uint8_t cells[CELL_COUNT];
  fromLegacyTaps(cells, false, true, false);
  for (int i = 0; i < CELL_COUNT; i++) {
    EXPECT_EQ(cells[i], static_cast<uint8_t>(i == CENTER ? Action::Menu : Action::Prev));
  }

  fromLegacyTaps(cells, false, false, false);
  EXPECT_TRUE(isDefault(cells));
}
