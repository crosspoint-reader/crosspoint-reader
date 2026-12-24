#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "util/BookmarkPage.h"

namespace {
// Chapters of the given byte sizes, with Epub's progress arithmetic.
struct Book {
  std::vector<size_t> sizes;
  mutable int sizeReads = 0;  // on the reader these can read book.bin

  int getSpineItemsCount() const { return static_cast<int>(sizes.size()); }
  size_t getCumulativeSpineItemSize(const int spine) const {
    sizeReads++;
    size_t total = 0;
    for (int i = 0; i <= spine; i++) total += sizes[i];
    return total;
  }
  size_t getBookSize() const { return getCumulativeSpineItemSize(getSpineItemsCount() - 1); }
  int getSpineIndexForSize(const size_t bytes) const {
    for (int i = 0; i < getSpineItemsCount(); i++) {
      if (bytes <= getCumulativeSpineItemSize(i)) return i;
    }
    return getSpineItemsCount() - 1;
  }
  float percentage(const int spine, const int page, const int pageCount) const {
    const float intra = pageCount > 1 ? static_cast<float>(page) / static_cast<float>(pageCount - 1) : 0.0f;
    const size_t before = spine > 0 ? getCumulativeSpineItemSize(spine - 1) : 0;
    return (static_cast<float>(before) + intra * static_cast<float>(sizes[spine])) / static_cast<float>(getBookSize());
  }
};

// A laid-out chapter: the visible-text offset at which each page starts.
struct Section {
  std::vector<uint32_t> starts;
  uint16_t pageCount;
  uint16_t estimate;
  bool building = false;
  bool partial = false;
  mutable int reads = 0;

  explicit Section(std::vector<uint32_t> pageStarts)
      : starts(std::move(pageStarts)),
        pageCount(static_cast<uint16_t>(starts.size())),
        estimate(static_cast<uint16_t>(starts.size())) {}

