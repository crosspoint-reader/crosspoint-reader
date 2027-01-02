#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <map>
#include <numeric>
#include <optional>
#include <string>
#include <vector>

#include "Epub.h"
#include "LibraryBuilder.h"
#include "LibraryIndexFile.h"
#include "LibraryText.h"

using namespace library;

namespace {

constexpr char INDEX[] = "/.crosspoint/library.idx";
constexpr char BACKUP[] = "/.crosspoint/library.bak";

std::string numbered(const char* prefix, const unsigned value) {
  char text[32];
  std::snprintf(text, sizeof(text), "%s%04u", prefix, value);
  return text;
}

std::string pathAt(LibraryIndexFile& index, const SortOrder order, const uint16_t row) {
  const uint16_t ordinal = index.ordinalForRow(order, row);
  if (ordinal == 0xFFFF) return {};
  ClixRecord record{};
  if (!index.readRecord(ordinal, record)) return {};
  std::string path;
  return index.readPath(record, path) ? path : std::string();
}

class LibraryBuilderTest : public ::testing::Test {
 protected:
  BuildStats stats;

  void SetUp() override {
    fake::reset();
    bookMetadata.clear();
    fake::add("/a.epub");
    fake::add("/b.epub");
  }

  void initial() { ASSERT_TRUE(buildLibraryIndex("/", stats, true)); }
};

}  // namespace

TEST(LibraryBookFileTest, AcceptsBookFilesTheWalkLists) {
  EXPECT_TRUE(isLibraryBookFile("book.epub"));
  EXPECT_TRUE(isLibraryBookFile("/Books/book.epub"));
  EXPECT_TRUE(isLibraryBookFile("/notes.txt"));
  EXPECT_TRUE(isLibraryBookFile("/a/b/c/readme.md"));
  EXPECT_TRUE(isLibraryBookFile("/Comics/issue.xtc"));
  EXPECT_TRUE(isLibraryBookFile("/Comics/issue.xtch"));
  EXPECT_TRUE(isLibraryBookFile("/Books/./book.epub"));
}

TEST(LibraryBookFileTest, RejectsOtherFilesAndHiddenNames) {
  EXPECT_FALSE(isLibraryBookFile(""));
  EXPECT_FALSE(isLibraryBookFile("/Books/book.pdf"));
  EXPECT_FALSE(isLibraryBookFile("/Books/book.epub.part"));
  EXPECT_FALSE(isLibraryBookFile("/.crosspoint/library.dirty"));
  EXPECT_FALSE(isLibraryBookFile("/.crosspoint/plugins/foo/README.md"));
  EXPECT_FALSE(isLibraryBookFile("/.plugins/foo/notes.txt"));
  EXPECT_FALSE(isLibraryBookFile("/Books/.hidden/book.epub"));
  EXPECT_FALSE(isLibraryBookFile("/Books/._book.epub"));
  EXPECT_FALSE(isLibraryBookFile("._book.epub"));
}

TEST(LibraryBookFileTest, RejectsGeneratedTextFilesOnlyAtRoot) {
  for (const auto* name : {"My Clippings.txt", "crash_report.txt", "MY CLIPPINGS.TXT", "CRASH_REPORT.TXT"}) {
    for (const auto* root : {"", "/", "//", "./", "/./", "/.//./"}) {
      EXPECT_FALSE(isLibraryBookFile(std::string(root) + name));
    }
    EXPECT_TRUE(isLibraryBookFile(std::string("/Books/") + name));
    EXPECT_TRUE(isLibraryBookFile(std::string("Books/./") + name));
  }
  EXPECT_TRUE(isLibraryBookFile("/My Clippings.txt.epub"));
  EXPECT_TRUE(isLibraryBookFile("/old_crash_report.txt"));
  EXPECT_TRUE(isLibraryBookFile("/notes.txt"));
  EXPECT_TRUE(isLibraryBookFile("/My Clippings.txt/book.epub"));
  EXPECT_TRUE(isLibraryBookFile("/Not My Clippings.txt"));
}

TEST_F(LibraryBuilderTest, SkipsGeneratedTextFilesOnlyAtRoot) {
  fake::add("/My Clippings.txt");
  fake::add("/crash_report.txt");
  fake::add("/Books/My Clippings.txt");
  fake::add("/Books/crash_report.txt");
  fake::add("/notes.txt");

  initial();

  LibraryIndexFile index;
  ASSERT_TRUE(index.open(INDEX));
  ASSERT_EQ(index.bookCount(), 5u);
  std::vector<std::string> actual;
  for (uint16_t row = 0; row < index.bookCount(); row++) {
    actual.push_back(pathAt(index, SortOrder::TitleAsc, row));
  }
  std::sort(actual.begin(), actual.end());
  const std::vector<std::string> expected = {"/Books/My Clippings.txt", "/Books/crash_report.txt", "/a.epub", "/b.epub",
                                             "/notes.txt"};
  EXPECT_EQ(actual, expected);
}

TEST_F(LibraryBuilderTest, ScansDirectoriesNamedLikeGeneratedTextFiles) {
  fake::add("/My Clippings.txt/book.epub");
  fake::add("/crash_report.txt/book.epub");

  initial();

  LibraryIndexFile index;
  ASSERT_TRUE(index.open(INDEX));
  ASSERT_EQ(index.bookCount(), 4u);
  std::vector<std::string> actual;
  for (uint16_t row = 0; row < index.bookCount(); row++) {
    actual.push_back(pathAt(index, SortOrder::TitleAsc, row));
  }
  std::sort(actual.begin(), actual.end());
  const std::vector<std::string> expected = {"/My Clippings.txt/book.epub", "/a.epub", "/b.epub",
                                             "/crash_report.txt/book.epub"};
  EXPECT_EQ(actual, expected);
}

TEST(LibraryBookFileTest, RejectsSystemFoldersWithoutHidingOrdinaryTextBooks) {
  EXPECT_FALSE(isLibraryBookFile("/XTCache/fontPos.txt"));
  EXPECT_FALSE(isLibraryBookFile("/Backup/XTCache/epub/book/language.txt"));
  EXPECT_FALSE(isLibraryBookFile("/System Volume Information/notes.txt"));
  EXPECT_TRUE(isLibraryBookFile("/fontPos.txt"));
  EXPECT_TRUE(isLibraryBookFile("/language.txt"));
  EXPECT_TRUE(isLibraryBookFile("/XTCacheArchive/book.txt"));
}

TEST_F(LibraryBuilderTest, SkipsSystemFolderContents) {
  fake::add("/XTCache/fontPos.txt");
  fake::add("/XTCache/epub/book/language.txt");
  fake::add("/System Volume Information/notes.txt");
  fake::add("/fontPos.txt");
  fake::add("/language.txt");
  fake::add("/XTCacheArchive/book.txt");

  initial();

  LibraryIndexFile index;
  ASSERT_TRUE(index.open(INDEX));
  EXPECT_EQ(index.header().bookCount, 5u);
  EXPECT_EQ(fake::directoryEntriesByPath["/XTCache/fontPos.txt"], 0u);
  EXPECT_EQ(fake::directoryEntriesByPath["/XTCache/epub"], 0u);
  EXPECT_EQ(fake::directoryEntriesByPath["/System Volume Information/notes.txt"], 0u);
}

