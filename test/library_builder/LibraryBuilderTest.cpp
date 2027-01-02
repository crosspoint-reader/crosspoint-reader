#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <map>
#include <numeric>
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
    EXPECT_EQ(record.metadataStatus, CLIX_METADATA_EXTRACTED);
    std::string seriesName;
    std::string seriesIndex;
    ASSERT_TRUE(index.readSeries(record, seriesName, seriesIndex));
    EXPECT_TRUE(seriesName.empty());
    EXPECT_TRUE(seriesIndex.empty());
    (path == "/Comics/one.xtc" ? sawXtc : sawXtch) = true;
  }
  EXPECT_TRUE(sawXtc);
  EXPECT_TRUE(sawXtch);
}

TEST_F(LibraryBuilderTest, FailedXtcMetadataIsRecordedAsFailed) {
  fake::reset();
  bookMetadata.clear();
  fake::add("/bad.xtc");
  bookMetadata["/bad.xtc"].success = false;

  ASSERT_TRUE(buildLibraryIndex("/", stats, true));

  LibraryIndexFile index;
  ASSERT_TRUE(index.open(INDEX));
  ClixRecord record{};
  ASSERT_TRUE(index.readRecord(index.ordinalForRow(SortOrder::TitleAsc, 0), record));
  EXPECT_EQ(record.metadataStatus, CLIX_METADATA_FAILED);
}

TEST_F(LibraryBuilderTest, CachedBookSeriesIsFetchedByOneMetadataRead) {
  fake::reset();
  bookMetadata.clear();
  fake::add("/a.epub");
  bookMetadata["/a.epub"] = {"Cached", "Author", true, "Alpha", 2.0f, true};

  ASSERT_TRUE(buildLibraryIndex("/", stats, true));
  EXPECT_EQ(stats.parsed, 1);
  EXPECT_EQ(fake::syncParses, 1u);

  LibraryIndexFile index;
  ASSERT_TRUE(index.open(INDEX));
  ClixRecord record{};
  ASSERT_TRUE(index.readRecord(index.ordinalForRow(SortOrder::TitleAsc, 0), record));
  EXPECT_EQ(record.metadataStatus, CLIX_METADATA_EXTRACTED | CLIX_METADATA_SERIES_READ);
  std::string name;
  std::string number;
  ASSERT_TRUE(index.readSeries(record, name, number));
  EXPECT_EQ(name, "Alpha");
  EXPECT_EQ(number, "2");
}

TEST_F(LibraryBuilderTest, CachedBookSeriesReadFailureIsRetried) {
  fake::reset();
  bookMetadata.clear();
  fake::add("/a.epub");
  bookMetadata["/a.epub"] = {"Cached", "Author", true, "Alpha", 2.0f, true, false};

  ASSERT_TRUE(buildLibraryIndex("/", stats, true));
  LibraryIndexFile index;
  ASSERT_TRUE(index.open(INDEX));
  ClixRecord record{};
  ASSERT_TRUE(index.readRecord(index.ordinalForRow(SortOrder::TitleAsc, 0), record));
  EXPECT_EQ(record.metadataStatus, CLIX_METADATA_EXTRACTED);
  index.close();

  fake::parses = 0;
  fake::syncParses = 0;
  ASSERT_TRUE(buildLibraryIndex("/", stats, true));
  EXPECT_EQ(fake::parses, 1u);
  EXPECT_EQ(fake::syncParses, 1u);
  EXPECT_EQ(stats.metadataReused, 0);
}

