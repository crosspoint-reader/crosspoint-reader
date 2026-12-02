#include <gtest/gtest.h>

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "lib/Epub/Epub/BookPageCounts.h"
#include "lib/Epub/Epub/Section.h"

namespace {
uint8_t sectionVersion = 7;
constexpr uint32_t KEY = 0x12345678;
}  // namespace

uint8_t Section::fileVersion() { return sectionVersion; }

class BookPageCountsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
    dir = std::filesystem::path(::testing::TempDir()) / (std::string("book_page_counts_") + info->name());
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir / "sections");
    table = dir / "sections" / "book_pages.bin";
    tmp = dir / "sections" / "book_pages.bin.tmp";
  }
  void TearDown() override { std::filesystem::remove_all(dir); }

  Epub book(const std::vector<size_t>& sizes) const { return Epub(dir.string(), sizes); }

  // Saves the counts 10, unknown, 30 for a book of three chapters.
  void saveTable(const Epub& epub) const {
    BookPageCounts counts;
    ASSERT_TRUE(counts.open(epub, KEY));
    counts.record(epub, 0, 10);
    counts.record(epub, 2, 30);
    counts.close();
    ASSERT_TRUE(std::filesystem::exists(table));
  }

  static int knownCount(const BookPageCounts& counts, const Epub& epub) {
    int known = 0;
    for (int i = 0; i < epub.getSpineItemsCount(); i++) known += counts.isKnown(i);
    return known;
  }

  std::filesystem::path dir, table, tmp;
};

TEST_F(BookPageCountsTest, SavedCountsAreLoadedAgain) {
  const Epub epub = book({100, 200, 300});
  saveTable(epub);
  EXPECT_FALSE(std::filesystem::exists(tmp));

  BookPageCounts counts;
  ASSERT_TRUE(counts.open(epub, KEY));
  EXPECT_TRUE(counts.isKnown(0));
  EXPECT_FALSE(counts.isKnown(1));
  EXPECT_TRUE(counts.isKnown(2));
  const auto position = counts.locate(epub, 1, 4, 20, true);
  EXPECT_EQ(position.page, 15);
  EXPECT_EQ(position.total, 60);
  EXPECT_TRUE(position.exact);
}

TEST_F(BookPageCountsTest, IgnoresTableOfAnotherLayoutOrBook) {
  const Epub epub = book({100, 200, 300});
  saveTable(epub);
  BookPageCounts counts;
  ASSERT_TRUE(counts.open(epub, KEY + 1));
  EXPECT_EQ(knownCount(counts, epub), 0);
  counts.close();

  const Epub longer = book({100, 200, 300, 400});
  ASSERT_TRUE(counts.open(longer, KEY));
  EXPECT_EQ(knownCount(counts, longer), 0);
}

TEST_F(BookPageCountsTest, IgnoresTruncatedTable) {
  const Epub epub = book({100, 200, 300});
  saveTable(epub);
  const auto fullSize = std::filesystem::file_size(table);
  for (const uintmax_t size : {fullSize - 1, fullSize - 5, uintmax_t{3}, uintmax_t{0}}) {
    std::filesystem::resize_file(table, size);
    BookPageCounts counts;
    ASSERT_TRUE(counts.open(epub, KEY));
    EXPECT_EQ(knownCount(counts, epub), 0) << size;
    EXPECT_EQ(counts.nextUnknown(0, -1), 0) << size;
  }
}

TEST_F(BookPageCountsTest, KeepsOldTableWhenResetDuringWrite) {
  const Epub epub = book({100, 200, 300});
  saveTable(epub);
  std::filesystem::copy_file(table, tmp);
  std::filesystem::resize_file(tmp, 4);

  BookPageCounts counts;
  ASSERT_TRUE(counts.open(epub, KEY));
  EXPECT_EQ(knownCount(counts, epub), 2);
  EXPECT_FALSE(std::filesystem::exists(tmp));
}

TEST_F(BookPageCountsTest, UsesNewTableWhenResetBeforeRename) {
  const Epub epub = book({100, 200, 300});
  saveTable(epub);
  std::filesystem::rename(table, tmp);

  BookPageCounts counts;
  ASSERT_TRUE(counts.open(epub, KEY));
  EXPECT_EQ(knownCount(counts, epub), 2);
  EXPECT_TRUE(std::filesystem::exists(table));
  EXPECT_FALSE(std::filesystem::exists(tmp));
}