TEST(LibraryBookFileTest, RejectsResourceRootsButNotNestedNamesOrSubstrings) {
  for (const auto* root : {"fonts", "dictionaries", "plugins", "sleep", "sleep-overlay"}) {
    const std::string path = std::string("/") + root;
    EXPECT_FALSE(isLibraryBookFile(path + "/LICENSE.txt")) << path;
    EXPECT_FALSE(isLibraryBookFile(path + "/nested/book.epub")) << path;
    EXPECT_FALSE(isLibraryBookFile("/./" + path + "/README.md")) << path;
    EXPECT_TRUE(isLibraryBookFile(path + "-books/book.epub")) << path;
    EXPECT_TRUE(isLibraryBookFile(std::string("/books-") + root + "/book.epub")) << path;
    EXPECT_TRUE(isLibraryBookFile(std::string("/books-") + root + "-archive/book.epub")) << path;
    EXPECT_TRUE(isLibraryBookFile("/Books" + path + "/book.txt")) << path;
    EXPECT_TRUE(isLibraryBookFile(path + ".txt")) << path;
  }
  EXPECT_FALSE(isLibraryBookFile("/FoNtS/family/LICENSE.TXT"));
  EXPECT_FALSE(isLibraryBookFile("/DICTIONARIES/nested/book.epub"));
}

TEST(LibraryBookFileTest, ResourceRootsUseAsciiCaseInsensitiveMatching) {
  for (const auto* name : {"FoNtS", "DiCtIoNaRiEs", "PlUgInS", "SlEeP", "SlEeP-OvErLaY"}) {
    const std::string root = std::string("/") + name;
    EXPECT_FALSE(isLibraryBookFile(root + "/book.epub")) << root;
    EXPECT_TRUE(isLibraryBookFile("/books" + root + "/book.epub")) << root;
    EXPECT_TRUE(isLibraryBookFile(root + "-books/book.epub")) << root;
  }
  EXPECT_TRUE(isLibraryBookFile("/f\xC3\xB6nt/book.epub"));
  EXPECT_TRUE(isLibraryBookFile("/font\xC5\xBF/book.epub"));
}

TEST_F(LibraryBuilderTest, ScansNestedSkippedNamesAndRootSubstringNames) {
  std::vector<std::string> expected = {"/a.epub", "/b.epub"};
  expected.reserve(expected.size() + 5 * 4);
  for (const auto* name : {"fonts", "dictionaries", "plugins", "sleep", "sleep-overlay"}) {
    expected.push_back(std::string("/books/") + name + "/nested/book.epub");
    expected.push_back(std::string("/") + name + "-books/nested/book.epub");
    expected.push_back(std::string("/books-") + name + "/nested/book.epub");
    expected.push_back(std::string("/books-") + name + "-archive/nested/book.epub");
  }
  for (const auto& path : expected) fake::add(path);

  initial();

  LibraryIndexFile index;
  ASSERT_TRUE(index.open(INDEX));
  ASSERT_EQ(index.bookCount(), expected.size());
  std::vector<std::string> actual;
  actual.reserve(index.bookCount());
  for (uint16_t row = 0; row < index.bookCount(); row++) {
    actual.push_back(pathAt(index, SortOrder::TitleAsc, row));
  }
  std::sort(actual.begin(), actual.end());
  std::sort(expected.begin(), expected.end());
  EXPECT_EQ(actual, expected);
  for (const auto& path : expected) {
    EXPECT_GT(fake::directoryEntriesByPath[path], 0u) << path;
  }
}

TEST_F(LibraryBuilderTest, PrunesResourceRootsWithoutScanningTheirContents) {
  std::vector<std::string> expected = {"/a.epub", "/b.epub"};
  expected.reserve(expected.size() + 6 * 3);
  for (const auto* root : {"fonts", "dictionaries", "plugins", "sleep", "sleep-overlay", "FoNtS"}) {
    const std::string path = std::string("/") + root;
    fake::add(path + "/LICENSE.txt");
    fake::add(path + "/nested/book.epub");
    expected.push_back(path + "-books/book.epub");
    expected.push_back("/Books" + path + "/book.txt");
    expected.push_back(path + ".txt");
  }
  for (const auto& path : expected) fake::add(path);

  initial();

  LibraryIndexFile index;
  ASSERT_TRUE(index.open(INDEX));
  ASSERT_EQ(index.bookCount(), expected.size());
  std::vector<std::string> actual;
  actual.reserve(index.bookCount());
  for (uint16_t row = 0; row < index.bookCount(); row++) {
    actual.push_back(pathAt(index, SortOrder::TitleAsc, row));
  }
  std::sort(actual.begin(), actual.end());
  std::sort(expected.begin(), expected.end());
  EXPECT_EQ(actual, expected);
  for (const auto* root : {"fonts", "dictionaries", "plugins", "sleep", "sleep-overlay", "FoNtS"}) {
    const std::string path = std::string("/") + root;
    EXPECT_EQ(fake::directoryEntriesByPath[path + "/LICENSE.txt"], 0u) << path;
    EXPECT_EQ(fake::directoryEntriesByPath[path + "/nested"], 0u) << path;
    EXPECT_EQ(fake::directoryEntriesByPath[path + "/nested/book.epub"], 0u) << path;
  }
}

TEST_F(LibraryBuilderTest, RootAliasesApplyTheSameResourceExclusions) {
  for (const auto* alias : {"/", "//", "///", "/./", "/.//./", ".", "./", ".//."}) {
    SCOPED_TRACE(alias);
    fake::reset();
    EXPECT_TRUE(isLibraryBookFile(std::string(alias) + "/books/sleep/book.epub"));
    EXPECT_TRUE(isLibraryBookFile(std::string(alias) + "/sleep-books/book.epub"));
    EXPECT_FALSE(isLibraryBookFile(std::string(alias) + "/books/.hidden/book.epub"));
    fake::add("/books/sleep/book.epub");
    fake::add("/sleep-books/book.epub");
    for (const auto* name : {"fonts", "dictionaries", "plugins", "sleep", "sleep-overlay"}) {
      const std::string root = std::string("/") + name;
      fake::add(root + "/LICENSE.txt");
      fake::add(root + "/nested/book.epub");
      EXPECT_FALSE(isLibraryBookFile(std::string(alias) + "/" + name + "/LICENSE.txt"));
    }

    ASSERT_TRUE(buildLibraryIndex(alias, stats));

    LibraryIndexFile index;
    ASSERT_TRUE(index.open(INDEX));
    ASSERT_EQ(index.bookCount(), 2u);
    std::vector<std::string> actual;
    actual.reserve(index.bookCount());
    for (uint16_t row = 0; row < index.bookCount(); row++) {
      actual.push_back(pathAt(index, SortOrder::TitleAsc, row));
    }
    std::sort(actual.begin(), actual.end());
    EXPECT_EQ(actual, (std::vector<std::string>{"/books/sleep/book.epub", "/sleep-books/book.epub"}));
    for (const auto* name : {"fonts", "dictionaries", "plugins", "sleep", "sleep-overlay"}) {
      const std::string root = std::string("/") + name;
      EXPECT_EQ(fake::directoryEntriesByPath[root + "/LICENSE.txt"], 0u);
      EXPECT_EQ(fake::directoryEntriesByPath[root + "/nested"], 0u);
    }
  }
}