TEST_F(LibraryBuilderTest, SeriesAllocationFailureFallsBackToTitleOrder) {
  fake::reset();
  bookMetadata.clear();
  for (unsigned i = 0; i < 32; i++) {
    const std::string path = "/s" + numbered("", i) + ".epub";
    fake::add(path);
    // Reverse the titles so the successful series order (by index) differs from
    // title order; the assertion below can only pass on the identity fallback.
    bookMetadata[path] = {"Title " + numbered("", 31 - i), "Author", true, "Alpha", static_cast<float>(i)};
  }
  // The series key array is the 15th checked allocation in this build; the
  // preceding 14 all succeed.
  fake::failAlloc = 14;

  ASSERT_TRUE(buildLibraryIndex("/", stats, true));
  EXPECT_TRUE(fake::failureTriggered);
  EXPECT_FALSE(stats.ranksDegraded);
  EXPECT_TRUE(stats.seriesDegraded);
  EXPECT_TRUE(stats.indexReplaced);

  LibraryIndexFile index;
  ASSERT_TRUE(index.open(INDEX));
  EXPECT_TRUE(index.seriesDegraded());
  ASSERT_EQ(index.bookCount(), 32u);
  for (uint16_t row = 0; row < index.bookCount(); row++) {
    EXPECT_EQ(pathAt(index, SortOrder::SeriesAsc, row), pathAt(index, SortOrder::TitleAsc, row)) << row;
  }
}

TEST_F(LibraryBuilderTest, SeriesDescendingAllocationFailureFallsBackToRecordOrder) {
  fake::reset();
  bookMetadata.clear();
  for (unsigned i = 0; i < 32; i++) {
    const std::string path = "/s" + numbered("", i) + ".epub";
    fake::add(path);
    // Title order equals series order, so the old reverse fallback would differ
    // from the identity/record-order fallback this test checks.
    bookMetadata[path] = {"Title " + numbered("", i), "Author", true, "Alpha", static_cast<float>(i)};
  }
  // The descending order array is the 16th checked allocation in this build.
  fake::failAlloc = 15;

  ASSERT_TRUE(buildLibraryIndex("/", stats, true));
  EXPECT_TRUE(fake::failureTriggered);
  EXPECT_FALSE(stats.ranksDegraded);
  EXPECT_TRUE(stats.seriesDegraded);
  EXPECT_TRUE(stats.indexReplaced);

  LibraryIndexFile index;
  ASSERT_TRUE(index.open(INDEX));
  EXPECT_TRUE(index.seriesDegraded());
  ASSERT_EQ(index.bookCount(), 32u);
  for (uint16_t row = 0; row < index.bookCount(); row++) {
    EXPECT_EQ(pathAt(index, SortOrder::SeriesDesc, row), pathAt(index, SortOrder::TitleAsc, row)) << row;
  }
}

TEST_F(LibraryBuilderTest, DescendingKeepsPunctuationSeriesAndNoSeriesSeparate) {
  fake::reset();
  bookMetadata.clear();
  fake::add("/p1.epub");
  fake::add("/p2.epub");
  fake::add("/x.epub");
  bookMetadata["/p1.epub"] = {"Punctuation One", "Author", true, "!!!", 1.0f};
  bookMetadata["/p2.epub"] = {"Punctuation Two", "Author", true, "!!!", 2.0f};
  bookMetadata["/x.epub"] = {"Standalone", "Author", true};

  ASSERT_TRUE(buildLibraryIndex("/", stats, true));

  LibraryIndexFile index;
  ASSERT_TRUE(index.open(INDEX));
  EXPECT_EQ(pathAt(index, SortOrder::SeriesAsc, 0), "/p1.epub");
  EXPECT_EQ(pathAt(index, SortOrder::SeriesAsc, 1), "/p2.epub");
  EXPECT_EQ(pathAt(index, SortOrder::SeriesAsc, 2), "/x.epub");
  EXPECT_EQ(pathAt(index, SortOrder::SeriesDesc, 0), "/x.epub");
  EXPECT_EQ(pathAt(index, SortOrder::SeriesDesc, 1), "/p2.epub");
  EXPECT_EQ(pathAt(index, SortOrder::SeriesDesc, 2), "/p1.epub");
}

