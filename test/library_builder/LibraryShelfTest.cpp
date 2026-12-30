#include <gtest/gtest.h>

#include "LibraryBuilder.h"
#include "LibraryIndexFile.h"
#include "LibraryShelf.h"

using namespace library;

namespace {
constexpr char FIRST[] = "/.crosspoint/profiles/0";
constexpr char OTHER[] = "/.crosspoint/profiles/123";
constexpr char BOOKS[] = "/.crosspoint/profiles/0/library.books";
constexpr char FILE_A[] = "/a.epub";
constexpr char FILE_B[] = "/Books/b.epub";
constexpr char STAGE[] = "/.crosspoint/tmp/transfer.epub";

class LibraryShelfTest : public ::testing::Test {
 protected:
  void SetUp() override {
    fake::reset();
    fake::add("/.crosspoint/profiles/0/settings.json");
    fake::add("/.crosspoint/profiles/123/settings.json");
    fake::add(FILE_A, "first");
    fake::add(FILE_B, "second");
    fake::add("/My Clippings.txt");
    fake::add("/.crosspoint/hidden.epub");
    fake::add("/.crosspoint/library.idx", "old global index");
  }

  void checkShelf(std::vector<std::string> expected) {
    BuildStats stats;
    ASSERT_TRUE(buildLibraryIndex("/", stats));
    ASSERT_FALSE(isLibraryIndexDirty());
    LibraryIndexFile index;
    ASSERT_TRUE(index.open(libraryIndexPath()));
    ASSERT_EQ(index.bookCount(), expected.size());
    std::sort(expected.begin(), expected.end());
    for (auto order : {SortOrder::TitleAsc, SortOrder::RecentAsc, SortOrder::AuthorAsc, SortOrder::TitleDesc,
                       SortOrder::RecentDesc, SortOrder::AuthorDesc}) {
      std::vector<std::string> shown;
      for (uint16_t i = 0; i < index.bookCount(); ++i) {
        ClixRecord record{};
        std::string path;
        ASSERT_TRUE(index.readRecord(index.ordinalForRow(order, i), record));
        ASSERT_TRUE(index.readPath(record, path));
        shown.push_back(path);
      }
      std::sort(shown.begin(), shown.end());
      EXPECT_EQ(shown, expected);
    }
  }
};
}  // namespace

TEST_F(LibraryShelfTest, UnaddressableFolderDoesNotBlockImportOrRebuild) {
  fake::add("/ Leading/ignored.txt");
  fake::add("/Trailing dot./ignored.txt");
  fake::openPathAliases = {{"/ Leading", "/Leading"}, {"/Trailing dot.", "/Trailing dot"}};
  ASSERT_TRUE(bindProfileLibrary(FIRST, FIRST, nullptr));
  checkShelf({FILE_A, FILE_B});
}

TEST_F(LibraryShelfTest, DeletionInvalidatesTheAffectedShelfEvenWhenInactive) {
  ASSERT_TRUE(bindProfileLibrary(OTHER, FIRST, nullptr));
  ASSERT_TRUE(setBookOnShelf(FILE_A, true));
  checkShelf({FILE_A});
  ASSERT_TRUE(bindProfileLibrary(FIRST, FIRST, nullptr));
  checkShelf({FILE_A, FILE_B});
  ASSERT_TRUE(Storage.remove(FILE_A));
  ASSERT_TRUE(LibraryShelf().update(FIRST, FILE_A, false));
  ASSERT_TRUE(LibraryShelf().update(OTHER, FILE_A, false));
  fake::add(FILE_A, "replacement");
  ASSERT_TRUE(setBookOnShelf(FILE_A, true));
  checkShelf({FILE_A, FILE_B});
  ASSERT_TRUE(bindProfileLibrary(OTHER, FIRST, nullptr));
  EXPECT_TRUE(isLibraryIndexDirty());
  checkShelf({});
}

TEST_F(LibraryShelfTest, FirstBootInAnotherProfileStillImportsOldBooksOnlyOnceForZero) {
  ASSERT_TRUE(bindProfileLibrary(OTHER, FIRST, nullptr));
  checkShelf({});
  fake::add("/new.epub");
  ASSERT_TRUE(setBookOnShelf("/new.epub", true));
  ASSERT_TRUE(isLibraryIndexDirty());
  checkShelf({"/new.epub"});
  ASSERT_TRUE(bindProfileLibrary(FIRST, FIRST, nullptr));
  checkShelf({FILE_A, FILE_B});
  ASSERT_TRUE(bindProfileLibrary(OTHER, FIRST, nullptr));
  checkShelf({"/new.epub"});
  EXPECT_EQ(fake::files.at("/.crosspoint/library.idx")->bytes.size(), 16u);
}