  uint16_t estimatedTotalPages() const { return estimate; }
  bool isBuilding() const { return building; }
  bool isPartial() const { return partial; }
  std::optional<uint32_t> getVisibleTextOffsetForPage(const uint16_t page) const {
    reads++;
    return page < starts.size() ? std::optional<uint32_t>(starts[page]) : std::nullopt;
  }
  std::optional<uint16_t> getPageForVisibleTextOffset(const uint32_t offset, const bool preferFirst = false) const {
    if (starts.empty() || (partial && offset > starts.back())) return std::nullopt;
    uint16_t result = 0;
    for (size_t i = 0; i < starts.size() && starts[i] <= offset; i++) {
      result = static_cast<uint16_t>(i);
      if (preferFirst && starts[i] == offset) break;
    }
    return result;
  }
};

Section evenSection(const int pages, const uint32_t charsPerPage = 500) {
  std::vector<uint32_t> starts;
  for (int i = 0; i < pages; i++) starts.push_back(static_cast<uint32_t>(i) * charsPerPage);
  return Section(std::move(starts));
}

// Test XPaths end in ".N" when they name offset N; others cannot be resolved.
std::optional<BookmarkPage::Anchor> xpathNames(const int, const std::string& xpath) {
  const auto dot = xpath.rfind("().");
  if (dot == std::string::npos) return std::nullopt;
  return BookmarkPage::Anchor{static_cast<uint32_t>(std::stoul(xpath.substr(dot + 3))),
                              xpath.find("/img") != std::string::npos};
}

// What addBookmark() stores on a page.
BookmarkEntry bookmarkOn(const Book& book, const Section& section, const int spine, const int page) {
  BookmarkEntry entry;
  entry.xpath = "/body/DocFragment[" + std::to_string(spine + 1) + "]/body/p[1]";
  entry.percentage = book.percentage(spine, page, section.estimate);
  entry.computedSpineIndex = static_cast<uint16_t>(spine);
  entry.computedChapterPageCount = section.estimate;
  entry.computedChapterProgress = static_cast<uint16_t>(page);
  entry.hasVisibleTextOffset = true;
  entry.visibleTextOffset = section.starts[page];
  return entry;
}

// A file written by 1.4.x has no offset.
BookmarkEntry withoutOffset(BookmarkEntry entry) {
  entry.hasVisibleTextOffset = false;
  entry.visibleTextOffset = 0;
  return entry;
}

BookmarkEntry percentageOnly(BookmarkEntry entry) {
  entry = withoutOffset(entry);
  entry.computedSpineIndex = 0;
  entry.computedChapterPageCount = 0;
  entry.computedChapterProgress = 0;
  return entry;
}

bool shows(const BookmarkEntry& entry, const Book& book, const Section& section, const int spine, const int page) {
  BookmarkPage::Anchors anchors;
  return BookmarkPage::Matcher(section, spine, page).matches(entry, book, anchors, xpathNames);
}

// Every page of every chapter that shows the bookmark, as "chapter:page".
std::vector<std::string> pagesShowing(const BookmarkEntry& entry, const Book& book,
                                      const std::vector<Section>& chapters) {
  std::vector<std::string> pages;
  for (int spine = 0; spine < static_cast<int>(chapters.size()); spine++) {
    for (int page = 0; page < chapters[spine].pageCount; page++) {
      if (shows(entry, book, chapters[spine], spine, page)) {
        pages.push_back(std::to_string(spine) + ":" + std::to_string(page));
      }
    }
  }
  return pages;
}

int jumpPage(const BookmarkEntry& entry, const Book& book, const Section& section) {
  BookmarkPage::Anchors anchors;
  auto position = BookmarkPage::locate(entry, book);
  anchors.fill(position, entry.xpath, section.estimate, xpathNames);
  return BookmarkPage::targetPage(position, section);
}

// An entry with no offset whose XPath names one.
BookmarkEntry named(BookmarkEntry entry, const uint32_t offset) {
  entry = withoutOffset(entry);
  entry.xpath += "/text()." + std::to_string(offset);
  return entry;
}

std::vector<std::string> only(const int spine, const int page) {
  return {std::to_string(spine) + ":" + std::to_string(page)};
}

// Every bookmark that can be set in the layout shows on its own page and no other,
// and jumping opens that page.
void expectEachPageExact(const Book& book, const std::vector<Section>& chapters, BookmarkEntry (*age)(BookmarkEntry)) {
  for (int spine = 0; spine < static_cast<int>(chapters.size()); spine++) {
    for (int page = 0; page < chapters[spine].pageCount; page++) {
      const auto entry = age(bookmarkOn(book, chapters[spine], spine, page));
      EXPECT_EQ(pagesShowing(entry, book, chapters), only(spine, page)) << "chapter " << spine << " page " << page;
      EXPECT_EQ(jumpPage(entry, book, chapters[spine]), page) << "chapter " << spine << " page " << page;
    }
  }
}

BookmarkEntry asWritten(BookmarkEntry entry) { return entry; }

TEST(BookmarkPage, ChapterBoundary) {
  const Book book{{8000, 8000, 8000}};
  const std::vector<Section> chapters(3, evenSection(15));
  // The last page of one chapter and the first of the next have the same percentage.
  EXPECT_EQ(pagesShowing(bookmarkOn(book, chapters[1], 1, 0), book, chapters), only(1, 0));
  EXPECT_EQ(pagesShowing(bookmarkOn(book, chapters[1], 1, 14), book, chapters), only(1, 14));
}

TEST(BookmarkPage, LargeBookNeighbours) {
  // 300 chapters of 100 KB, 186 pages each: a page is far below the old tolerance.
  const Book book{std::vector<size_t>(300, 100000)};
  const Section section = evenSection(186);
  const auto entry = bookmarkOn(book, section, 0, 11);
  for (int page = 0; page < 186; page++) {
    EXPECT_EQ(shows(entry, book, section, 0, page), page == 11) << page;
  }
  EXPECT_FALSE(shows(entry, book, section, 1, 11));
}

TEST(BookmarkPage, EveryPageExact) {
  // One-page chapters, a two-page one, and chapters too small to tell apart by percentage.
  const Book book{{5000000, 1, 1, 1, 900, 5000000}};
  const std::vector<Section> chapters{evenSection(40), evenSection(1), evenSection(1),
                                      evenSection(1),  evenSection(2), evenSection(40)};
  expectEachPageExact(book, chapters, asWritten);
  expectEachPageExact(book, chapters, withoutOffset);
}

TEST(BookmarkPage, ImageOnlyPageSharesItsOffset) {
  const Book book{{8000}};
  const Section section({0, 100, 100, 200});
  expectEachPageExact(book, {section}, asWritten);
}

TEST(BookmarkPage, ImageOnlyPageKeptWhenThePageEstimateChanges) {
  const Book book{{8000}};
  const Section section({0, 100, 100, 200});
  auto entry = bookmarkOn(book, section, 0, 1);
  entry.computedChapterPageCount = 7;  // saved while the chapter was still being laid out
  EXPECT_EQ(pagesShowing(entry, book, {section}), only(0, 1));
  EXPECT_EQ(jumpPage(entry, book, section), 1);
}

TEST(BookmarkPage, ImageOnlyPageDoesNotClaimTheNextPageWhileBuilding) {
  const Book book{{8000}};
  const Section full({0, 100, 100, 200});
  Section built({0, 100});
  built.estimate = 4;
  built.building = true;
  const auto onText = bookmarkOn(book, full, 0, 2);
  EXPECT_FALSE(shows(onText, book, built, 0, 1));
  EXPECT_TRUE(shows(bookmarkOn(book, full, 0, 1), book, built, 0, 1));
  // Nor does the text page claim a bookmark set on the image page before it.
  Section further({0, 100, 100});
  further.estimate = 4;
  further.building = true;
  EXPECT_FALSE(shows(bookmarkOn(book, full, 0, 1), book, further, 0, 2));
  EXPECT_TRUE(shows(bookmarkOn(book, full, 0, 2), book, further, 0, 2));
}

TEST(BookmarkPage, ReflowKeepsTheText) {
  const Book book{{8000, 8000}};
  const Section before = evenSection(20, 500);
  const std::vector<Section> larger{evenSection(34, 300), evenSection(34, 300)};
  const std::vector<Section> smaller{evenSection(10, 1000), evenSection(10, 1000)};
  const auto entry = bookmarkOn(book, before, 1, 7);  // offset 3500
  EXPECT_EQ(pagesShowing(entry, book, larger), only(1, 11));
  EXPECT_EQ(pagesShowing(entry, book, smaller), only(1, 3));
  EXPECT_EQ(jumpPage(entry, book, larger[1]), 11);
  EXPECT_EQ(jumpPage(entry, book, smaller[1]), 3);
}

TEST(BookmarkPage, ReflowWithUnchangedPageCountKeepsTheText) {
  const Book book{{8000}};
  const Section before({0, 100, 200, 300});
  const Section after({0, 50, 100, 300});
  const auto entry = bookmarkOn(book, before, 0, 2);
  EXPECT_EQ(pagesShowing(entry, book, {after}), only(0, 2));
  EXPECT_EQ(jumpPage(entry, book, after), 2);
}

TEST(BookmarkPage, ReflowWithoutOffsetKeepsTheRelativePosition) {
  const Book book{{8000, 8000}};
  const auto entry = withoutOffset(bookmarkOn(book, evenSection(20), 1, 7));
  for (const int pages : {1, 9, 20, 41}) {
    const std::vector<Section> chapters{evenSection(pages), evenSection(pages)};
    const int expected = (15 * pages) / 40;
    EXPECT_EQ(pagesShowing(entry, book, chapters), only(1, expected)) << pages;
    EXPECT_EQ(jumpPage(entry, book, chapters[1]), expected) << pages;
  }
}

TEST(BookmarkPage, NoChapterOrPage) {
  const Book book{{8000, 8000, 8000}};
  const std::vector<Section> chapters(3, evenSection(15));
  // The XPath names the chapter, which the percentage cannot at a boundary.
  for (const int page : {0, 6, 14}) {
    const auto entry = percentageOnly(bookmarkOn(book, chapters[1], 1, page));
    EXPECT_EQ(pagesShowing(entry, book, chapters), only(1, page)) << page;
    EXPECT_EQ(jumpPage(entry, book, chapters[1]), page) << page;
  }
  auto noXPath = percentageOnly(bookmarkOn(book, chapters[2], 2, 6));
  noXPath.xpath.clear();
  EXPECT_EQ(pagesShowing(noXPath, book, chapters), only(2, 6));
}

TEST(BookmarkPage, OffsetWithoutChapterOrPage) {
  const Book book{{8000, 8000, 8000}};
  const std::vector<Section> chapters(3, evenSection(15));
  auto entry = bookmarkOn(book, chapters[2], 2, 4);
  entry.computedSpineIndex = 0;
  entry.computedChapterPageCount = 0;
  entry.computedChapterProgress = 0;
  EXPECT_EQ(pagesShowing(entry, book, chapters), only(2, 4));
}

TEST(BookmarkPage, BadStoredValues) {
  const Book book{{8000, 8000}};
  const std::vector<Section> chapters(2, evenSection(5));
  BookmarkEntry entry;
  entry.percentage = 7.0f;
  entry.computedSpineIndex = 900;
  entry.computedChapterPageCount = 3;
  entry.xpath = "/body/DocFragment[99999999999]/body";
  EXPECT_EQ(pagesShowing(entry, book, chapters), only(1, 4));
}

TEST(BookmarkPage, UnfinishedChapterNeverClaimsLaterText) {
  const Book book{{8000}};
  const Section full = evenSection(20);
  Section built = evenSection(5);
  built.estimate = 20;
  built.building = true;
  // A bookmark beyond the pages laid out so far is not on the last of them.
  const auto later = bookmarkOn(book, full, 0, 12);
  for (int page = 0; page < 5; page++) EXPECT_FALSE(shows(later, book, built, 0, page)) << page;
  EXPECT_TRUE(shows(bookmarkOn(book, full, 0, 4), book, built, 0, 4));
  EXPECT_TRUE(shows(bookmarkOn(book, full, 0, 2), book, built, 0, 2));
  // Without an offset only the saved page number can be trusted.
  EXPECT_TRUE(shows(withoutOffset(bookmarkOn(book, full, 0, 3)), book, built, 0, 3));
  EXPECT_FALSE(shows(withoutOffset(later), book, built, 0, 4));
  built.building = false;
  built.partial = true;
  EXPECT_FALSE(shows(later, book, built, 0, 4));
}

TEST(BookmarkPage, ReadsNothingForOtherChapters) {
  const Book book{{8000, 8000}};
  const Section section = evenSection(15);
  const auto entry = bookmarkOn(book, section, 1, 3);
  const auto noPage = percentageOnly(entry);  // as another sync client may send it
  BookmarkPage::Anchors anchors;
  BookmarkPage::Matcher matcher(section, 0, 3);
  section.reads = 0;
  book.sizeReads = 0;
  for (int i = 0; i < 100; i++) {
    EXPECT_FALSE(matcher.matches(entry, book, anchors, xpathNames));
    EXPECT_FALSE(matcher.matches(noPage, book, anchors, xpathNames));
  }
  EXPECT_EQ(section.reads, 0);
  EXPECT_EQ(book.sizeReads, 0);
  BookmarkPage::Matcher same(section, 1, 9);
  for (int i = 0; i < 100; i++) EXPECT_FALSE(same.matches(entry, book, anchors, xpathNames));
  EXPECT_EQ(section.reads, 2);
  EXPECT_EQ(book.sizeReads, 0);
}
// 1.4.x and synced entries: the XPath places them once the layout changes.
TEST(BookmarkPage, NoOffsetFollowsTheXPathAfterReflow) {
  const Book book{{8000}};
  const Section before = evenSection(20, 500);
  const Section after({0, 200, 900, 3400, 3600, 9000});  // uneven: a page ratio misses
  const auto entry = named(bookmarkOn(book, before, 0, 7), 3500);
  EXPECT_EQ(pagesShowing(entry, book, {after}), only(0, 3));
  EXPECT_EQ(jumpPage(entry, book, after), 3);
  auto noPage = percentageOnly(entry);
  noPage.xpath = entry.xpath;
  EXPECT_EQ(pagesShowing(noPage, book, {after}), only(0, 3));
  EXPECT_EQ(jumpPage(noPage, book, after), 3);
}

TEST(BookmarkPage, NoOffsetKeepsTheSavedPageWhileTheCountHolds) {
  const Book book{{8000}};
  const Section section = evenSection(20, 500);
  // Older XPaths were derived from the page fraction and can name a neighbour page.
  const auto entry = named(bookmarkOn(book, section, 0, 7), 3100);
  EXPECT_EQ(pagesShowing(entry, book, {section}), only(0, 7));
  EXPECT_EQ(jumpPage(entry, book, section), 7);
}

TEST(BookmarkPage, NoOffsetImageXPathOpensTheImagePage) {
  const Book book{{8000}};
  const Section section({0, 100, 100, 200});
  auto entry = withoutOffset(bookmarkOn(book, evenSection(9), 0, 4));
  entry.xpath += "/img/text().100";
  EXPECT_EQ(pagesShowing(entry, book, {section}), only(0, 1));
  EXPECT_EQ(jumpPage(entry, book, section), 1);
}

TEST(BookmarkPage, NoOffsetIsSeenInAnUnfinishedChapter) {
  const Book book{{8000}};
  Section built = evenSection(9);
  built.estimate = 23;
  built.building = true;
  const auto entry = named(bookmarkOn(book, evenSection(20), 0, 3), 1600);
  EXPECT_TRUE(shows(entry, book, built, 0, 3));
  EXPECT_FALSE(shows(entry, book, built, 0, 2));
  EXPECT_FALSE(shows(entry, book, built, 0, 4));
}

TEST(BookmarkPage, XPathIsReadOncePerEntryAndOnlyWhenNeeded) {
  const Book book{{8000}};
  const Section same = evenSection(20);
  const Section other = evenSection(31);
  int lookups = 0;
  const auto resolve = [&](const int spine, const std::string& xpath) {
    lookups++;
    return xpathNames(spine, xpath);
  };
  BookmarkPage::Anchors anchors;
  const std::vector<BookmarkEntry> entries{named(bookmarkOn(book, same, 0, 7), 3500),
                                           withoutOffset(bookmarkOn(book, same, 0, 9))};
  const auto turnThrough = [&](const Section& section) {
    for (int page = 0; page < section.pageCount; page++) {
      BookmarkPage::Matcher matcher(section, 0, page);
      for (const auto& entry : entries) matcher.matches(entry, book, anchors, resolve);
    }
  };
  turnThrough(same);
  EXPECT_EQ(lookups, 0);
  turnThrough(other);
  turnThrough(other);
  EXPECT_EQ(lookups, 2);
  anchors.forgetFailures();  // the next visit retries only the one that failed
  turnThrough(other);
  EXPECT_EQ(lookups, 3);
}

TEST(BookmarkPage, ToggleFinishesTheLayoutWhenItCouldMissAnEntry) {
  const Book book{{8000, 8000}};
  Section built = evenSection(9);
  built.building = true;
  const std::vector<BookmarkEntry> old{withoutOffset(bookmarkOn(book, evenSection(20), 0, 3))};
  const std::vector<BookmarkEntry> current{bookmarkOn(book, evenSection(20), 0, 3)};
  EXPECT_TRUE(BookmarkPage::toggleNeedsFullLayout(old, book, built, 0, 3));
  EXPECT_FALSE(BookmarkPage::toggleNeedsFullLayout(current, book, built, 0, 3));
  EXPECT_TRUE(BookmarkPage::toggleNeedsFullLayout(current, book, built, 0, 8));
  EXPECT_FALSE(BookmarkPage::toggleNeedsFullLayout(old, book, built, 1, 3));
  built.building = false;
  EXPECT_FALSE(BookmarkPage::toggleNeedsFullLayout(old, book, built, 0, 8));
}

// 1.5.0 to 2.1.0 could save the offset of the page before or after the saved number.
TEST(BookmarkPage, StaleOffsetNextDoorTrustsThePageNumber) {
  const Book book{{8000, 8000}};
  const std::vector<Section> chapters(2, evenSection(15));
  for (int page = 0; page < 15; page++) {
    for (const int stale : {page - 1, page + 1}) {
      if (stale < 0 || stale >= 15) continue;
      auto entry = bookmarkOn(book, chapters[1], 1, page);
      entry.visibleTextOffset = chapters[1].starts[stale];
      EXPECT_EQ(pagesShowing(entry, book, chapters), only(1, page)) << page << " stale " << stale;
      EXPECT_EQ(jumpPage(entry, book, chapters[1]), page) << page << " stale " << stale;
    }
  }
  // After a repagination the offset is all there is.
  auto entry = bookmarkOn(book, chapters[0], 0, 7);
  entry.visibleTextOffset = chapters[0].starts[6];
  EXPECT_EQ(pagesShowing(entry, book, {evenSection(30, 250)}), only(0, 12));
}
TEST(BookmarkPage, BodyOnlyXPathIsTheChapterStartOnlyForTheFirstPage) {
  const Book book{{8000}};
  const Section before = evenSection(20);
  const Section after = evenSection(31);
  const auto resolve = [](int, const std::string&) { return std::make_optional(BookmarkPage::Anchor{}); };
  for (const int page : {0, 9}) {
    auto entry = withoutOffset(bookmarkOn(book, before, 0, page));
    entry.xpath = "/body/DocFragment[1]/body";
    auto position = BookmarkPage::locate(entry, book);
    BookmarkPage::Anchors anchors;
    anchors.fill(position, entry.xpath, after.estimate, resolve);
    EXPECT_EQ(BookmarkPage::targetPage(position, after), page == 0 ? 0 : 14) << page;
  }
}

TEST(BookmarkPage, LookupAllowanceLimitsNewLookupsOnly) {
  const Book book{{8000}};
  const Section before = evenSection(20);
  const Section after = evenSection(31);
  const std::vector<BookmarkEntry> entries{named(bookmarkOn(book, before, 0, 3), 1500),
                                           named(bookmarkOn(book, before, 0, 7), 3500)};
  int lookups = 0;
  const auto resolve = [&](const int spine, const std::string& xpath) {
    lookups++;
    return xpathNames(spine, xpath);
  };
  BookmarkPage::Anchors anchors;
  const auto render = [&](int allowance) {
    BookmarkPage::Matcher matcher(after, 0, 0);
    for (const auto& entry : entries) matcher.matches(entry, book, anchors, resolve, &allowance);
  };
  render(0);
  EXPECT_EQ(lookups, 0);
  render(1);
  EXPECT_EQ(lookups, 1);
  render(1);
  EXPECT_EQ(lookups, 2);
  render(1);
  EXPECT_EQ(lookups, 2);
}

// Until its XPath is looked up an entry is shown nowhere: the page ratio can name another page.
TEST(BookmarkPage, DeferredLookupShowsNoPageThenTheRightOne) {
  const Book book{{8000}};
  const Section after = evenSection(10, 800);
  const auto entry = named(bookmarkOn(book, evenSection(4, 2000), 0, 1), 7200);
  BookmarkPage::Anchors anchors;
  const auto shownOn = [&](const int allowance) {
    std::vector<int> pages;
    for (int page = 0; page < after.pageCount; page++) {
      int left = allowance;
      BookmarkPage::Matcher matcher(after, 0, page);
      if (matcher.matches(entry, book, anchors, xpathNames, &left)) pages.push_back(page);
    }
    return pages;
  };
  EXPECT_EQ(shownOn(0), std::vector<int>{});
  EXPECT_EQ(shownOn(1), std::vector<int>{9});
  EXPECT_EQ(shownOn(0), std::vector<int>{9});
}

}  // namespace