TEST_F(LibraryBuilderTest, NoSeriesLibraryDoesNotAllocateSeriesKeys) {
  fake::reset();
  for (unsigned i = 0; i < 32; i++) fake::add("/b" + numbered("", i) + ".txt");
  // Without the anySeries gate the series array would be the 15th allocation
  // and this would degrade the whole index.
  fake::failAlloc = 14;

  ASSERT_TRUE(buildLibraryIndex("/", stats, false));
  EXPECT_FALSE(fake::failureTriggered);
  EXPECT_FALSE(stats.ranksDegraded);
  EXPECT_TRUE(stats.indexReplaced);
}

TEST_F(LibraryBuilderTest, SeriesOrderIsNumericWithNoIndexAndNoSeriesRules) {
  fake::reset();
  bookMetadata.clear();
  fake::add("/b.epub");
  fake::add("/f.epub");
  fake::add("/e.epub");
  fake::add("/d.epub");
  fake::add("/a.epub");
  fake::add("/c.epub");
  bookMetadata["/b.epub"] = {"Alpha One", "Author A", true, "Alpha", 1.0f};
  bookMetadata["/f.epub"] = {"Alpha Ten", "Author A", true, "Alpha", 10.0f};
  bookMetadata["/e.epub"] = {"Alpha Untitled", "Author A", true, "Alpha", std::nullopt};
  bookMetadata["/d.epub"] = {"Beta One", "Author B", true, "Beta", 1.5f};
  bookMetadata["/a.epub"] = {"Beta Two", "Author B", true, "Beta", 2.0f};
  bookMetadata["/c.epub"] = {"Charlie", "Author C", true};

  ASSERT_TRUE(buildLibraryIndex("/", stats, true));
  EXPECT_FALSE(stats.ranksDegraded);
  EXPECT_FALSE(stats.seriesDegraded);

  LibraryIndexFile index;
  ASSERT_TRUE(index.open(INDEX));
  EXPECT_FALSE(index.seriesDegraded());
  const char* ascending[] = {"/b.epub", "/f.epub", "/e.epub", "/d.epub", "/a.epub", "/c.epub"};
  // Descending reverses series groups and numbered volumes, but an unnumbered
  // volume stays after its numbered volumes; the no-series group comes first.
  const char* descending[] = {"/c.epub", "/a.epub", "/d.epub", "/f.epub", "/b.epub", "/e.epub"};
  for (uint16_t row = 0; row < index.bookCount(); row++) {
    EXPECT_EQ(pathAt(index, SortOrder::SeriesAsc, row), ascending[row]) << row;
    EXPECT_EQ(pathAt(index, SortOrder::SeriesDesc, row), descending[row]) << row;
  }

  ClixRecord record{};
  ASSERT_TRUE(index.readRecord(index.ordinalForRow(SortOrder::SeriesAsc, 0), record));
  std::string name;
  std::string number;
  ASSERT_TRUE(index.readSeries(record, name, number));
  EXPECT_EQ(name, "Alpha");
  EXPECT_EQ(number, "1");
}

TEST_F(LibraryBuilderTest, SeriesIndexZeroAndNegativeSortNumerically) {
  fake::reset();
  bookMetadata.clear();
  fake::add("/z0.epub");
  fake::add("/zn.epub");
  fake::add("/z1.epub");
  bookMetadata["/z0.epub"] = {"Zero", "Author", true, "Alpha", 0.0f};
  bookMetadata["/zn.epub"] = {"Negative", "Author", true, "Alpha", -1.0f};
  bookMetadata["/z1.epub"] = {"One", "Author", true, "Alpha", 1.0f};

  ASSERT_TRUE(buildLibraryIndex("/", stats, true));

  LibraryIndexFile index;
  ASSERT_TRUE(index.open(INDEX));
  EXPECT_EQ(pathAt(index, SortOrder::SeriesAsc, 0), "/zn.epub");
  EXPECT_EQ(pathAt(index, SortOrder::SeriesAsc, 1), "/z0.epub");
  EXPECT_EQ(pathAt(index, SortOrder::SeriesAsc, 2), "/z1.epub");

  const char* numbers[] = {"-1", "0", "1"};
  for (uint16_t row = 0; row < 3; row++) {
    ClixRecord record{};
    ASSERT_TRUE(index.readRecord(index.ordinalForRow(SortOrder::SeriesAsc, row), record));
    std::string name;
    std::string number;
    ASSERT_TRUE(index.readSeries(record, name, number));
    EXPECT_EQ(name, "Alpha");
    EXPECT_EQ(number, numbers[row]);
  }
}