TEST_F(LibraryBuilderTest, SubRootScansSkipResourceFoldersAndTheirDescendants) {
  for (const auto* name : {"fonts", "dictionaries", "plugins", "sleep", "sleep-overlay", "FoNtS"}) {
    const std::string root = std::string("/") + name;
    for (const auto* alias : {"", "/", "/./"}) {
      for (const auto* suffix : {"", "/nested"}) {
        const std::string scanRoot = std::string(alias) + root + suffix;
        SCOPED_TRACE(scanRoot);
        fake::reset();
        fake::add(root + "/book.epub");
        fake::add(root + "/nested/book.txt");
        EXPECT_FALSE(isLibraryBookFile(scanRoot + "/book.epub"));

        ASSERT_TRUE(buildLibraryIndex(scanRoot.c_str(), stats));

        LibraryIndexFile index;
        ASSERT_TRUE(index.open(INDEX));
        EXPECT_EQ(index.bookCount(), 0u);
        EXPECT_EQ(fake::directoryEntriesByPath[root + "/book.epub"], 0u);
        EXPECT_EQ(fake::directoryEntriesByPath[root + "/nested"], 0u);
        EXPECT_EQ(fake::directoryEntriesByPath[root + "/nested/book.txt"], 0u);
      }
    }
  }
}

TEST_F(LibraryBuilderTest, SubRootScansKeepNestedAndSubstringResourceNames) {
  for (const auto* scanRoot : {"/books", "/books/fonts", "/sleep-books", "/books-sleep"}) {
    SCOPED_TRACE(scanRoot);
    fake::reset();
    const std::string bookPath = std::string(scanRoot) + "/sleep/book.epub";
    fake::add(bookPath);
    EXPECT_TRUE(isLibraryBookFile(bookPath));

    ASSERT_TRUE(buildLibraryIndex(scanRoot, stats));

    LibraryIndexFile index;
    ASSERT_TRUE(index.open(INDEX));
    ASSERT_EQ(index.bookCount(), 1u);
    EXPECT_EQ(pathAt(index, SortOrder::TitleAsc, 0), bookPath);
    EXPECT_GT(fake::directoryEntriesByPath[bookPath], 0u);
  }
}

TEST_F(LibraryBuilderTest, XtcTitleAndAuthorComeFromTheFile) {
  fake::add("/Comics/one.xtc");
  fake::add("/Comics/two.xtch");
  bookMetadata["/Comics/one.xtc"] = {"Go Problems", "Cho Chikun", true};
  bookMetadata["/Comics/two.xtch"] = {"Sakata no Go", "Sakata Eio", true};
  initial();

  LibraryIndexFile index;
  ASSERT_TRUE(index.open(INDEX));
  ASSERT_EQ(index.header().bookCount, 4u);
  bool sawXtc = false;
  bool sawXtch = false;
  for (uint16_t ordinal = 0; ordinal < index.header().bookCount; ordinal++) {
    ClixRecord record{};
    std::string path;
    std::string title;
    std::string author;
    ASSERT_TRUE(index.readRecord(ordinal, record));
    ASSERT_TRUE(index.readPath(record, path));
    if (path != "/Comics/one.xtc" && path != "/Comics/two.xtch") continue;
    ASSERT_TRUE(index.readTitle(record, title));
    ASSERT_TRUE(index.readAuthor(record, author));
    EXPECT_EQ(title, bookMetadata[path].title);
    EXPECT_EQ(author, bookMetadata[path].author);
    (path == "/Comics/one.xtc" ? sawXtc : sawXtch) = true;
  }
  EXPECT_TRUE(sawXtc);
  EXPECT_TRUE(sawXtch);
}

TEST_F(LibraryBuilderTest, UnchangedRebuildReusesMetadataAndDoesNotReplaceIndex) {
  initial();
  const auto old = fake::files[INDEX]->bytes;
  fake::parses = 0;

  ASSERT_TRUE(buildLibraryIndex("/", stats, true));

  EXPECT_EQ(fake::parses, 0u);
  EXPECT_EQ(stats.parsed, 0);
  EXPECT_EQ(stats.metadataReused, 2);
  EXPECT_FALSE(stats.indexReplaced);
  EXPECT_EQ(fake::files[INDEX]->bytes, old);
}

TEST_F(LibraryBuilderTest, StaleFoldVersionReplacesAnEmptyIndex) {
  fake::files.erase("/a.epub");
  fake::files.erase("/b.epub");
  initial();
  fake::files[INDEX]->bytes[offsetof(ClixHeader, foldVersion)] = CLIX_FOLD_VERSION - 1;

  ASSERT_TRUE(buildLibraryIndex("/", stats, true));

  EXPECT_TRUE(stats.indexReplaced);
  LibraryIndexFile index;
  EXPECT_TRUE(index.open(INDEX));
  EXPECT_EQ(index.bookCount(), 0u);
}

TEST_F(LibraryBuilderTest, StaleFoldBackupRestoresArrivalOrderOverATruncatedIndex) {
  fake::files.erase("/a.epub");
  initial();
  fake::add("/a.epub");
  ASSERT_TRUE(buildLibraryIndex("/", stats, true));
  auto& live = fake::files[INDEX]->bytes;
  live[offsetof(ClixHeader, foldVersion)] = CLIX_FOLD_VERSION - 1;
  fake::add(BACKUP);
  fake::files[BACKUP]->bytes = live;
  live.resize(live.size() / 2);

  ASSERT_TRUE(buildLibraryIndex("/", stats, true));

  EXPECT_EQ(stats.added, 0);
  EXPECT_FALSE(Storage.exists(BACKUP));
  LibraryIndexFile index;
  ASSERT_TRUE(index.open(INDEX));
  EXPECT_EQ(pathAt(index, SortOrder::RecentAsc, 0), "/b.epub");
  EXPECT_EQ(pathAt(index, SortOrder::RecentAsc, 1), "/a.epub");
}

TEST_F(LibraryBuilderTest, IntactStaleFoldIndexWinsOverAnOlderBackup) {
  fake::files.erase("/a.epub");
  initial();
  auto older = fake::files[INDEX]->bytes;
  older[offsetof(ClixHeader, foldVersion)] = CLIX_FOLD_VERSION - 1;
  fake::add("/a.epub");
  ASSERT_TRUE(buildLibraryIndex("/", stats, true));
  fake::files[INDEX]->bytes[offsetof(ClixHeader, foldVersion)] = CLIX_FOLD_VERSION - 1;
  fake::add(BACKUP);
  fake::files[BACKUP]->bytes = older;

  ASSERT_TRUE(buildLibraryIndex("/", stats, true));

  EXPECT_EQ(stats.added, 0);
  EXPECT_FALSE(Storage.exists(BACKUP));
  LibraryIndexFile index;
  ASSERT_TRUE(index.open(INDEX));
  EXPECT_EQ(index.bookCount(), 2u);
}

