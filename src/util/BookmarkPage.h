#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <optional>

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

// The page a jump opens. `section` must be laid out up to the bookmark.
template <typename Section>
int targetPage(const Position& position, const Section& section) {
  if (position.hasOffset) {
    // An image-only page starts at the same offset as the page after it.
    if (position.pageCount > 0 && position.page < section.pageCount &&
        section.getVisibleTextOffsetForPage(position.page) == position.offset) {
      return position.page;
    }
    if (const auto page = section.getPageForVisibleTextOffset(position.offset)) return *page;
  }
  return scaledPage(position, section.estimatedTotalPages());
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

  // Entries of other chapters are turned away before any read from the card.
  template <typename Book>
  bool matches(const BookmarkEntry& bookmark, const Book& book) {
    return chapterOf(bookmark, book) == spineIndex && matches(locate(bookmark, book));
  }

  bool matches(const Position& position) {
    if (position.spineIndex != spineIndex || page < 0 || page >= section.pageCount) return false;
    const bool savedPage = position.pageCount > 0 && position.page == page;
    if (!position.hasOffset) {
      // Pages of an unfinished chapter can only be compared by number.
      if (!complete) return savedPage && position.pageCount == pageCount;
      return scaledPage(position, pageCount) == page;
    }

    if (!loaded) {
      loaded = true;
      start = section.getVisibleTextOffsetForPage(static_cast<uint16_t>(page));
      if (page + 1 < section.pageCount) {
        next = section.getVisibleTextOffsetForPage(static_cast<uint16_t>(page + 1));
      } else if (complete) {
        next = std::numeric_limits<uint32_t>::max();
      }
    }
    if (!start) return false;
    if (savedPage && position.offset == *start) return true;
    if (position.offset < *start) return false;
    if (next) {
      if (position.offset >= *next) return false;
    } else if (position.offset != *start || (position.pageCount > 0 && position.page > page)) {
      // With the next page unknown, only the page's own start is certain, and not even
      // that when the saved page comes later: it may turn out to start here too.
      return false;
    }
    // The saved page still starts at this offset: the bookmark is there, not here.
    return !(position.pageCount > 0 && position.page < section.pageCount &&
             section.getVisibleTextOffsetForPage(position.page) == position.offset);
  }
};

}  // namespace BookmarkPage