TEST_F(LibraryBuilderTest, SharedLongSeriesPrefixDoesNotInterleaveVolumes) {
  fake::reset();
  bookMetadata.clear();
  for (unsigned volume = 1; volume <= 3; volume++) {
    const std::string chronicles = "/c" + numbered("", volume) + ".epub";
    const std::string cipher = "/p" + numbered("", volume) + ".epub";
    fake::add(chronicles);
    fake::add(cipher);
    bookMetadata[chronicles] = {"Chronicles " + numbered("", volume), "Author", true, "The Lantern Coast Chronicles",
                                static_cast<float>(volume)};
    bookMetadata[cipher] = {"Cipher " + numbered("", volume), "Author", true, "The Lantern Coast Cipher",
                            static_cast<float>(volume)};
  }

  ASSERT_TRUE(buildLibraryIndex("/", stats, true));

  LibraryIndexFile index;
  ASSERT_TRUE(index.open(INDEX));
  ASSERT_EQ(index.bookCount(), 6u);
  std::vector<std::string> order;
  order.reserve(index.bookCount());
  for (uint16_t row = 0; row < index.bookCount(); row++) order.push_back(pathAt(index, SortOrder::SeriesAsc, row));

  const auto firstOf = [&order](const char* first) {
    return std::find(order.begin(), order.end(), first) - order.begin();
  };
  const auto chroniclesFirst = firstOf("/c0001.epub");
  const auto cipherFirst = firstOf("/p0001.epub");
  EXPECT_EQ(chroniclesFirst, 0);
  EXPECT_EQ(cipherFirst, 3);
  for (unsigned volume = 1; volume <= 3; volume++) {
    EXPECT_EQ(order[static_cast<size_t>(chroniclesFirst + volume - 1)], "/c" + numbered("", volume) + ".epub");
    EXPECT_EQ(order[static_cast<size_t>(cipherFirst + volume - 1)], "/p" + numbered("", volume) + ".epub");
  }
}

TEST_F(LibraryBuilderTest, LongSeriesNamesKeepFullDisplayGroupingAndSearch) {
  fake::reset();
  bookMetadata.clear();
  const std::string sharedPrefix(160, 'L');
  const std::string alpha = sharedPrefix + " Alpha Needle";
  const std::string beta = sharedPrefix + " Beta Second";
  ASSERT_GT(alpha.size(), 128u);
  ASSERT_GT(beta.size(), 128u);

  fake::add("/a1.epub");
  fake::add("/a2.epub");
  fake::add("/b1.epub");
  fake::add("/b2.epub");
  bookMetadata["/a1.epub"] = {"Alpha Two", "Author", true, alpha, 2.0f};
  bookMetadata["/a2.epub"] = {"Alpha One", "Author", true, alpha, 1.0f};
  bookMetadata["/b1.epub"] = {"Beta Two", "Author", true, beta, 2.0f};
  bookMetadata["/b2.epub"] = {"Beta One", "Author", true, beta, 1.0f};

  ASSERT_TRUE(buildLibraryIndex("/", stats, true));
  EXPECT_FALSE(stats.seriesDegraded);
  EXPECT_NE(seriesGroupKey(alpha), seriesGroupKey(beta));

  LibraryIndexFile index;
  ASSERT_TRUE(index.open(INDEX));
  const char* ascending[] = {"/a2.epub", "/a1.epub", "/b2.epub", "/b1.epub"};
  const char* descending[] = {"/b1.epub", "/b2.epub", "/a1.epub", "/a2.epub"};
  for (uint16_t row = 0; row < index.bookCount(); row++) {
    EXPECT_EQ(pathAt(index, SortOrder::SeriesAsc, row), ascending[row]) << row;
    EXPECT_EQ(pathAt(index, SortOrder::SeriesDesc, row), descending[row]) << row;
  }

  std::string storedName;
  std::string storedIndex;
  ClixRecord record{};
  ASSERT_TRUE(index.readRecord(index.ordinalForRow(SortOrder::SeriesAsc, 0), record));
  ASSERT_TRUE(index.readSeries(record, storedName, storedIndex));
  EXPECT_EQ(storedName, alpha);
  EXPECT_EQ(storedIndex, "1");
  EXPECT_TRUE(library::matchesQuery(library::fold(storedName), library::fold("needle")));
  ASSERT_TRUE(index.readRecord(index.ordinalForRow(SortOrder::SeriesAsc, 2), record));
  ASSERT_TRUE(index.readSeriesName(record, storedName));
  EXPECT_EQ(storedName, beta);
  EXPECT_TRUE(library::matchesQuery(library::fold(storedName), library::fold("second")));
}

