#include <gtest/gtest.h>

#include "util/LibraryTabMask.h"

TEST(LibraryTabMask, DefaultIsRecentTitleAuthor) {
  EXPECT_EQ(library_tabs::DEFAULT_MASK, 0x07u);
  EXPECT_EQ(library_tabs::sanitize(library_tabs::DEFAULT_MASK), 0x07u);
}

TEST(LibraryTabMask, ZeroFallsBackToDefault) {
  EXPECT_EQ(library_tabs::sanitize(0), library_tabs::DEFAULT_MASK);
  EXPECT_EQ(library_tabs::sanitize(0xF0), library_tabs::DEFAULT_MASK);
}

TEST(LibraryTabMask, KeepsKnownBitsAndMasksUnknownBits) {
  EXPECT_EQ(library_tabs::sanitize(0x08), 0x08u);
  EXPECT_EQ(library_tabs::sanitize(0x0F), 0x0F);
  EXPECT_EQ(library_tabs::sanitize(0x1B), 0x0B);
}

TEST(LibraryTabMask, VisibleIdsFollowFixedOrder) {
  uint8_t ids[library_tabs::COUNT] = {};
  EXPECT_EQ(library_tabs::visibleIds(0x0B, ids), 3);
  EXPECT_EQ(ids[0], 0u);
  EXPECT_EQ(ids[1], 1u);
  EXPECT_EQ(ids[2], 3u);

  EXPECT_EQ(library_tabs::visibleIds(0x0F, ids), 4);
  EXPECT_EQ(ids[3], 3u);

  EXPECT_EQ(library_tabs::visibleIds(0x08, ids), 1);
  EXPECT_EQ(ids[0], 3u);
}
