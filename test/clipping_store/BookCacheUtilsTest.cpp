#include <ClippingStore.h>
#include <HalStorage.h>
#include <gtest/gtest.h>

#include <functional>

#include "util/BookCacheUtils.h"

TEST(BookCacheUtils, OverwriteClearsCacheVersionsButKeepsSavedAnnotations) {
  fake::reset();
  const std::string bookPath = "/book.epub";
  const auto cache = "/.crosspoint/epub_" + std::to_string(std::hash<std::string>{}(bookPath));
  const auto otherCache = cache + "1_3_4";
  const auto oldCache = cache + "_3_4";
  const auto currentCache = cache + "_16_7";
  fake::add(cache + "/progress.bin");
  fake::add(oldCache + "/book.bin");
  fake::add(currentCache + "/book.bin");
  fake::add(otherCache + "/book.bin");
  fake::add(bookPath, "old", 4);
  const char* bookmarks = "/.crosspoint/bookmarks/book.json";
  fake::add(bookmarks, R"({"bookmarks":[]})");
  ClippingStore clippings;
  ASSERT_TRUE(clippings.loadForBook(bookPath, "Book", "", "epub"));
  ASSERT_EQ(clippings.addClipping(0, 0, 0, 1, 0, 0, 1, "Chapter", 0, "saved quote", 1, 0, 3),
            ClippingStore::AddResult::Added);
  clippings.unload();

  fake::add(bookPath, "replacement EPUB", 7);
  clearBookCache(bookPath);

  EXPECT_FALSE(Storage.exists(cache.c_str()));
  EXPECT_FALSE(Storage.exists(oldCache.c_str()));
  EXPECT_FALSE(Storage.exists(currentCache.c_str()));
  EXPECT_TRUE(Storage.exists(otherCache.c_str()));
  EXPECT_TRUE(Storage.exists(bookmarks));
  ASSERT_TRUE(clippings.loadForBook(bookPath, "Book", "", "epub"));
  std::string text;
  ASSERT_TRUE(clippings.readClippingText(0, text));
  EXPECT_EQ(text, "saved quote");
}