TEST_F(LibraryBuilderTest, SeriesFractionalVolumesSortNumericallyInShuffledOrder) {
  fake::reset();
  bookMetadata.clear();
  struct Volume {
    const char* path;
    float value;
  };
  const Volume volumes[] = {
      {"/v3.epub", 3.0f}, {"/v01.epub", 0.1f}, {"/v4.epub", 4.0f},
      {"/v1.epub", 1.0f}, {"/v35.epub", 3.5f}, {"/v2.epub", 2.0f},
  };
  for (const Volume& volume : volumes) {
    fake::add(volume.path);
    bookMetadata[volume.path] = {"Lantern Coast", "Rowan Hale", true, "Lantern Coast", volume.value};
  }

  ASSERT_TRUE(buildLibraryIndex("/", stats, true));

  LibraryIndexFile index;
  ASSERT_TRUE(index.open(INDEX));
  ASSERT_EQ(index.bookCount(), 6u);
  const char* ascending[] = {"/v01.epub", "/v1.epub", "/v2.epub", "/v3.epub", "/v35.epub", "/v4.epub"};
  const char* descending[] = {"/v4.epub", "/v35.epub", "/v3.epub", "/v2.epub", "/v1.epub", "/v01.epub"};
  for (uint16_t row = 0; row < index.bookCount(); row++) {
    EXPECT_EQ(pathAt(index, SortOrder::SeriesAsc, row), ascending[row]) << row;
    EXPECT_EQ(pathAt(index, SortOrder::SeriesDesc, row), descending[row]) << row;
  }

  const auto numberAt = [&index](const uint16_t row) {
    ClixRecord record{};
    EXPECT_TRUE(index.readRecord(index.ordinalForRow(SortOrder::SeriesAsc, row), record));
    std::string name;
    std::string number;
    EXPECT_TRUE(index.readSeries(record, name, number));
    EXPECT_EQ(name, "Lantern Coast");
    return number;
  };
  EXPECT_EQ(numberAt(0), "0.1");
  EXPECT_EQ(numberAt(4), "3.5");
}

TEST_F(LibraryBuilderTest, SeriesIndexTextKeepsCloseDistinctValues) {
  fake::reset();
  bookMetadata.clear();
  fake::add("/a.epub");
  fake::add("/b.epub");
  bookMetadata["/a.epub"] = {"Alpha", "Rowan Hale", true, "Lantern Coast", 1.0000001f};
  bookMetadata["/b.epub"] = {"Beta", "Rowan Hale", true, "Lantern Coast", 1.0000002f};

  ASSERT_TRUE(buildLibraryIndex("/", stats, true));

  LibraryIndexFile index;
  ASSERT_TRUE(index.open(INDEX));
  EXPECT_EQ(pathAt(index, SortOrder::SeriesAsc, 0), "/a.epub");
  EXPECT_EQ(pathAt(index, SortOrder::SeriesAsc, 1), "/b.epub");
  EXPECT_EQ(pathAt(index, SortOrder::SeriesDesc, 0), "/b.epub");
  EXPECT_EQ(pathAt(index, SortOrder::SeriesDesc, 1), "/a.epub");

  const auto numberAt = [&index](const uint16_t row) {
    ClixRecord record{};
    EXPECT_TRUE(index.readRecord(index.ordinalForRow(SortOrder::SeriesAsc, row), record));
    std::string name;
    std::string number;
    EXPECT_TRUE(index.readSeries(record, name, number));
    EXPECT_EQ(name, "Lantern Coast");
    return number;
  };
  const std::string first = numberAt(0);
  const std::string second = numberAt(1);
  EXPECT_FALSE(first.empty());
  EXPECT_FALSE(second.empty());
  EXPECT_NE(first, second);
}