TEST_F(LibraryBuilderTest, FolderHeavyUnchangedReconciliationIoScalesLinearly) {
  const auto measure = [this](const unsigned count) {
    fake::reset();
    bookMetadata.clear();
    for (unsigned i = 0; i < count; i++) {
      fake::add("/folder" + numbered("", i) + "/book.txt");
    }
    if (!buildLibraryIndex("/", stats, false)) {
      ADD_FAILURE() << "initial build failed for " << count << " books";
      return 0u;
    }
    fake::resetIoCounters();
    if (!buildLibraryIndex("/", stats, false)) {
      ADD_FAILURE() << "unchanged build failed for " << count << " books";
      return 0u;
    }
    EXPECT_EQ(stats.metadataReused, count);
    EXPECT_FALSE(stats.indexReplaced);
    return fake::reads + fake::seeks;
  };

  const unsigned smallIo = measure(128);
  const unsigned largeIo = measure(256);
  EXPECT_LT(largeIo, smallIo * 3u);
}

TEST_F(LibraryBuilderTest, DirectoryEntriesAreEnumeratedOnceWithoutReopeningDirectories) {
  fake::add("/folder/c.txt");

  ASSERT_TRUE(buildLibraryIndex("/", stats, false));

  EXPECT_EQ(fake::directoryEntriesByPath["/a.epub"], 1u);
  EXPECT_EQ(fake::directoryEntriesByPath["/b.epub"], 1u);
  EXPECT_EQ(fake::directoryEntriesByPath["/folder"], 1u);
  EXPECT_EQ(fake::directoryEntriesByPath["/folder/c.txt"], 1u);
  EXPECT_EQ(fake::directoryOpensByPath.size(), 1u);
  EXPECT_EQ(fake::directoryOpensByPath["/"], 1u);
}

TEST_F(LibraryBuilderTest, DirectoryWalkResumesAtEachLevelAndStopsAtDepthLimit) {
  fake::add("/a/b/c/d/e/f/too-deep.txt");
  fake::add("/a/b/c/d/e/within-depth.txt");
  fake::add("/a/b/c/d/sibling.txt");

  ASSERT_TRUE(buildLibraryIndex("/", stats, false));

  EXPECT_EQ(stats.books, 4);
  EXPECT_EQ(fake::directoryEntriesByPath["/a/b/c/d/e/within-depth.txt"], 1u);
  EXPECT_EQ(fake::directoryEntriesByPath["/a/b/c/d/sibling.txt"], 1u);
  EXPECT_EQ(fake::directoryEntriesByPath["/b.epub"], 1u);
  EXPECT_EQ(fake::directoryEntriesByPath.count("/a/b/c/d/e/f/too-deep.txt"), 0u);
}

TEST_F(LibraryBuilderTest, DirectoryWalkPreservesPathLookupForNamesTrimmedBySdFat) {
  fake::add("/ Leading/ignored.txt");
  fake::add("/Trailing space /ignored.txt");
  fake::add("/Trailing dot./ignored.txt");
  fake::add("/Trailing dot/book.txt");
  fake::openPathAliases = {
      {"/ Leading", "/Leading"}, {"/Trailing space ", "/Trailing space"}, {"/Trailing dot.", "/Trailing dot"}};

  ASSERT_TRUE(buildLibraryIndex("/", stats, false));

  EXPECT_EQ(stats.books, 4);
  EXPECT_EQ(fake::directoryEntriesByPath["/Trailing dot/book.txt"], 2u);
  EXPECT_EQ(fake::directoryEntriesByPath.count("/ Leading/ignored.txt"), 0u);
  EXPECT_EQ(fake::directoryEntriesByPath.count("/Trailing space /ignored.txt"), 0u);
  EXPECT_EQ(fake::directoryEntriesByPath.count("/Trailing dot./ignored.txt"), 0u);
}

TEST_F(LibraryBuilderTest, StagingAndIndexWritesAreBatched) {
  fake::reset();
  for (unsigned i = 0; i < 128; i++) fake::add("/book" + numbered("", i) + ".txt");

  ASSERT_TRUE(buildLibraryIndex("/", stats, false));

  EXPECT_LT(fake::writesByPath["/.crosspoint/library.stage"], 64u);
  EXPECT_LT(fake::writesByPath["/.crosspoint/library.new"], 32u);
}

TEST_F(LibraryBuilderTest, ParentDuplicateTrackingSurvivesDirectoryRecursion) {
  fake::add("/folder/c.txt");
  fake::duplicateDirectoryEntry("/a.epub");

  ASSERT_TRUE(buildLibraryIndex("/", stats, false));

  EXPECT_EQ(stats.books, 3);
  EXPECT_EQ(stats.duplicatesDropped, 1);
}

TEST_F(LibraryBuilderTest, TimestampAndSizeChangesParseOnlyTheChangedBook) {
  initial();
  fake::files["/a.epub"]->time++;
  fake::parses = 0;
  ASSERT_TRUE(buildLibraryIndex("/", stats, true));
  EXPECT_EQ(fake::parses, 1u);
  EXPECT_EQ(stats.metadataReused, 1);

  fake::files["/b.epub"]->bytes.push_back('x');
  fake::parses = 0;
  ASSERT_TRUE(buildLibraryIndex("/", stats, true));
  EXPECT_EQ(fake::parses, 1u);
  EXPECT_EQ(stats.metadataReused, 1);
}

TEST_F(LibraryBuilderTest, ZeroTimestampAndFailedExtractionAreNeverFresh) {
  fake::files["/a.epub"]->time = 0;
  bookMetadata["/b.epub"].success = false;
  initial();
  fake::parses = 0;

  ASSERT_TRUE(buildLibraryIndex("/", stats, true));

  EXPECT_EQ(fake::parses, 2u);
  EXPECT_EQ(stats.metadataReused, 0);
  EXPECT_TRUE(stats.indexReplaced);
}

TEST_F(LibraryBuilderTest, MetadataModeChangesInvalidateCachedMetadata) {
  initial();
  fake::parses = 0;

  ASSERT_TRUE(buildLibraryIndex("/", stats, false));
  EXPECT_EQ(fake::parses, 0u);
  LibraryIndexFile index;
  ASSERT_TRUE(index.open(INDEX));
  EXPECT_EQ(index.header().metadataEnabled, 0);
  index.close();

  ASSERT_TRUE(buildLibraryIndex("/", stats, true));
  EXPECT_EQ(fake::parses, 2u);
}

TEST_F(LibraryBuilderTest, RebuildVotesFromSourceAuthorInsteadOfPriorCanonicalAuthor) {
  fake::add("/c.epub");
  bookMetadata["/a.epub"].author = "Victor Hugo";
  bookMetadata["/b.epub"].author = "Hugo Victor";
  bookMetadata["/c.epub"].author = "Hugo Victor";
  initial();
  ASSERT_TRUE(Storage.remove("/b.epub"));
  ASSERT_TRUE(Storage.remove("/c.epub"));
  fake::parses = 0;

  ASSERT_TRUE(buildLibraryIndex("/", stats, true));

  EXPECT_EQ(fake::parses, 0u);
  LibraryIndexFile index;
  ASSERT_TRUE(index.open(INDEX));
  ClixRecord record{};
  std::string author;
  ASSERT_TRUE(index.readRecord(0, record));
  ASSERT_TRUE(index.readAuthor(record, author));
  EXPECT_EQ(author, "Victor Hugo");
}

