#include <gtest/gtest.h>

#include <string>

#include "HalStorage.h"
#include "SourceStamp.h"

namespace {

const std::string kBook = "/books/a.epub";
const std::string kCache = "/.crosspoint/epub_1";

class SourceStampTest : public ::testing::Test {
 protected:
  void SetUp() override {
    fake::reset();
    fake::add(kBook, "version one", 10);
  }

  // A cache as a finished open leaves it, plus the reader's own state.
  void buildCache() {
    for (const char* f : {"book.bin", ".items.bin", "css_rules.cache", "css_fonts.cache", "img_3_0.jpg",
                          "thumb_226.bmp", "cover_legacy_v2.bmp", ".cover.jpg", "progress.bin", "links.bin"}) {
      fake::add(kCache + "/" + f, "x");
    }
    fake::add(kCache + "/sections/0.bin", "x");
    fake::add(kCache + "/html/0.html", "x");
    files(kCache + "/sections")->directory = true;
    files(kCache + "/html")->directory = true;
  }

  static std::shared_ptr<fake::Node> files(const std::string& path) { return fake::files[path]; }
  static bool has(const std::string& name) { return fake::files.count(kCache + "/" + name) != 0; }
};

TEST_F(SourceStampTest, NoCacheAndNoCreateDoesNothing) {
  SourceStamp::refresh(kBook, kCache, false);
  EXPECT_FALSE(fake::files.count(kCache));
}

TEST_F(SourceStampTest, CreateStampsANewCache) {
  SourceStamp::refresh(kBook, kCache, true);
  EXPECT_TRUE(has("source.bin"));
  EXPECT_EQ(files(kCache + "/source.bin")->bytes.size(), 16u);
}

TEST_F(SourceStampTest, ExistingCacheWithoutStampIsAdopted) {
  buildCache();
  SourceStamp::refresh(kBook, kCache, false);
  EXPECT_TRUE(has("book.bin"));
  EXPECT_TRUE(has("source.bin"));
}

TEST_F(SourceStampTest, UnchangedBookKeepsItsCache) {
  buildCache();
  SourceStamp::refresh(kBook, kCache, false);
  SourceStamp::refresh(kBook, kCache, false);
  EXPECT_TRUE(has("book.bin"));
  EXPECT_TRUE(has("sections/0.bin"));
}

TEST_F(SourceStampTest, ChangedBookLosesDerivedFilesAndKeepsReadingState) {
  buildCache();
  SourceStamp::refresh(kBook, kCache, false);
  fake::add(kBook, "version two!", 10);  // same time, new size
  SourceStamp::refresh(kBook, kCache, false);
  for (const char* gone :
       {"book.bin", ".items.bin", "css_rules.cache", "css_fonts.cache", "img_3_0.jpg", "thumb_226.bmp",
        "cover_legacy_v2.bmp", ".cover.jpg", "sections", "sections/0.bin", "html", "html/0.html"}) {
    EXPECT_FALSE(has(gone)) << gone;
  }
  EXPECT_TRUE(has("progress.bin"));
  EXPECT_TRUE(has("links.bin"));
  EXPECT_TRUE(has("source.bin"));
}

TEST_F(SourceStampTest, NewModificationTimeAloneCountsAsAChange) {
  buildCache();
  SourceStamp::refresh(kBook, kCache, false);
  fake::add(kBook, "version one", 11);  // same size, new time
  SourceStamp::refresh(kBook, kCache, false);
  EXPECT_FALSE(has("book.bin"));
}

TEST_F(SourceStampTest, RebuiltCacheIsNotWipedAgain) {
  buildCache();
  SourceStamp::refresh(kBook, kCache, false);
  fake::add(kBook, "version two!", 10);
  SourceStamp::refresh(kBook, kCache, false);
  fake::add(kCache + "/book.bin", "rebuilt");
  SourceStamp::refresh(kBook, kCache, false);
  EXPECT_TRUE(has("book.bin"));
}

TEST_F(SourceStampTest, TornStampIsAdoptedNotTreatedAsAChange) {
  buildCache();
  fake::add(kCache + "/source.bin", "SRC1");  // magic only: a write cut short
  SourceStamp::refresh(kBook, kCache, false);
  EXPECT_TRUE(has("book.bin"));
  EXPECT_EQ(files(kCache + "/source.bin")->bytes.size(), 16u);
}

TEST_F(SourceStampTest, FailedStampWriteLeavesNoPartialStamp) {
  buildCache();
  fake::shortWrite = 4;
  SourceStamp::refresh(kBook, kCache, false);
  EXPECT_FALSE(has("source.bin"));
  EXPECT_TRUE(has("book.bin"));
}

TEST_F(SourceStampTest, FailedRemovalKeepsTheOldStampAndRetries) {
  buildCache();
  SourceStamp::refresh(kBook, kCache, false);
  const auto oldStamp = files(kCache + "/source.bin")->bytes;
  fake::add(kBook, "version two!", 10);
  fake::failRemovePath = kCache + "/sections";
  EXPECT_FALSE(SourceStamp::refresh(kBook, kCache, false));  // the cache must not be used
  EXPECT_TRUE(has("sections/0.bin"));
  EXPECT_EQ(files(kCache + "/source.bin")->bytes, oldStamp);
  EXPECT_FALSE(SourceStamp::refresh(kBook, kCache, true));  // still stale on the next try
  fake::failRemovePath.clear();
  EXPECT_TRUE(SourceStamp::refresh(kBook, kCache, false));
  EXPECT_FALSE(has("sections"));
  EXPECT_NE(files(kCache + "/source.bin")->bytes, oldStamp);
  EXPECT_TRUE(has("progress.bin"));
}

TEST_F(SourceStampTest, UnreadableStampCountsAsAChange) {
  buildCache();
  SourceStamp::refresh(kBook, kCache, false);
  fake::add(kBook, "version two!", 10);
  fake::failRead = 0;  // the stamp's read fails once
  EXPECT_TRUE(SourceStamp::refresh(kBook, kCache, false));
  EXPECT_FALSE(has("book.bin"));
  EXPECT_TRUE(has("progress.bin"));
  fake::add(kCache + "/book.bin", "rebuilt");
  SourceStamp::refresh(kBook, kCache, false);  // the rewritten stamp matches
  EXPECT_TRUE(has("book.bin"));
}

TEST_F(SourceStampTest, UnchangedBookReportsUsable) {
  buildCache();
  EXPECT_TRUE(SourceStamp::refresh(kBook, kCache, false));
  EXPECT_TRUE(SourceStamp::refresh(kBook, kCache, false));
  EXPECT_TRUE(SourceStamp::refresh("/books/missing.epub", kCache, false));
}

TEST_F(SourceStampTest, CheckThenOpenDoesTheWorkOnce) {
  // EpubReaderActivity checks before Epub::load() checks again.
  buildCache();
  SourceStamp::refresh(kBook, kCache, false);
  fake::add(kBook, "version two!", 10);
  SourceStamp::refresh(kBook, kCache, false);
  fake::add(kCache + "/book.bin", "rebuilt");
  SourceStamp::refresh(kBook, kCache, true);
  EXPECT_TRUE(has("book.bin"));
}

TEST_F(SourceStampTest, ManyExtractedImagesAreAllRemoved) {
  buildCache();
  for (int i = 0; i < 200; i++) fake::add(kCache + "/img_" + std::to_string(i) + "_0.jpg", "x");
  SourceStamp::refresh(kBook, kCache, false);
  fake::add(kBook, "version two!", 10);
  SourceStamp::refresh(kBook, kCache, false);
  for (int i = 0; i < 200; i++) EXPECT_FALSE(has("img_" + std::to_string(i) + "_0.jpg")) << i;
  EXPECT_TRUE(has("progress.bin"));
}

TEST_F(SourceStampTest, DerivedNames) {
  for (const char* name :
       {"book.bin", ".items.bin", ".tmp.css", "css_fonts.cache", "css_rules.cache", "css_rules.cache.tmp",
        "img_0_1.png", "thumb_400.bmp", "cover_original_crop.bmp", ".cover.png", "md_retry.bin"}) {
    EXPECT_TRUE(SourceStamp::isDerived(name, false)) << name;
  }
  EXPECT_TRUE(SourceStamp::isDerived("sections", true));
  EXPECT_TRUE(SourceStamp::isDerived("html", true));
  for (const char* name : {"progress.bin", "progress.bin.tmp", "links.bin", "source.bin", "bookmarks.bin"}) {
    EXPECT_FALSE(SourceStamp::isDerived(name, false)) << name;
  }
  EXPECT_FALSE(SourceStamp::isDerived("book.bin", true));
  EXPECT_FALSE(SourceStamp::isDerived("plugins", true));
}

}  // namespace
