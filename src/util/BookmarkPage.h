#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <optional>
#include <string>
#include <vector>

#include "../BookmarkEntry.h"

// Which page holds a bookmark. The page icon, the toggle and the jump all ask here,
// so a bookmark belongs to at most one page of a layout.
namespace BookmarkPage {

struct Position {
  int spineIndex = -1;
  bool hasOffset = false;
  uint32_t offset = 0;     // visible-text offset; independent of the layout
  uint16_t page = 0;       // page and page count when the bookmark was made
  uint16_t pageCount = 0;  // 0: no saved page, only chapterProgress
  float chapterProgress = 0.0f;
  // Entries without an offset: the offset their XPath names, filled in by Anchors.
  bool hasAnchor = false;
  bool anchorIsImage = false;
  uint32_t anchor = 0;
};

struct Anchor {
  uint32_t offset = 0;
  bool image = false;
};

// A jump from the bookmark list. The XPath travels along so the reader can resolve it.
struct Jump {
  Position position;
  std::string xpath;
};

// 1.4.0 saved "/body/DocFragment[n]/body" when it could not build an XPath, on any page.
inline bool namesOnlyTheBody(const std::string& xpath) {
  return xpath.size() >= 6 && xpath.compare(xpath.size() - 6, 6, "]/body") == 0;
}

// Offsets resolved from XPaths, kept in memory so each entry is looked up once.
// The bookmark file is never changed by this.
class Anchors {
  struct Item {
    int spineIndex;
    std::string xpath;
    std::optional<Anchor> anchor;
  };
  std::vector<Item> items;

 public:
  // `resolve(spineIndex, xpath)` returns std::optional<Anchor>; it reads the whole
  // chapter. It is not called while the saved page count still holds, nor once
  // `lookupsLeft`, when given, is used up.
  template <typename Resolve>
  void fill(Position& position, const std::string& xpath, const int pageCount, Resolve&& resolve,
            int* lookupsLeft = nullptr) {
    if (position.hasOffset || position.spineIndex < 0 || xpath.empty()) return;
    if (position.page > 0 && namesOnlyTheBody(xpath)) return;
    if (position.pageCount > 0 && position.pageCount == pageCount) return;
    auto item = std::find_if(items.begin(), items.end(),
                             [&](const Item& i) { return i.spineIndex == position.spineIndex && i.xpath == xpath; });
    if (item == items.end()) {
      if (lookupsLeft) {
        if (--*lookupsLeft < 0) {
          position.spineIndex = -1;  // not looked up yet: show it on no page rather than guess
          return;
        }
      }
      items.push_back({position.spineIndex, xpath, resolve(position.spineIndex, xpath)});
      item = items.end() - 1;
    }
    if (!item->anchor) return;
    position.hasAnchor = true;
    position.anchor = item->anchor->offset;
    position.anchorIsImage = item->anchor->image;
  }

  // Lets a new chapter visit retry lookups that failed, for example for lack of memory.
  void forgetFailures() {
    items.erase(std::remove_if(items.begin(), items.end(), [](const Item& i) { return !i.anchor; }), items.end());
  }
};

// The chapter a bookmark belongs to. Only an entry with neither a chapter nor an XPath
// needs to search the book's size table.
template <typename Book>
int chapterOf(const BookmarkEntry& bookmark, const Book& book) {
  const int spineCount = book.getSpineItemsCount();
  if (bookmark.computedChapterPageCount > 0 && bookmark.computedSpineIndex < spineCount) {
    return bookmark.computedSpineIndex;
  }
  constexpr char PREFIX[] = "/body/DocFragment[";
  const char* found = std::strstr(bookmark.xpath.c_str(), PREFIX);
  const long fragment = found ? std::strtol(found + sizeof(PREFIX) - 1, nullptr, 10) : 0;
  if (fragment > 0 && fragment <= spineCount) return static_cast<int>(fragment - 1);
  const float percentage = bookmark.percentage > 0.0f ? std::min(bookmark.percentage, 1.0f) : 0.0f;
  return book.getSpineIndexForSize(static_cast<size_t>(static_cast<float>(book.getBookSize()) * percentage));
}

// Book is Epub, or a test double.
template <typename Book>
Position locate(const BookmarkEntry& bookmark, const Book& book) {
  Position position;
  position.hasOffset = bookmark.hasVisibleTextOffset;
  position.offset = bookmark.visibleTextOffset;

  position.spineIndex = chapterOf(bookmark, book);
  if (bookmark.computedChapterPageCount > 0 && bookmark.computedSpineIndex < book.getSpineItemsCount() &&
      bookmark.computedChapterProgress < bookmark.computedChapterPageCount) {
    position.page = bookmark.computedChapterProgress;
    position.pageCount = bookmark.computedChapterPageCount;
    return position;
  }
  if (position.spineIndex < 0) return position;

  // Other sync clients may send no chapter or page: place these by the percentage.
  const size_t bookSize = book.getBookSize();
  const float percentage = bookmark.percentage > 0.0f ? std::min(bookmark.percentage, 1.0f) : 0.0f;
  const size_t target = static_cast<size_t>(static_cast<float>(bookSize) * percentage);
  const size_t before = position.spineIndex > 0 ? book.getCumulativeSpineItemSize(position.spineIndex - 1) : 0;
  const size_t size = book.getCumulativeSpineItemSize(position.spineIndex) - before;
  if (size > 0 && target > before) {
    position.chapterProgress = std::min(1.0f, static_cast<float>(target - before) / static_cast<float>(size));
  }
  return position;
}

// The page of a chapter with `pageCount` pages at the saved relative position. Unchanged
// page counts give back the saved page.
inline int scaledPage(const Position& position, const int pageCount) {
  if (pageCount <= 0) return 0;
  const int page = position.pageCount > 0
                       ? static_cast<int>((2ULL * position.page + 1) * pageCount / (2ULL * position.pageCount))
                       : static_cast<int>(position.chapterProgress * static_cast<float>(pageCount - 1) + 0.5f);
  return std::clamp(page, 0, pageCount - 1);
}

// Whether the saved page number places a bookmark that has an offset. It does while that
// page still starts at the offset. With an unchanged page count it also does when the
// page next to it starts there: 1.5.0 to 2.1.0 could save one page's offset with its
// neighbour's number when a page turn was queued.
template <typename Section>
bool savedPageHolds(const Position& position, const Section& section, const int pageCount) {
  if (position.pageCount == 0 || position.page >= section.pageCount) return false;
  const auto startsHere = [&](const int page) {
    return page >= 0 && page < section.pageCount &&
           section.getVisibleTextOffsetForPage(static_cast<uint16_t>(page)) == position.offset;
  };
  if (startsHere(position.page)) return true;
  return position.pageCount == pageCount && (startsHere(position.page - 1) || startsHere(position.page + 1));
}

// The page a jump opens. `section` must be laid out up to the bookmark.
template <typename Section>
int targetPage(const Position& position, const Section& section) {
  const int pageCount = section.estimatedTotalPages();
  if (position.hasOffset) {
    if (savedPageHolds(position, section, pageCount)) return position.page;
    if (const auto page = section.getPageForVisibleTextOffset(position.offset)) return *page;
  } else if (position.pageCount > 0 && position.pageCount == pageCount) {
    return position.page;
  } else if (position.hasAnchor) {
    // An image-only page starts at the same offset as the page after it.
    if (const auto page = section.getPageForVisibleTextOffset(position.anchor, position.anchorIsImage)) return *page;
  }
  return scaledPage(position, pageCount);
}

// Answers for one shown page. Reads that page's text range once, and only if a
// bookmark of this chapter needs it.
template <typename Section>
class Matcher {
  const Section& section;
  const int spineIndex;
  const int page;
  const int pageCount;
  const bool complete;
  bool loaded = false;
  std::optional<uint32_t> start;
  std::optional<uint32_t> next;