namespace {

// One author with books in no series and in two series: unnumbered, fractional,
// zero, and two-digit numbers, with the series whose number runs lower ("The Cat
// Who", 0 to 2) named after the one that runs higher ("Aardvark", 2 and 10). Plus
// two numbered books with no author.
void addSeriesBooks() {
  const struct {
    const char* path;
    const char* title;
    const char* author;
    const char* series;
    std::optional<float> index;
  } books[] = {
      {"/s/ten.epub", "Alpha Ten", "Lilian Jackson Braun", "Aardvark", 10.0f},
      {"/s/two.epub", "Zulu Two", "Lilian Jackson Braun", "The Cat Who", 2.0f},
      {"/s/half.epub", "Mike Half", "Lilian Jackson Braun", "The Cat Who", 0.5f},
      {"/s/short1.epub", "Zeta Short", "Lilian Jackson Braun", "", std::nullopt},
      {"/s/short2.epub", "Beta Short", "Lilian Jackson Braun", "", std::nullopt},
      {"/s/zero.epub", "Yankee Zero", "Lilian Jackson Braun", "The Cat Who", 0.0f},
      {"/s/two-b.epub", "Bravo Two", "Lilian Jackson Braun", "Aardvark", 2.0f},
      // Series names that would reverse these two if unknown authors were grouped.
      {"/s/anon2.epub", "Aaa Anon", "", "Zed", 2.0f},
      {"/s/anon1.epub", "Bbb Anon", "", "Anon", 1.0f},
  };
  for (const auto& b : books) {
    fake::add(b.path);
    bookMetadata[b.path] = {b.title, b.author, true, b.series, b.index};
  }
}

// Rows 0 and 1 are /a.epub and /b.epub, whose author "Author" sorts first. Then
// Braun: no series, Aardvark 2 and 10, The Cat Who 0, 0.5 and 2. Unknown authors
// keep title order.
const char* const kSeriesAuthorOrder[] = {
    "/s/short2.epub", "/s/short1.epub", "/s/two-b.epub", "/s/ten.epub",   "/s/zero.epub",
    "/s/half.epub",   "/s/two.epub",    "/s/anon2.epub", "/s/anon1.epub",
};

void expectSeriesAuthorOrder(LibraryIndexFile& index) {
  for (uint16_t row = 0; row < std::size(kSeriesAuthorOrder); row++) {
    EXPECT_EQ(pathAt(index, SortOrder::AuthorAsc, row + 2), kSeriesAuthorOrder[row]) << "row " << row + 2;
  }
}

}  // namespace

TEST_F(LibraryBuilderTest, AuthorOrderFollowsSeriesNumberThenTitle) {
  addSeriesBooks();
  initial();

  LibraryIndexFile index;
  ASSERT_TRUE(index.open(INDEX));
  ASSERT_EQ(index.header().bookCount, 11u);
  expectSeriesAuthorOrder(index);
  // The title order ignores the series number.
  EXPECT_EQ(pathAt(index, SortOrder::TitleAsc, 0), "/s/anon2.epub");
  EXPECT_EQ(pathAt(index, SortOrder::TitleAsc, 1), "/s/ten.epub");
  EXPECT_EQ(pathAt(index, SortOrder::TitleAsc, 2), "/s/anon1.epub");
}

TEST_F(LibraryBuilderTest, LargeSeriesNumbersKeepTheirOrder) {
  // Titles run opposite to the numbers, so a tie that fell back to title order
  // would reverse them. The numbers cross every step of the sort code.
  const struct {
    const char* path;
    const char* title;
    float index;
  } books[] = {
      {"/n/99.epub", "Zulu", 99.99f},       {"/n/100.epub", "Yankee", 100.0f},   {"/n/150-4.epub", "X-ray", 150.4f},
      {"/n/150-5.epub", "Whiskey", 150.5f}, {"/n/700.epub", "Victor", 700.0f},   {"/n/1000.epub", "Uniform", 1000.0f},
      {"/n/1001.epub", "Tango", 1001.0f},   {"/n/3000.epub", "Sierra", 3000.0f}, {"/n/47533.epub", "Romeo", 47533.0f},
  };
  for (const auto& b : books) {
    fake::add(b.path);
    bookMetadata[b.path] = {b.title, "Cora Quill", true, "Long Run", b.index};
  }
  initial();

  LibraryIndexFile index;
  ASSERT_TRUE(index.open(INDEX));
  for (uint16_t row = 0; row < std::size(books); row++) {
    EXPECT_EQ(pathAt(index, SortOrder::AuthorAsc, row + 2), books[row].path) << "row " << row + 2;
  }
}

TEST_F(LibraryBuilderTest, ReusedMetadataKeepsTheSeriesNumber) {
  addSeriesBooks();
  initial();
  // Changing one book rebuilds the index; every other book reuses its metadata.
  fake::files["/a.epub"]->time++;
  fake::parses = 0;

  ASSERT_TRUE(buildLibraryIndex("/", stats, true));

  EXPECT_EQ(fake::parses, 1u);
  EXPECT_EQ(stats.metadataReused, 10);
  EXPECT_TRUE(stats.indexReplaced);
  LibraryIndexFile index;
  ASSERT_TRUE(index.open(INDEX));
  expectSeriesAuthorOrder(index);
  ClixRecord record{};
  std::optional<float> seriesIndex;
  for (uint16_t ordinal = 0; ordinal < index.header().bookCount; ordinal++) {
    std::string path;
    ASSERT_TRUE(index.readRecord(ordinal, record));
    ASSERT_TRUE(index.readPath(record, path));
    ASSERT_TRUE(index.readSeriesIndex(record, seriesIndex));
    EXPECT_EQ(seriesIndex, bookMetadata[path].seriesIndex) << path;
    std::string seriesName;
    ASSERT_TRUE(index.readSeriesName(record, seriesName));
    EXPECT_EQ(seriesName, bookMetadata[path].seriesName) << path;
  }
}

TEST_F(LibraryBuilderTest, TitleFromTheReaderCacheAloneIsReadAgainForItsSeries) {
  // The package could not be read; book.bin answered with title and author only.
  bookMetadata["/a.epub"].fromCacheOnly = true;
  initial();
  {
    LibraryIndexFile index;
    ASSERT_TRUE(index.open(INDEX));
    ClixRecord record{};
    std::string title;
    ASSERT_TRUE(index.readRecord(0, record));
    ASSERT_TRUE(index.readTitle(record, title));
    EXPECT_EQ(title, "Title");
  }

  // Now the package reads. A later build must look again rather than reuse the
  // unknown series as "none".
  bookMetadata["/a.epub"].fromCacheOnly = false;
  bookMetadata["/a.epub"].seriesName = "Found";
  bookMetadata["/a.epub"].seriesIndex = 3.0f;
  fake::files["/b.epub"]->time++;
  fake::parses = 0;
  ASSERT_TRUE(buildLibraryIndex("/", stats, true));
  EXPECT_EQ(fake::parses, 2u);

  LibraryIndexFile index;
  ASSERT_TRUE(index.open(INDEX));
  bool found = false;
  for (uint16_t ordinal = 0; ordinal < index.header().bookCount; ordinal++) {
    ClixRecord record{};
    std::string path;
    std::string seriesName;
    ASSERT_TRUE(index.readRecord(ordinal, record));
    ASSERT_TRUE(index.readPath(record, path));
    if (path != "/a.epub") continue;
    found = true;
    ASSERT_TRUE(index.readSeriesName(record, seriesName));
    EXPECT_EQ(seriesName, "Found");
  }
  EXPECT_TRUE(found);
}

