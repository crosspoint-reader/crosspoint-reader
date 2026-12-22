#include <CrossPointState.h>
#include <Epub.h>
#include <HalStorage.h>
#include <LibraryBuilder.h>
#include <RecentBooksStore.h>
#include <Xtc.h>
#include <gtest/gtest.h>
#include <util/BookCacheUtils.h>
#include <util/BookmarkUtil.h>

#include <functional>
#include <map>
#include <string>
#include <vector>

namespace {
constexpr char FROM[] = "/Books/old.epub";
constexpr char TO[] = "/Read/new.epub";

std::string clippingsOf(const std::string& book) {
  return "/.crosspoint/clippings/epub_" + std::to_string(std::hash<std::string>{}(book)) + ".bin";
}
std::string cacheOf(const std::string& book) { return Epub::makeCachePath(book, "/.crosspoint", book); }

std::map<std::string, std::string> contents() {
  std::map<std::string, std::string> all;
  for (const auto& [path, node] : fake::files) {
    if (!node->directory) all[path] = std::string(node->bytes.begin(), node->bytes.end());
  }
  return all;
}
std::string read(const std::string& path) {
  const auto all = contents();
  const auto found = all.find(path);
  return found == all.end() ? "<missing>" : found->second;
}
}  // namespace

class MoveBook : public testing::Test {
 protected:
  void SetUp() override {
    fake::reset();
    library::dirty = false;
    Storage.mkdir("/Read");
    addBook(FROM, "moved");
    while (!RECENT_BOOKS.getBooks().empty()) RECENT_BOOKS.removeByPath(RECENT_BOOKS.getBooks().front().path);
    RECENT_BOOKS.addBook(FROM, "Title", "Author", cacheOf(FROM) + "/thumb.bmp");
    APP_STATE.openEpubPath = FROM;
  }

  static void addBook(const std::string& book, const std::string& tag) {
    fake::add(book, tag + " text", 7);
    Storage.mkdir(cacheOf(book).c_str());
    fake::add(cacheOf(book) + "/progress.bin", tag + " progress");
    Storage.mkdir((cacheOf(book) + "/sections").c_str());
    fake::add(cacheOf(book) + "/sections/0.bin", tag + " layout");
    fake::add(BookmarkUtil::getBookmarkPath(book), tag + " bookmarks");
    fake::add(clippingsOf(book), tag + " clippings");
    for (const char* suffix : {".key", ".rights", ".meta.json"}) fake::add(book + suffix, tag + suffix);
  }

  static void expectMoved(const std::string& to) {
    EXPECT_EQ(read(to), "moved text");
    EXPECT_EQ(read(cacheOf(to) + "/progress.bin"), "moved progress");
    // Sections hold image paths inside the old cache folder.
    EXPECT_EQ(read(cacheOf(to) + "/sections/0.bin"), "<missing>");
    EXPECT_EQ(read(BookmarkUtil::getBookmarkPath(to)), "moved bookmarks");
    EXPECT_EQ(read(clippingsOf(to)), "moved clippings");
    for (const char* suffix : {".key", ".rights", ".meta.json"}) {
      EXPECT_EQ(read(to + suffix), std::string("moved") + suffix);
      EXPECT_EQ(read(std::string(FROM) + suffix), "<missing>");
    }
    EXPECT_EQ(read(FROM), "<missing>");
    EXPECT_EQ(read(BookmarkUtil::getBookmarkPath(FROM)), "<missing>");
    ASSERT_EQ(RECENT_BOOKS.getCount(), 1);
    EXPECT_EQ(RECENT_BOOKS.getBooks()[0].path, to);
    EXPECT_EQ(RECENT_BOOKS.getBooks()[0].coverBmpPath, cacheOf(to) + "/thumb.bmp");
    EXPECT_EQ(APP_STATE.openEpubPath, to);
    EXPECT_TRUE(library::dirty);
  }

  static void expectRefused(const std::map<std::string, std::string>& before) {
    EXPECT_EQ(contents(), before);
    EXPECT_EQ(RECENT_BOOKS.getBooks()[0].path, FROM);
    EXPECT_EQ(APP_STATE.openEpubPath, FROM);
    EXPECT_FALSE(library::dirty);
  }
};

TEST_F(MoveBook, TakesAllSavedData) {
  ASSERT_TRUE(moveBookWithState(FROM, TO));
  expectMoved(TO);
}