 public:
  Matcher(const Section& section, const int spineIndex, const int page)
      : section(section),
        spineIndex(spineIndex),
        page(page),
        pageCount(section.estimatedTotalPages()),
        complete(!section.isBuilding() && !section.isPartial()) {}

  // Entries of other chapters are turned away first; only one with neither a chapter nor
  // an XPath reads the card to learn that.
  template <typename Book, typename Resolve>
  bool matches(const BookmarkEntry& bookmark, const Book& book, Anchors& anchors, Resolve&& resolve,
               int* lookupsLeft = nullptr) {
    if (chapterOf(bookmark, book) != spineIndex) return false;
    Position position = locate(bookmark, book);
    anchors.fill(position, bookmark.xpath, pageCount, resolve, lookupsLeft);
    return matches(position);
  }

  bool matches(const Position& position) {
    if (position.spineIndex != spineIndex || page < 0 || page >= section.pageCount) return false;
    const bool savedPage = position.pageCount > 0 && position.page == page;
    if (!position.hasOffset) {
      if (position.pageCount > 0 && position.pageCount == pageCount) return savedPage;
      if (position.hasAnchor && !position.anchorIsImage) return holds(position.anchor, 0);
      // Pages of an unfinished chapter have no stable ratio.
      return complete && targetPage(position, section) == page;
    }

    if (!load()) return false;
    if (savedPage && position.offset == *start) return true;
    if (savedPage && savedPageHolds(position, section, pageCount)) return true;
    if (!holds(position.offset, position.pageCount > 0 ? position.page : 0)) return false;
    // The saved page places this bookmark somewhere else.
    return savedPage || !savedPageHolds(position, section, pageCount);
  }

 private:
  bool load() {
    if (!loaded) {
      loaded = true;
      start = section.getVisibleTextOffsetForPage(static_cast<uint16_t>(page));
      if (page + 1 < section.pageCount) {
        next = section.getVisibleTextOffsetForPage(static_cast<uint16_t>(page + 1));
      } else if (complete) {
        next = std::numeric_limits<uint32_t>::max();
      }
    }
    return start.has_value();
  }

  // Whether the shown page's text holds `offset`. With the next page unknown only the
  // page's own start is certain, and not even that when `laterPage` is past it.
  bool holds(const uint32_t offset, const int laterPage) {
    if (!load() || offset < *start) return false;
    if (next) return offset < *next;
    return offset == *start && laterPage <= page;
  }
};

// Whether a toggle must finish laying out the chapter first. Without that an entry with
// no offset, or one past the last laid-out page, can be missed and added a second time.
template <typename Section, typename Book>
bool toggleNeedsFullLayout(const std::vector<BookmarkEntry>& bookmarks, const Book& book, const Section& section,
                           const int spineIndex, const int page) {
  if (!section.isBuilding() && !section.isPartial()) return false;
  const bool lastLaidOut = page + 1 >= section.pageCount;
  return std::any_of(bookmarks.begin(), bookmarks.end(), [&](const BookmarkEntry& bookmark) {
    return (lastLaidOut || !bookmark.hasVisibleTextOffset) && chapterOf(bookmark, book) == spineIndex;
  });
}

}  // namespace BookmarkPage