TEST_F(LibraryBuilderTest, SeriesDescendingKeepsTitleOrderWithinEqualVolumes) {
  fake::reset();
  bookMetadata.clear();
  fake::add("/b.epub");
  fake::add("/a.epub");
  bookMetadata["/a.epub"] = {"Alpha", "Rowan Hale", true, "Lantern Coast", 2.0f};
  bookMetadata["/b.epub"] = {"Beta", "Rowan Hale", true, "Lantern Coast", 2.0f};

  ASSERT_TRUE(buildLibraryIndex("/", stats, true));

  LibraryIndexFile index;
  ASSERT_TRUE(index.open(INDEX));
  EXPECT_EQ(pathAt(index, SortOrder::SeriesAsc, 0), "/a.epub");
  EXPECT_EQ(pathAt(index, SortOrder::SeriesAsc, 1), "/b.epub");
  EXPECT_EQ(pathAt(index, SortOrder::SeriesDesc, 0), "/a.epub");
  EXPECT_EQ(pathAt(index, SortOrder::SeriesDesc, 1), "/b.epub");
}

TEST_F(LibraryBuilderTest, DegradedSeriesIndexRetriesAfterMemoryRecovers) {
  fake::reset();
  bookMetadata.clear();
  for (unsigned i = 0; i < 32; i++) {
    const std::string path = "/s" + numbered("", i) + ".epub";
    fake::add(path);
    bookMetadata[path] = {"Title " + numbered("", 31 - i), "Rowan Hale", true, "Lantern Coast", static_cast<float>(i)};
  }
  fake::failAlloc = 14;

  ASSERT_TRUE(buildLibraryIndex("/", stats, true));
  EXPECT_TRUE(fake::failureTriggered);
  EXPECT_TRUE(stats.seriesDegraded);
  EXPECT_TRUE(stats.indexReplaced);

  fake::failAlloc = -1;
  fake::failureTriggered = false;
  ASSERT_TRUE(buildLibraryIndex("/", stats, true));
  EXPECT_FALSE(fake::failureTriggered);
  EXPECT_FALSE(stats.seriesDegraded);
  EXPECT_FALSE(stats.ranksDegraded);

  LibraryIndexFile index;
  ASSERT_TRUE(index.open(INDEX));
  EXPECT_FALSE(index.seriesDegraded());
  EXPECT_EQ(pathAt(index, SortOrder::SeriesAsc, 0), "/s0000.epub");
  EXPECT_EQ(pathAt(index, SortOrder::SeriesAsc, 1), "/s0001.epub");
}