TEST_F(MoveBook, KeepsProgressWhenRenameChangesTheFileDate) {
  fake::renameResetsTime = true;
  ASSERT_TRUE(moveBookWithState(FROM, TO));
  expectMoved(TO);
}

TEST_F(MoveBook, EveryFailedRenameRestoresTheBook) {
  const auto before = contents();
  // Five state files, the clippings, then the book.
  for (int step = 0; step < 7; ++step) {
    fake::failRename = step;
    EXPECT_FALSE(moveBookWithState(FROM, TO)) << step;
    expectRefused(before);
  }
  fake::failRename = -1;
  ASSERT_TRUE(moveBookWithState(FROM, TO));
  expectMoved(TO);
}

TEST_F(MoveBook, RefusesToOverwriteLeftoverData) {
  const std::vector<std::string> leftovers = {
      TO,
      std::string(TO) + ".key",
      std::string(TO) + ".rights",
      std::string(TO) + ".meta.json",
      BookmarkUtil::getBookmarkPath(TO),
      clippingsOf(TO),
      Epub::makeCachePath(TO, "/.crosspoint", FROM),
      Epub::pathOnlyCachePath(TO, "/.crosspoint"),
  };
  for (const auto& leftover : leftovers) {
    fake::add(leftover, "leftover");
    const auto before = contents();
    EXPECT_FALSE(moveBookWithState(FROM, TO)) << leftover;
    expectRefused(before);
    Storage.remove(leftover.c_str());
  }
}

TEST_F(MoveBook, SecondNameOfTheSameFileNeverDeletesTheBook) {
  // Without sidecar files or bookmarks, no saved-data conflict stops the move.
  for (const char* suffix : {".key", ".rights", ".meta.json"}) Storage.remove((std::string(FROM) + suffix).c_str());
  Storage.remove(BookmarkUtil::getBookmarkPath(FROM).c_str());
  const auto before = contents();
  for (const char* name : {"/Books/\u00d6ld.epub", "/Books/old.epub.", "/Books/OLD~1.EPU"}) {
    fake::openPathAliases[name] = FROM;
    EXPECT_FALSE(moveBookWithState(FROM, name, true));
    EXPECT_FALSE(moveBookWithState(FROM, name));
    expectRefused(before);
  }
}

TEST_F(MoveBook, UnreadableBookKeepsItsProgress) {
  const auto before = contents();
  fake::openPathAliases[FROM] = "/unreadable";
  EXPECT_FALSE(moveBookWithState(FROM, TO));
  EXPECT_FALSE(moveBookWithState(FROM, TO, true));
  expectRefused(before);
}

TEST_F(MoveBook, ReplaceDropsTheOldBookAndItsRecentEntry) {
  addBook(TO, "replaced");
  RECENT_BOOKS.addBook(TO, "Replaced", "", "");
  // Bookmarks and key files of the replaced book are not deleted for the user.
  const auto before = contents();
  EXPECT_FALSE(moveBookWithState(FROM, TO, true));
  EXPECT_EQ(contents(), before);

  for (const char* suffix : {".key", ".rights", ".meta.json"}) Storage.remove((std::string(TO) + suffix).c_str());
  Storage.remove(BookmarkUtil::getBookmarkPath(TO).c_str());
  ASSERT_TRUE(moveBookWithState(FROM, TO, true));
  expectMoved(TO);
}

TEST_F(MoveBook, ExtensionChangeLeavesSavedDataForRenamingBack) {
  ASSERT_TRUE(moveBookWithState(FROM, "/Books/old.bak"));
  EXPECT_EQ(read(cacheOf(FROM)), "<missing>");
  EXPECT_EQ(read(std::string(FROM) + ".key"), "moved.key");
  EXPECT_EQ(RECENT_BOOKS.getBooks()[0].path, FROM);
  ASSERT_TRUE(moveBookWithState("/Books/old.bak", FROM));
  EXPECT_EQ(read(cacheOf(FROM) + "/progress.bin"), "moved progress");
  EXPECT_EQ(read(clippingsOf(FROM)), "moved clippings");
}

TEST_F(MoveBook, SharedBookmarkFileStaysInPlace) {
  // Both paths map to the bookmark file "Books_old.json".
  ASSERT_TRUE(moveBookWithState(FROM, "/Books_old.epub"));
  EXPECT_EQ(read(BookmarkUtil::getBookmarkPath(FROM)), "moved bookmarks");
}

