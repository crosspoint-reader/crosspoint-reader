#pragma once
#include <cstdint>
#include <memory>
#include <string>

#include "BookPagePosition.h"
#include "ReaderRenderSpec.h"

class Epub;

// Page count of every spine item for one layout, saved in the book's section cache
// so book-wide page numbers survive a reopen. Counts are recorded as chapters are
// laid out. A table saved for another layout or section format is ignored, and a
// wipe of the section cache removes it.
class BookPageCounts {
  std::unique_ptr<uint16_t[]> counts_;
  int spineCount_ = 0;
  int unknownCount_ = 0;
  uint32_t layoutKey_ = 0;
  std::string path_;
  int unsavedCount_ = 0;
  // Running totals over every spine item with a count, so a lookup does not walk the book.
  uint64_t knownPages_ = 0;
  uint64_t knownBytes_ = 0;
  uint64_t bookBytes_ = 0;
  // The same totals for the items before beforeSpine_, refreshed when the current chapter changes.
  mutable int beforeSpine_ = -1;
  mutable uint64_t knownPagesBefore_ = 0;
  mutable uint64_t knownBytesBefore_ = 0;
  mutable uint64_t bytesBefore_ = 0;

  static uint64_t spineBytes(const Epub& epub, int spine);

 public:
  // Larger books get no table: 2 bytes per spine item must stay a small allocation.
  static constexpr int MAX_SPINE_COUNT = 4096;

  // Covers every layout input that Section validates, plus the section file format.
  // Never 0.
  static uint32_t layoutKeyFor(const ReaderRenderSpec& spec);

  // Load the counts saved for this layout, or start with every count unknown.
  // False if the book has no spine, has more than MAX_SPINE_COUNT items, or the
  // table cannot be allocated.
  bool open(const Epub& epub, uint32_t layoutKey);
  // Saves unsaved counts, then frees the table.
  void close();
  bool isOpen() const { return counts_ != nullptr; }
  uint32_t layoutKey() const { return layoutKey_; }
  bool isKnown(int spine) const;
  // Record the page count of a spine item that has none. Saves every few counts.
  void record(const Epub& epub, int spine, uint16_t pages);
  // Write unsaved counts to the card.
  void flush();
  // First spine item without a count, other than `skip`, searching from `from` to
  // the end and then from the start. -1 if there is none.
  int nextUnknown(int from, int skip) const;
  BookPagePosition locate(const Epub& epub, int spine, int pageInSpine, int spinePages, bool spineExact) const;
};