TEST_F(LibraryShelfTest, DeletedFirstProfileDoesNotGiveItsBooksToAnotherReader) {
  fake::add("/.crosspoint/profiles/0/deleted.id");
  ASSERT_TRUE(bindProfileLibrary(OTHER, nullptr, nullptr));
  checkShelf({});
  ASSERT_TRUE(setBookOnShelf(FILE_B, true));
  ASSERT_TRUE(bindProfileLibrary(OTHER, nullptr, nullptr));
  checkShelf({FILE_B});
  EXPECT_FALSE(Storage.exists(BOOKS));
  EXPECT_TRUE(Storage.exists(FILE_A));
}

TEST_F(LibraryShelfTest, AddingAndRemovingMembershipNeverChangesTheBookOrAnotherIndex) {
  ASSERT_TRUE(bindProfileLibrary(FIRST, FIRST, nullptr));
  checkShelf({FILE_A, FILE_B});
  const auto original = fake::files.at(FILE_B);
  const auto firstIndex = fake::files.at(libraryIndexPath());
  ASSERT_TRUE(bindProfileLibrary(OTHER, FIRST, nullptr));
  ASSERT_TRUE(setBookOnShelf(FILE_B, true));
  checkShelf({FILE_B});
  ASSERT_TRUE(setBookOnShelf(FILE_B, true));
  EXPECT_FALSE(isLibraryIndexDirty());
  ASSERT_TRUE(setBookOnShelf(FILE_B, false));
  checkShelf({});
  EXPECT_EQ(fake::files.at(FILE_B), original);
  ASSERT_TRUE(bindProfileLibrary(FIRST, FIRST, nullptr));
  EXPECT_EQ(fake::files.at(libraryIndexPath()), firstIndex);
  checkShelf({FILE_A, FILE_B});
}

TEST_F(LibraryShelfTest, DamagedMembershipCannotExposeTheFullCardOrReplacePreviousIndex) {
  ASSERT_TRUE(bindProfileLibrary(FIRST, FIRST, nullptr));
  ASSERT_TRUE(setBookOnShelf(FILE_A, false));
  checkShelf({FILE_B});
  const auto index = fake::files.at(libraryIndexPath());
  fake::files.at(BOOKS)->bytes.back() ^= 1;
  BuildStats stats;
  EXPECT_FALSE(buildLibraryIndex("/", stats));
  EXPECT_FALSE(setBookOnShelf(FILE_A, true));
  EXPECT_EQ(fake::files.at(libraryIndexPath()), index);
}

TEST_F(LibraryShelfTest, FailedWriteAndInterruptedReplacementRetainPreviousShelf) {
  ASSERT_TRUE(bindProfileLibrary(FIRST, FIRST, nullptr));
  fake::shortWrite = 0;
  EXPECT_FALSE(setBookOnShelf(FILE_A, false));
  fake::failRename = 0;
  EXPECT_FALSE(setBookOnShelf(FILE_B, false));
  ASSERT_TRUE(Storage.rename(BOOKS, "/.crosspoint/profiles/0/library.books.bak"));
  fake::add(BOOKS, "interrupted");
  fake::add("/later.epub");
  ASSERT_TRUE(bindProfileLibrary(FIRST, FIRST, nullptr));
  checkShelf({FILE_A, FILE_B});
  fake::failExistsPath = BOOKS;
  EXPECT_FALSE(bindProfileLibrary(FIRST, FIRST, nullptr));
}

TEST_F(LibraryShelfTest, FailedInitialScanDoesNotPublishHalfAShelf) {
  fake::directoryErrorPath = "/Books";
  EXPECT_FALSE(bindProfileLibrary(FIRST, FIRST, nullptr));
  EXPECT_FALSE(Storage.exists(BOOKS));
  fake::directoryErrorPath.clear();
  fake::failAlloc = 0;
  EXPECT_FALSE(bindProfileLibrary(FIRST, FIRST, nullptr));
  EXPECT_FALSE(Storage.exists(BOOKS));
  ASSERT_TRUE(bindProfileLibrary(FIRST, FIRST, nullptr));
  checkShelf({FILE_A, FILE_B});
}

TEST_F(LibraryShelfTest, DuplicateDownloadKeepsOriginalAndRejectsSameNameWithDifferentBytes) {
  const std::string content(5000, 'x');
  fake::add(STAGE, content, 19);
  ASSERT_EQ(installDownload(STAGE, "/new.epub", nullptr), DownloadInstall::Added);
  const auto original = fake::files.at("/new.epub");
  fake::add(STAGE, content, 21);
  EXPECT_EQ(installDownload(STAGE, "/new.epub", nullptr), DownloadInstall::Reused);
  fake::files.at(STAGE)->bytes.back() = 'y';
  EXPECT_EQ(installDownload(STAGE, "/new.epub", nullptr), DownloadInstall::Conflict);
  fake::add(STAGE, "other");
  EXPECT_EQ(installDownload(STAGE, "/new.epub", nullptr), DownloadInstall::Conflict);
  EXPECT_EQ(original, fake::files.at("/new.epub"));
  EXPECT_EQ(original->time, 19u);
}