TEST_F(MoveBook, OneFailedOpenNeverLosesCurrentProgress) {
  const std::string older = Epub::pathOnlyCachePath(FROM, "/.crosspoint");
  Storage.mkdir(older.c_str());
  fake::add(older + "/progress.bin", "older progress");
  const auto before = contents();
  int moved = 0;
  for (int step = 0; moved == 0 || fake::failureTriggered; ++step) {
    ASSERT_LT(step, 50);
    SetUp();
    Storage.mkdir(older.c_str());
    fake::add(older + "/progress.bin", "older progress");
    fake::failOpen = step;
    const bool ok = moveBookWithState(FROM, TO);
    fake::failOpen = -1;
    if (!ok) {
      EXPECT_EQ(contents(), before) << step;
      continue;
    }
    ++moved;
    EXPECT_EQ(read(Epub::findCachePath(TO, "/.crosspoint") + "/progress.bin"), "moved progress") << step;
  }
}

TEST_F(MoveBook, FolderNeverMovesIntoItself) {
  const auto before = contents();
  fake::openPathAliases["/BOOKS~1"] = "/Books";
  for (const char* to : {"/Books/Old", "/Books/old.epub/x", "/BOOKS~1/Old"}) {
    EXPECT_FALSE(moveBookWithState("/Books", to)) << to;
    expectRefused(before);
  }
  EXPECT_FALSE(moveBookWithState("/Books", FROM, true));
  expectRefused(before);
  EXPECT_TRUE(moveBookWithState("/Books", "/Read/Books"));
  EXPECT_EQ(read("/Read/Books/old.epub"), "moved text");
}

TEST_F(MoveBook, FailedReplaceKeepsTheSource) {
  const auto source = contents();
  for (int step = 0; step < 7; ++step) {
    fake::add(TO, "replaced");
    fake::failRename = step;
    EXPECT_FALSE(moveBookWithState(FROM, TO, true)) << step;
    expectRefused(source);
  }
}

TEST_F(MoveBook, ReplaceDropsAnOlderCacheOfTheTarget) {
  fake::add(TO, "replaced");
  for (const std::string& cache : {cacheOf(TO), Epub::pathOnlyCachePath(TO, "/.crosspoint")}) {
    Storage.mkdir(cache.c_str());
    fake::add(cache + "/progress.bin", "replaced progress");
  }
  ASSERT_TRUE(moveBookWithState(FROM, TO, true));
  expectMoved(TO);
}

TEST_F(MoveBook, CurrentProgressWinsOverCacheOfADeletedBook) {
  // The key that the exFAT rename below will produce.
  fake::add(TO, "moved text", 0x5021);
  const std::string leftover = cacheOf(TO);
  Storage.remove(TO);
  Storage.mkdir(leftover.c_str());
  fake::add(leftover + "/progress.bin", "leftover");
  fake::renameResetsTime = true;
  ASSERT_TRUE(moveBookWithState(FROM, TO));
  expectMoved(TO);
}

TEST_F(MoveBook, XtcTakesItsCache) {
  const std::string from = "/Books/comic.xtc";
  const std::string to = "/Read/comic.xtc";
  fake::add(from);
  Storage.mkdir(Xtc(from, "/.crosspoint").getCachePath().c_str());
  fake::add(Xtc(from, "/.crosspoint").getCachePath() + "/progress.bin", "page");
  // An XTC key has no size or date, so both books use the same target folder.
  fake::add(to, "replaced");
  Storage.mkdir(Xtc(to, "/.crosspoint").getCachePath().c_str());
  fake::add(Xtc(to, "/.crosspoint").getCachePath() + "/progress.bin", "replaced page");
  ASSERT_TRUE(moveBookWithState(from, to, true));
  EXPECT_EQ(read(Xtc(to, "/.crosspoint").getCachePath() + "/progress.bin"), "page");
}

TEST_F(MoveBook, OtherFilesMoveAlone) {
  fake::add("/notes.pdf", "pdf");
  fake::add("/notes.pdf.key", "key");
  ASSERT_TRUE(moveBookWithState("/notes.pdf", "/Read/notes.pdf"));
  EXPECT_EQ(read("/Read/notes.pdf"), "pdf");
  EXPECT_EQ(read("/notes.pdf.key"), "key");
  EXPECT_FALSE(library::dirty);
}