TEST_F(BookPageCountsTest, KeepsOldTableAndRetriesWhenWriteOrCloseFails) {
  const Epub epub = book({100, 200, 300, 400});
  for (bool* failure : {&HalFileTest::failNextWrite, &HalFileTest::failNextClose}) {
    std::filesystem::remove(table);
    saveTable(epub);
    BookPageCounts counts;
    ASSERT_TRUE(counts.open(epub, KEY));
    counts.record(epub, 1, 20);
    *failure = true;
    counts.flush();
    EXPECT_FALSE(*failure);
    EXPECT_FALSE(std::filesystem::exists(tmp));

    BookPageCounts saved;
    ASSERT_TRUE(saved.open(epub, KEY));
    EXPECT_EQ(knownCount(saved, epub), 2);

    counts.flush();
    ASSERT_TRUE(saved.open(epub, KEY));
    EXPECT_EQ(knownCount(saved, epub), 3);
  }
}

TEST_F(BookPageCountsTest, RecoversNewTableWhenRenameFailsOnClose) {
  const Epub epub = book({100, 200, 300, 400});
  saveTable(epub);
  BookPageCounts counts;
  ASSERT_TRUE(counts.open(epub, KEY));
  counts.record(epub, 1, 20);
  HalFileTest::failNextRename = true;
  counts.close();
  EXPECT_FALSE(HalFileTest::failNextRename);

  ASSERT_TRUE(counts.open(epub, KEY));
  EXPECT_EQ(knownCount(counts, epub), 3);
  EXPECT_TRUE(std::filesystem::exists(table));
  EXPECT_FALSE(std::filesystem::exists(tmp));
}

TEST_F(BookPageCountsTest, ChapterWithoutPagesIsKnown) {
  const Epub epub = book({100, 200});
  {
    BookPageCounts counts;
    ASSERT_TRUE(counts.open(epub, KEY));
    counts.record(epub, 0, 0);
    counts.record(epub, 1, 5);
  }
  BookPageCounts counts;
  ASSERT_TRUE(counts.open(epub, KEY));
  EXPECT_TRUE(counts.isKnown(0));
  const auto position = counts.locate(epub, 1, 0, 5, true);
  EXPECT_EQ(position.page, 1);
  EXPECT_EQ(position.total, 5);
  EXPECT_TRUE(position.exact);
}

TEST_F(BookPageCountsTest, NextUnknownWrapsAndSkips) {
  const Epub epub = book({100, 100, 100, 100});
  BookPageCounts counts;
  ASSERT_TRUE(counts.open(epub, KEY));
  EXPECT_EQ(counts.nextUnknown(2, -1), 2);
  EXPECT_EQ(counts.nextUnknown(2, 2), 3);
  counts.record(epub, 2, 1);
  counts.record(epub, 3, 1);
  EXPECT_EQ(counts.nextUnknown(2, -1), 0);
  EXPECT_EQ(counts.nextUnknown(4, -1), 0);  // one past the last chapter
  counts.record(epub, 0, 1);
  EXPECT_EQ(counts.nextUnknown(0, 1), -1);
  EXPECT_EQ(counts.nextUnknown(0, -1), 1);
  counts.record(epub, 1, 1);
  EXPECT_EQ(counts.nextUnknown(0, -1), -1);
}

TEST_F(BookPageCountsTest, LocateFollowsNewCounts) {
  const Epub epub = book({1000, 1000, 1000, 1000});
  BookPageCounts counts;
  ASSERT_TRUE(counts.open(epub, KEY));
  // Only the current chapter, of 10 pages, is measured.
  auto position = counts.locate(epub, 2, 0, 10, true);
  EXPECT_EQ(position.page, 21);
  EXPECT_EQ(position.total, 40);
  EXPECT_FALSE(position.exact);

  // Counts before and after the current chapter arrive without a chapter change.
  counts.record(epub, 0, 4);
  counts.record(epub, 1, 6);
  counts.record(epub, 3, 20);
  position = counts.locate(epub, 2, 0, 10, true);
  EXPECT_EQ(position.page, 11);
  EXPECT_EQ(position.total, 40);
  EXPECT_TRUE(position.exact);

  // While the current chapter is unfinished, its own length is still open.
  EXPECT_FALSE(counts.locate(epub, 2, 0, 10, false).exact);
  counts.record(epub, 2, 12);
  position = counts.locate(epub, 2, 0, 10, false);
  EXPECT_EQ(position.total, 42);
  EXPECT_TRUE(position.exact);
}

TEST_F(BookPageCountsTest, LayoutKeyFollowsLayoutAndSectionVersion) {
  ReaderRenderSpec spec;
  const uint32_t key = BookPageCounts::layoutKeyFor(spec);
  EXPECT_NE(key, 0U);
  EXPECT_EQ(BookPageCounts::layoutKeyFor(spec), key);
  spec.viewportHeight = 700;
  EXPECT_NE(BookPageCounts::layoutKeyFor(spec), key);
  spec.viewportHeight = 0;
  ++sectionVersion;
  EXPECT_NE(BookPageCounts::layoutKeyFor(spec), key);
  --sectionVersion;
}