// Two authors whose surname keys share the 12 bytes the sort key holds, in one
// series with interleaved numbers, come out as two unbroken author runs.
void expectAuthorsKeptApart(BuildStats& stats, const char* ann, const char* bob) {
  const struct {
    const char* path;
    const char* author;
    float index;
  } books[] = {
      {"/p/ann2.epub", ann, 2.0f},
      {"/p/ann3.epub", ann, 3.0f},
      {"/p/bob1.epub", bob, 1.0f},
      {"/p/bob4.epub", bob, 4.0f},
  };
  for (const auto& b : books) {
    fake::add(b.path);
    // One series name for both, so the series grouping must not join them either.
    bookMetadata[b.path] = {b.path, b.author, true, "Shared", b.index};
  }
  ASSERT_TRUE(buildLibraryIndex("/", stats, true));

  LibraryIndexFile index;
  ASSERT_TRUE(index.open(INDEX));
  std::vector<std::string> paths;
  for (uint16_t row = 2; row < 6; row++) paths.push_back(pathAt(index, SortOrder::AuthorAsc, row));
  const std::vector<std::string> annFirst = {"/p/ann2.epub", "/p/ann3.epub", "/p/bob1.epub", "/p/bob4.epub"};
  const std::vector<std::string> bobFirst = {"/p/bob1.epub", "/p/bob4.epub", "/p/ann2.epub", "/p/ann3.epub"};
  EXPECT_TRUE(paths == annFirst || paths == bobFirst)
      << paths[0] << " " << paths[1] << " " << paths[2] << " " << paths[3];
}

TEST_F(LibraryBuilderTest, AuthorsSharingAStoredSurnamePrefixAreNotMixedByNumber) {
  // Both surname keys start "longsurnamea".
  expectAuthorsKeptApart(stats, "Ann Longsurnameabc", "Bob Longsurnameabc");
}

TEST_F(LibraryBuilderTest, AuthorsWhoseFullKeysHashAlikeAreNotMixedByNumber) {
  // Same stored prefix, and full surname keys whose 16-bit FNV-1a fold is
  // equal: only an exact author identity keeps these two apart.
  expectAuthorsKeptApart(stats, "Adaabg Longsurnameabc", "Adaafq Longsurnameabc");
}

// Books of one author in two series whose numbers interleave come out as two
// unbroken series runs, either series first.
void expectTwoSeriesRuns(BuildStats& stats, const std::string& first, const std::string& second) {
  const std::string author = "Cora Quill";
  const struct {
    const char* path;
    const std::string& series;
    float index;
  } books[] = {
      {"/q/a1.epub", first, 1.0f},
      {"/q/b2.epub", second, 2.0f},
      {"/q/a3.epub", first, 3.0f},
      {"/q/b4.epub", second, 4.0f},
  };
  for (const auto& b : books) {
    fake::add(b.path);
    bookMetadata[b.path] = {b.path, author, true, b.series, b.index};
  }
  ASSERT_TRUE(buildLibraryIndex("/", stats, true));

  LibraryIndexFile index;
  ASSERT_TRUE(index.open(INDEX));
  std::vector<std::string> paths;
  for (uint16_t row = 2; row < 6; row++) paths.push_back(pathAt(index, SortOrder::AuthorAsc, row));
  const std::vector<std::string> aFirst = {"/q/a1.epub", "/q/a3.epub", "/q/b2.epub", "/q/b4.epub"};
  const std::vector<std::string> bFirst = {"/q/b2.epub", "/q/b4.epub", "/q/a1.epub", "/q/a3.epub"};
  EXPECT_TRUE(paths == aFirst || paths == bFirst) << paths[0] << " " << paths[1] << " " << paths[2] << " " << paths[3];
}

TEST_F(LibraryBuilderTest, SeriesSharingTheirFirst48FoldedBytesStaySeparate) {
  const std::string stem(48, 'a');
  expectTwoSeriesRuns(stats, stem + " one", stem + " two");
}

TEST_F(LibraryBuilderTest, SeriesNamesTheFoldEmptiesStaySeparate) {
  ASSERT_TRUE(fold("!!!").empty());
  ASSERT_TRUE(fold("???").empty());
  expectTwoSeriesRuns(stats, "!!!", "???");
}

TEST_F(LibraryBuilderTest, IndexFromAnOlderFoldVersionRereadsEveryBook) {
  addSeriesBooks();
  initial();
  ASSERT_EQ(offsetof(ClixHeader, foldVersion), 5u);
  fake::files[INDEX]->bytes[offsetof(ClixHeader, foldVersion)] = CLIX_FOLD_VERSION - 1;
  fake::parses = 0;

  ASSERT_TRUE(buildLibraryIndex("/", stats, true));

  EXPECT_EQ(fake::parses, 11u);
  EXPECT_EQ(stats.metadataReused, 0);
  LibraryIndexFile index;
  ASSERT_TRUE(index.open(INDEX));
  expectSeriesAuthorOrder(index);
}

TEST_F(LibraryBuilderTest, AuthorsSharingASurnamePrefixStayGrouped) {
  // Both surname keys cut to "sanderson br"; title order alternates the authors.
  const char* books[][3] = {
      {"/p1.epub", "Brandon Sanderson", "Alpha"},   {"/p2.epub", "Brian Sanderson", "Bravo"},
      {"/p3.epub", "Brandon Sanderson", "Charlie"}, {"/p4.epub", "Brian Sanderson", "Delta"},
      {"/p5.epub", "Christopher Paolini", "Echo"},  {"/p6.epub", "Christopher Ruocchio", "Foxtrot"},
      {"/p7.epub", "Christopher Paolini", "Golf"}};
  for (const auto& book : books) {
    fake::add(book[0]);
    bookMetadata[book[0]].author = book[1];
    bookMetadata[book[0]].title = book[2];
  }
  initial();

  LibraryIndexFile index;
  ASSERT_TRUE(index.open(INDEX));
  std::vector<std::string> authors;
  for (uint16_t row = 0; row < index.header().bookCount; row++) {
    ClixRecord record{};
    std::string path;
    std::string author;
    ASSERT_TRUE(index.readRecord(index.ordinalForRow(SortOrder::AuthorAsc, row), record));
    ASSERT_TRUE(index.readAuthor(record, author));
    if (author == "Author") continue;  // the fixture's own books
    ASSERT_TRUE(index.readPath(record, path));
    EXPECT_EQ(author, bookMetadata[path].author) << path;
    authors.push_back(author);
  }
  EXPECT_EQ(authors.size(), std::size(books));

  // One run per author: Paolini is no longer merged into Ruocchio (#3780) and
  // the two Sandersons do not interleave.
  std::vector<std::string> runs;
  for (const auto& author : authors) {
    if (runs.empty() || runs.back() != author) runs.push_back(author);
  }
  ASSERT_EQ(runs.size(), 4u);
  EXPECT_EQ(runs[0], "Christopher Paolini");
  EXPECT_EQ(runs[1], "Christopher Ruocchio");
  EXPECT_TRUE((runs[2] == "Brandon Sanderson" && runs[3] == "Brian Sanderson") ||
              (runs[2] == "Brian Sanderson" && runs[3] == "Brandon Sanderson"));
}