TEST_F(LibraryBuilderTest, MetadataOffLeavesSeriesEmptyAndOrdersByTitle) {
  fake::reset();
  bookMetadata.clear();
  fake::add("/s2.epub");
  fake::add("/s1.epub");
  fake::add("/c.epub");
  bookMetadata["/s2.epub"] = {"Zulu", "Author", true, "Alpha", 2.0f};
  bookMetadata["/s1.epub"] = {"Yankee", "Author", true, "Alpha", 1.0f};
  bookMetadata["/c.epub"] = {"Charlie", "Author", true};

  ASSERT_TRUE(buildLibraryIndex("/", stats, false));
  EXPECT_FALSE(stats.ranksDegraded);

  LibraryIndexFile index;
  ASSERT_TRUE(index.open(INDEX));
  EXPECT_EQ(index.header().metadataEnabled, 0);
  for (uint16_t ordinal = 0; ordinal < index.bookCount(); ordinal++) {
    ClixRecord record{};
    ASSERT_TRUE(index.readRecord(ordinal, record));
    EXPECT_EQ(record.metadataStatus, CLIX_METADATA_NOT_ATTEMPTED);
    std::string name;
    std::string number;
    ASSERT_TRUE(index.readSeries(record, name, number));
    EXPECT_TRUE(name.empty());
    EXPECT_TRUE(number.empty());
  }
  for (uint16_t row = 0; row < index.bookCount(); row++) {
    EXPECT_EQ(pathAt(index, SortOrder::SeriesAsc, row), pathAt(index, SortOrder::TitleAsc, row)) << row;
  }
}

TEST_F(LibraryBuilderTest, ChangedSeriesIsReparsedAndReordered) {
  fake::reset();
  bookMetadata.clear();
  fake::add("/a.epub");
  fake::add("/b.epub");
  fake::add("/c.epub");
  bookMetadata["/a.epub"] = {"Alpha One", "Author", true, "Alpha", 1.0f};
  bookMetadata["/b.epub"] = {"Alpha Two", "Author", true, "Alpha", 2.0f};
  bookMetadata["/c.epub"] = {"Beta One", "Author", true, "Beta", 1.0f};
  ASSERT_TRUE(buildLibraryIndex("/", stats, true));
  fake::parses = 0;
  ASSERT_TRUE(buildLibraryIndex("/", stats, true));
  EXPECT_EQ(fake::parses, 0u);
  EXPECT_EQ(stats.metadataReused, 3);

  bookMetadata["/a.epub"].series = "Omega";
  fake::files["/a.epub"]->time++;
  fake::parses = 0;
  ASSERT_TRUE(buildLibraryIndex("/", stats, true));
  EXPECT_EQ(fake::parses, 1u);
  EXPECT_EQ(stats.metadataReused, 2);

  LibraryIndexFile index;
  ASSERT_TRUE(index.open(INDEX));
  EXPECT_EQ(pathAt(index, SortOrder::SeriesAsc, 0), "/b.epub");
  EXPECT_EQ(pathAt(index, SortOrder::SeriesAsc, 1), "/c.epub");
  EXPECT_EQ(pathAt(index, SortOrder::SeriesAsc, 2), "/a.epub");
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
      // No book has a series, so the series permutation is exactly title order.
      EXPECT_EQ(pathAt(index, SortOrder::SeriesAsc, row), "/book" + numbered("", count - 1 - row) + ".epub")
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

TEST_F(LibraryBuilderTest, DegradedRanksIndexRetriesAfterMemoryRecovers) {
  fake::reset();
  for (unsigned i = 0; i < 513; i++) fake::add("/book" + numbered("", i) + ".txt");
  fake::failAlloc = 6;

  ASSERT_TRUE(buildLibraryIndex("/", stats, false));
  EXPECT_TRUE(fake::failureTriggered);
  EXPECT_TRUE(stats.ranksDegraded);
  EXPECT_TRUE(stats.indexReplaced);
  const auto degradedBytes = fake::files[INDEX]->bytes;

  fake::failAlloc = -1;
  fake::failureTriggered = false;
  ASSERT_TRUE(buildLibraryIndex("/", stats, false));
  EXPECT_FALSE(fake::failureTriggered);
  EXPECT_FALSE(stats.ranksDegraded);
  EXPECT_TRUE(stats.indexReplaced);
  EXPECT_NE(fake::files[INDEX]->bytes, degradedBytes);

  LibraryIndexFile index;
  ASSERT_TRUE(index.open(INDEX));
  EXPECT_FALSE(index.ranksDegraded());
  EXPECT_EQ(index.bookCount(), 513u);
}