TEST_F(LibraryShelfTest, RenameMovesOnlyExistingMembershipAndPersistsAcrossBoot) {
  ASSERT_TRUE(bindProfileLibrary(FIRST, FIRST, nullptr));
  ASSERT_TRUE(setBookOnShelf(FILE_B, false));
  ASSERT_TRUE(Storage.rename(FILE_A, "/renamed.epub"));
  ASSERT_TRUE(LibraryShelf().renameBook(FIRST, FILE_A, "/renamed.epub"));
  ASSERT_TRUE(Storage.rename(FILE_B, "/outside.epub"));
  ASSERT_TRUE(LibraryShelf().renameBook(FIRST, FILE_B, "/outside.epub"));
  ASSERT_TRUE(bindProfileLibrary(FIRST, FIRST, nullptr));
  EXPECT_TRUE(isLibraryIndexDirty());
  checkShelf({"/renamed.epub"});
}

TEST_F(LibraryShelfTest, ResolveFatAliasesBeforeCheckingForConflictsOrSaving) {
  fake::openPathAliases["/books"] = "/Books";
  fake::openPathAliases["/Books/B.EPUB"] = FILE_B;
  std::string alias = "/books/B.EPUB";
  ASSERT_TRUE(resolveDownloadPath(alias));
  EXPECT_EQ(alias, FILE_B);
  ASSERT_TRUE(bindProfileLibrary(OTHER, FIRST, nullptr));
  ASSERT_TRUE(setBookOnShelf(alias, true));
  checkShelf({FILE_B});
  std::string fresh = "/books/new.epub";
  ASSERT_TRUE(resolveDownloadPath(fresh));
  EXPECT_EQ(fresh, "/Books/new.epub");
  EXPECT_TRUE(fitsLibraryIndex("/1/2/3/4/5/b.epub"));
  EXPECT_FALSE(setBookOnShelf("/1/2/3/4/5/6/b.epub", true));
  EXPECT_FALSE(fitsLibraryIndex("/" + std::string(256, 'x') + ".epub"));
}

TEST_F(LibraryShelfTest, CompleteScanReleasesDeletedPathsButFailedAndPartialScansDoNot) {
  ASSERT_TRUE(bindProfileLibrary(FIRST, FIRST, nullptr));
  checkShelf({FILE_A, FILE_B});
  fake::files.erase(FILE_B);
  BuildStats stats;
  fake::directoryErrorPath = "/Books";
  EXPECT_FALSE(buildLibraryIndex("/", stats));
  fake::directoryErrorPath.clear();
  LibraryShelf shelf;
  ASSERT_TRUE(shelf.load(FIRST));
  EXPECT_TRUE(shelf.contains(FILE_B));
  ASSERT_TRUE(buildLibraryIndex("/Books", stats));
  ASSERT_TRUE(shelf.load(FIRST));
  EXPECT_TRUE(shelf.contains(FILE_A));
  EXPECT_TRUE(shelf.contains(FILE_B));
  checkShelf({FILE_A});
  ASSERT_TRUE(shelf.load(FIRST));
  EXPECT_FALSE(shelf.contains(FILE_B));
  fake::add(FILE_B, "replacement");
  checkShelf({FILE_A});
}

TEST_F(LibraryShelfTest, FailedNameReadNeverCommitsAnIncompleteImportOrPrunesMembership) {
  fake::failNamePath = "/Books";
  EXPECT_FALSE(bindProfileLibrary(FIRST, FIRST, nullptr));
  EXPECT_FALSE(Storage.exists(BOOKS));
  fake::failNamePath.clear();
  ASSERT_TRUE(bindProfileLibrary(FIRST, FIRST, nullptr));
  checkShelf({FILE_A, FILE_B});
  fake::failNamePath = FILE_B;
  BuildStats stats;
  EXPECT_FALSE(buildLibraryIndex("/", stats));
  fake::failNamePath = BOOKS;
  fake::failExistsPath = BOOKS;
  EXPECT_FALSE(bindProfileLibrary(FIRST, FIRST, nullptr));
  fake::failNamePath.clear();
  checkShelf({FILE_A, FILE_B});
}

TEST_F(LibraryShelfTest, SilentDirectoryInterruptionBeforeLaterEntriesCannotCommit) {
  fake::add("/Books/c.epub");
  fake::interruptedEntry = FILE_B;
  EXPECT_FALSE(bindProfileLibrary(FIRST, FIRST, nullptr));
  EXPECT_FALSE(Storage.exists(BOOKS));
  fake::interruptedEntry.clear();
  ASSERT_TRUE(bindProfileLibrary(FIRST, FIRST, nullptr));
  checkShelf({FILE_A, FILE_B, "/Books/c.epub"});
  fake::interruptedEntry = FILE_B;
  BuildStats stats;
  EXPECT_FALSE(buildLibraryIndex("/", stats));
  fake::interruptedEntry.clear();
  checkShelf({FILE_A, FILE_B, "/Books/c.epub"});
}