TEST_F(LibraryBuilderTest, AuthorIdentitySeparatesAuthorsWithEmptyKeys) {
  const char* books[][2] = {{"/p1.epub", "Q. X. Z."},      {"/p2.epub", "Q. X. Z."},      {"/p3.epub", "J. K."},
                            {"/p4.epub", "Herbert Wells"}, {"/p5.epub", "Wells Herbert"}, {"/p6.epub", ""}};
  for (const auto& book : books) {
    fake::add(book[0]);
    bookMetadata[book[0]].author = book[1];
    bookMetadata[book[0]].title = "Title";
  }
  initial();

  LibraryIndexFile index;
  ASSERT_TRUE(index.open(INDEX));
  std::map<std::string, std::string> identity;
  std::map<std::string, size_t> keyLength;
  for (uint16_t ordinal = 0; ordinal < index.bookCount(); ordinal++) {
    ClixRecord record{};
    std::string path;
    ASSERT_TRUE(index.readRecord(ordinal, record));
    ASSERT_TRUE(index.readPath(record, path));
    ASSERT_TRUE(index.readAuthorIdentity(record, identity[path])) << path;
    keyLength[path] = record.authorKeyLen;
  }
  for (const auto& book : books) ASSERT_EQ(identity.count(book[0]), 1u) << book[0];
  // The names the raw key cannot tell apart.
  ASSERT_EQ(keyLength["/p1.epub"], 0u);
  ASSERT_EQ(keyLength["/p3.epub"], 0u);
  ASSERT_EQ(keyLength["/p6.epub"], 0u);
  EXPECT_EQ(identity["/p1.epub"], identity["/p2.epub"]);
  EXPECT_NE(identity["/p1.epub"], identity["/p3.epub"]);
  EXPECT_NE(identity["/p1.epub"], identity["/p6.epub"]);
  EXPECT_NE(identity["/p3.epub"], identity["/p6.epub"]);
  EXPECT_TRUE(identity["/p6.epub"].empty());
  // A key still joins two spellings of one author.
  EXPECT_GT(keyLength["/p4.epub"], 0u);
  EXPECT_EQ(identity["/p4.epub"], identity["/p5.epub"]);
}

TEST_F(LibraryBuilderTest, AuthorsDifferingAfterTheTwelfthWordKeepTheirNames) {
  const std::string shared = "Aa Bb Cc Dd Ee Ff Gg Hh Ii Jj Kk Ll ";
  bookMetadata["/a.epub"].author = shared + "Rossi";
  bookMetadata["/b.epub"].author = shared + "Bianchi";
  initial();

  LibraryIndexFile index;
  ASSERT_TRUE(index.open(INDEX));
  ASSERT_EQ(index.bookCount(), 2u);
  for (uint16_t ordinal = 0; ordinal < index.bookCount(); ordinal++) {
    ClixRecord record{};
    std::string path;
    std::string author;
    ASSERT_TRUE(index.readRecord(ordinal, record));
    ASSERT_TRUE(index.readPath(record, path));
    ASSERT_TRUE(index.readAuthor(record, author));
    EXPECT_EQ(author, bookMetadata[path].author) << path;
  }
}

TEST_F(LibraryBuilderTest, EqualBasenamesInDifferentFoldersReconcileIndependently) {
  fake::add("/one/same.epub");
  fake::add("/two/same.epub");
  bookMetadata["/one/same.epub"].title = "One";
  bookMetadata["/two/same.epub"].title = "Two";
  initial();
  fake::files["/two/same.epub"]->time++;
  fake::parses = 0;

  ASSERT_TRUE(buildLibraryIndex("/", stats, true));

  EXPECT_EQ(fake::parses, 1u);
  EXPECT_EQ(stats.metadataReused, 3);
}

TEST_F(LibraryBuilderTest, ArrivalOrderFollowsModificationTimeOverDiscoveryOrder) {
  // a and b exist with the default time; c lands with an older timestamp and d
  // with the newest, so file times, not walk or firstSeen order, decide.
  fake::add("/c.epub", "book c", /*time=*/0);
  fake::add("/d.epub", "book d", /*time=*/9);
  ASSERT_TRUE(buildLibraryIndex("/", stats, true));

  LibraryIndexFile index;
  ASSERT_TRUE(index.open(INDEX));
  EXPECT_EQ(pathAt(index, SortOrder::RecentAsc, 0), "/c.epub");
  EXPECT_EQ(pathAt(index, SortOrder::RecentAsc, 1), "/a.epub");
  EXPECT_EQ(pathAt(index, SortOrder::RecentAsc, 2), "/b.epub");
  EXPECT_EQ(pathAt(index, SortOrder::RecentAsc, 3), "/d.epub");
  EXPECT_EQ(pathAt(index, SortOrder::RecentDesc, 0), "/d.epub");
}

TEST_F(LibraryBuilderTest, AddedRemovedMovedAndRenamedBooksKeepArrivalOrder) {
  initial();
  fake::add("/c.epub");
  ASSERT_TRUE(buildLibraryIndex("/", stats, true));

  LibraryIndexFile index;
  ASSERT_TRUE(index.open(INDEX));
  EXPECT_EQ(pathAt(index, SortOrder::RecentAsc, 0), "/a.epub");
  EXPECT_EQ(pathAt(index, SortOrder::RecentAsc, 1), "/b.epub");
  EXPECT_EQ(pathAt(index, SortOrder::RecentAsc, 2), "/c.epub");
  index.close();

  ASSERT_TRUE(Storage.remove("/b.epub"));
  ASSERT_TRUE(Storage.rename("/a.epub", "/moved.epub"));
  ASSERT_TRUE(buildLibraryIndex("/", stats, true));
  EXPECT_EQ(stats.removed, 1);
  EXPECT_EQ(stats.renamed, 1);
  ASSERT_TRUE(index.open(INDEX));
  EXPECT_EQ(pathAt(index, SortOrder::RecentAsc, 0), "/moved.epub");
  EXPECT_EQ(pathAt(index, SortOrder::RecentAsc, 1), "/c.epub");
  index.close();

  ASSERT_TRUE(Storage.rename("/moved.epub", "/renamed.epub"));
  ASSERT_TRUE(buildLibraryIndex("/", stats, true));
  EXPECT_EQ(stats.renamed, 1);
  ASSERT_TRUE(index.open(INDEX));
  EXPECT_EQ(pathAt(index, SortOrder::RecentAsc, 0), "/renamed.epub");
  EXPECT_EQ(pathAt(index, SortOrder::RecentAsc, 1), "/c.epub");
}

TEST_F(LibraryBuilderTest, WholeFolderRenameWithUniqueSizePreservesArrivalOrder) {
  fake::add("/old/unique.epub", "a uniquely sized book");
  initial();
  ASSERT_TRUE(Storage.mkdir("/new"));
  ASSERT_TRUE(Storage.rename("/old/unique.epub", "/new/unique.epub"));
  fake::parses = 0;

  ASSERT_TRUE(buildLibraryIndex("/", stats, true));

  EXPECT_EQ(stats.renamed, 1);
  EXPECT_EQ(stats.removed, 0);
  EXPECT_EQ(fake::parses, 1u);
  LibraryIndexFile index;
  ASSERT_TRUE(index.open(INDEX));
  EXPECT_EQ(pathAt(index, SortOrder::RecentAsc, 2), "/new/unique.epub");
}

TEST_F(LibraryBuilderTest, DuplicateDetectionRemainsBoundedAndFindsTrackedKeysAfterTheCap) {
  fake::duplicateDirectoryEntry("/a.epub");
  ASSERT_TRUE(buildLibraryIndex("/", stats, true));
  EXPECT_EQ(stats.books, 2);
  EXPECT_EQ(stats.duplicatesDropped, 1);
  EXPECT_FALSE(stats.dedupDegraded);

  fake::reset();
  bookMetadata.clear();
  for (unsigned i = 0; i <= LIBRARY_MAX_DEDUP_KEYS; i++) {
    fake::add("/book" + numbered("", i) + ".txt");
  }
  fake::duplicateDirectoryEntry("/book0000.txt");
  ASSERT_TRUE(buildLibraryIndex("/", stats, false));
  EXPECT_EQ(stats.books, LIBRARY_MAX_DEDUP_KEYS + 1);
  EXPECT_EQ(stats.duplicatesDropped, 1);
  EXPECT_TRUE(stats.dedupDegraded);
  EXPECT_LT(fake::delays, 2000u);
}

TEST_F(LibraryBuilderTest, ReadWriteCloseAndAllocationFailuresRetainPreviousIndex) {
  initial();
  const auto old = fake::files[INDEX]->bytes;

  fake::failRead = 0;
  EXPECT_FALSE(buildLibraryIndex("/", stats, true));
  EXPECT_EQ(fake::files[INDEX]->bytes, old);
  fake::failRead = -1;

  fake::files["/a.epub"]->time++;
  fake::failWrite = 0;
  EXPECT_FALSE(buildLibraryIndex("/", stats, true));
  EXPECT_EQ(fake::files[INDEX]->bytes, old);
  fake::failWrite = -1;

  fake::failWritePath = "/.crosspoint/library.new";
  EXPECT_FALSE(buildLibraryIndex("/", stats, true));
  EXPECT_EQ(fake::files[INDEX]->bytes, old);

  fake::failClosePath = "/.crosspoint/library.new";
  EXPECT_FALSE(buildLibraryIndex("/", stats, true));
  EXPECT_EQ(fake::files[INDEX]->bytes, old);

  fake::failAlloc = 3;
  EXPECT_FALSE(buildLibraryIndex("/", stats, true));
  EXPECT_EQ(fake::files[INDEX]->bytes, old);
  fake::failAlloc = -1;

  fake::failRename = 1;
  EXPECT_FALSE(buildLibraryIndex("/", stats, true));
  EXPECT_EQ(fake::files[INDEX]->bytes, old);
}

TEST_F(LibraryBuilderTest, TruncatedPersistedPathHashAbortsAndRetainsTheLiveIndex) {
  initial();
  auto& bytes = fake::files[INDEX]->bytes;
  ClixHeader header{};
  std::memcpy(&header, bytes.data(), sizeof(header));
  ClixRecord record{};
  std::memcpy(&record, bytes.data() + recordOffset(header, 0), sizeof(record));
  record.nameOff = header.nameLen - 4;
  std::memcpy(bytes.data() + recordOffset(header, 0), &record, sizeof(record));
  const auto corrupted = bytes;

  EXPECT_FALSE(buildLibraryIndex("/", stats, true));
  EXPECT_EQ(fake::files[INDEX]->bytes, corrupted);
  EXPECT_FALSE(Storage.exists("/.crosspoint/library.stage"));
  EXPECT_FALSE(Storage.exists("/.crosspoint/library.stage.f"));
}

TEST_F(LibraryBuilderTest, LibrariesPastOldGateAndAtFormatCeilingKeepAllOrders) {
  for (const unsigned count : {513u, static_cast<unsigned>(CLIX_MAX_RECORDS)}) {
    fake::reset();
    bookMetadata.clear();
    std::vector<unsigned> authorOrder(count);
    std::iota(authorOrder.begin(), authorOrder.end(), 0u);
    for (unsigned i = 0; i < count; i++) {
      const std::string path = "/book" + numbered("", i) + ".epub";
      fake::add(path);
      bookMetadata[path].title = numbered("Title ", count - 1 - i);
      bookMetadata[path].author = numbered("Writer ", (i * (count == 513 ? 257u : 2053u)) % count);
    }

    ASSERT_TRUE(buildLibraryIndex("/", stats, true)) << count;
    ASSERT_EQ(stats.books, count);
    EXPECT_FALSE(stats.ranksDegraded);

    if (count == CLIX_MAX_RECORDS) {
      const auto old = fake::files[INDEX]->bytes;
      fake::parses = 0;
      fake::resetIoCounters();
      ASSERT_TRUE(buildLibraryIndex("/", stats, true));
      EXPECT_EQ(fake::parses, 0u);
      EXPECT_EQ(stats.metadataReused, CLIX_MAX_RECORDS);
      EXPECT_FALSE(stats.indexReplaced);
      EXPECT_EQ(fake::files[INDEX]->bytes, old);
      EXPECT_LT(fake::delays, 10000u);
    }

    std::sort(authorOrder.begin(), authorOrder.end(), [count](const unsigned a, const unsigned b) {
      return (a * (count == 513 ? 257u : 2053u)) % count < (b * (count == 513 ? 257u : 2053u)) % count;
    });
    LibraryIndexFile index;
    ASSERT_TRUE(index.open(INDEX));
    for (uint16_t row = 0; row < count; row++) {
      EXPECT_EQ(pathAt(index, SortOrder::RecentAsc, row), "/book" + numbered("", row) + ".epub") << count << ':' << row;
      EXPECT_EQ(pathAt(index, SortOrder::TitleAsc, row), "/book" + numbered("", count - 1 - row) + ".epub")
          << count << ':' << row;
      EXPECT_EQ(pathAt(index, SortOrder::AuthorAsc, row), "/book" + numbered("", authorOrder[row]) + ".epub")
          << count << ':' << row;
    }
  }
}

TEST_F(LibraryBuilderTest, SortAllocationFailureProducesValidDegradedIndex) {
  fake::reset();
  for (unsigned i = 0; i < 513; i++) fake::add("/book" + numbered("", i) + ".txt");
  fake::failAlloc = 6;

  ASSERT_TRUE(buildLibraryIndex("/", stats, false));
  EXPECT_TRUE(fake::failureTriggered);
  EXPECT_TRUE(stats.ranksDegraded);
  EXPECT_TRUE(stats.indexReplaced);

  LibraryIndexFile index;
  ASSERT_TRUE(index.open(INDEX));
  EXPECT_EQ(index.bookCount(), 513);
}
