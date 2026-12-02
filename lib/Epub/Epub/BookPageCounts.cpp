#include "BookPageCounts.h"

#include <HalStorage.h>
#include <Logging.h>
#include <Memory.h>
#include <Serialization.h>

#include <algorithm>

#include "Epub.h"
#include "Section.h"

namespace {
constexpr uint8_t FILE_VERSION = 1;
// Counts recorded between saves. A reset loses at most these, not the whole table.
constexpr int SAVE_EVERY = 8;

uint64_t minus(const uint64_t a, const uint64_t b) { return a > b ? a - b : 0; }
}  // namespace

uint32_t BookPageCounts::layoutKeyFor(const ReaderRenderSpec& spec) {
  const uint32_t key = (readerRenderSpecSignature(spec) ^ Section::fileVersion()) * 16777619U;
  return key == 0 ? 1 : key;
}

uint64_t BookPageCounts::spineBytes(const Epub& epub, const int spine) {
  const size_t before = spine > 0 ? epub.getCumulativeSpineItemSize(spine - 1) : 0;
  return minus(epub.getCumulativeSpineItemSize(spine), before);
}

bool BookPageCounts::open(const Epub& epub, const uint32_t layoutKey) {
  close();
  const int spineCount = epub.getSpineItemsCount();
  if (spineCount <= 0 || spineCount > MAX_SPINE_COUNT) return false;
  counts_ = makeUniqueNoThrow<uint16_t[]>(static_cast<size_t>(spineCount));
  if (!counts_) {
    LOG_ERR("BPC", "OOM: page counts for %d spine items", spineCount);
    return false;
  }
  spineCount_ = spineCount;
  layoutKey_ = layoutKey;
  path_ = epub.getCachePath() + "/sections/book_pages.bin";
  bookBytes_ = epub.getBookSize();
  std::fill_n(counts_.get(), spineCount_, BOOK_PAGES_UNKNOWN);
  unknownCount_ = spineCount_;

  // A reset between the two steps of flush() leaves only the complete new table.
  const std::string tmpPath = path_ + ".tmp";
  if (Storage.exists(tmpPath.c_str())) {
    if (Storage.exists(path_.c_str())) {
      Storage.remove(tmpPath.c_str());
    } else {
      Storage.rename(tmpPath.c_str(), path_.c_str());
    }
  }
  HalFile file;
  if (!Storage.openFileForRead("BPC", path_, file)) return true;
  uint8_t version = 0;
  uint32_t savedKey = 0;
  uint16_t savedCount = 0;
  const size_t tableBytes = static_cast<size_t>(spineCount_) * sizeof(uint16_t);
  if (!serialization::tryReadPod(file, version) || !serialization::tryReadPod(file, savedKey) ||
      !serialization::tryReadPod(file, savedCount) || version != FILE_VERSION || savedKey != layoutKey ||
      savedCount != spineCount_ || file.read(counts_.get(), tableBytes) != static_cast<int>(tableBytes)) {
    // Saved for another layout, or damaged: count again.
    std::fill_n(counts_.get(), spineCount_, BOOK_PAGES_UNKNOWN);
    return true;
  }
  for (int i = 0; i < spineCount_; i++) {
    if (counts_[i] == BOOK_PAGES_UNKNOWN) continue;
    --unknownCount_;
    knownPages_ += counts_[i];
    knownBytes_ += spineBytes(epub, i);
  }
  LOG_DBG("BPC", "Loaded page counts: %d of %d spine items unknown", unknownCount_, spineCount_);
  return true;
}

void BookPageCounts::close() {
  flush();
  counts_.reset();
  spineCount_ = 0;
  unknownCount_ = 0;
  unsavedCount_ = 0;
  knownPages_ = 0;
  knownBytes_ = 0;
  beforeSpine_ = -1;
}

bool BookPageCounts::isKnown(const int spine) const {
  return isOpen() && spine >= 0 && spine < spineCount_ && counts_[spine] != BOOK_PAGES_UNKNOWN;
}

void BookPageCounts::record(const Epub& epub, const int spine, const uint16_t pages) {
  if (!isOpen() || spine < 0 || spine >= spineCount_ || pages == BOOK_PAGES_UNKNOWN || isKnown(spine)) return;
  counts_[spine] = pages;
  --unknownCount_;
  const uint64_t bytes = spineBytes(epub, spine);
  knownPages_ += pages;
  knownBytes_ += bytes;
  if (spine < beforeSpine_) {
    knownPagesBefore_ += pages;
    knownBytesBefore_ += bytes;
  }
  if (++unsavedCount_ >= SAVE_EVERY || unknownCount_ == 0) flush();
}

void BookPageCounts::flush() {
  if (!isOpen() || unsavedCount_ == 0) return;
  // Written beside the table and renamed over it, so a reset never leaves half a table.
  const std::string tmpPath = path_ + ".tmp";
  const size_t tableBytes = static_cast<size_t>(spineCount_) * sizeof(uint16_t);
  bool written = false;
  {
    HalFile file;
    if (Storage.openFileForWrite("BPC", tmpPath, file)) {
      written = serialization::tryWritePod(file, FILE_VERSION) && serialization::tryWritePod(file, layoutKey_) &&
                serialization::tryWritePod(file, static_cast<uint16_t>(spineCount_)) &&
                file.write(reinterpret_cast<const uint8_t*>(counts_.get()), tableBytes) == tableBytes;
      written &= file.close();
    }
  }
  if (!written) {
    LOG_ERR("BPC", "Failed to write page counts");
    Storage.remove(tmpPath.c_str());
    return;
  }
  Storage.remove(path_.c_str());
  if (!Storage.rename(tmpPath.c_str(), path_.c_str())) {
    // Keep the temporary file: it may be the only complete table left, and open() recovers it.
    LOG_ERR("BPC", "Failed to replace page counts");
    return;
  }
  unsavedCount_ = 0;
}

int BookPageCounts::nextUnknown(const int from, const int skip) const {
  if (!isOpen() || unknownCount_ == 0) return -1;
  const int start = from > 0 && from < spineCount_ ? from : 0;
  for (int n = 0; n < spineCount_; n++) {
    const int i = (start + n) % spineCount_;
    if (i != skip && counts_[i] == BOOK_PAGES_UNKNOWN) return i;
  }
  return -1;
}

BookPagePosition BookPageCounts::locate(const Epub& epub, const int spine, const int pageInSpine, const int spinePages,
                                        const bool spineExact) const {
  if (!isOpen() || spine < 0 || spine >= spineCount_) return {pageInSpine + 1, std::max(spinePages, 1), false};
  if (spine != beforeSpine_) {
    // Once per chapter change: the totals for the items before it.
    beforeSpine_ = spine;
    knownPagesBefore_ = 0;
    knownBytesBefore_ = 0;
    bytesBefore_ = spine > 0 ? epub.getCumulativeSpineItemSize(spine - 1) : 0;
    for (int i = 0; i < spine; i++) {
      if (counts_[i] == BOOK_PAGES_UNKNOWN) continue;
      knownPagesBefore_ += counts_[i];
      knownBytesBefore_ += spineBytes(epub, i);
    }
  }

  const bool currentKnown = counts_[spine] != BOOK_PAGES_UNKNOWN;
  const uint64_t currentBytes = spineBytes(epub, spine);
  BookPageTotals others;
  others.knownPages = minus(knownPages_, currentKnown ? counts_[spine] : 0);
  others.knownBytes = minus(knownBytes_, currentKnown ? currentBytes : 0);
  others.unknownBytes = minus(minus(bookBytes_, knownBytes_), currentKnown ? 0 : currentBytes);
  others.knownPagesBefore = knownPagesBefore_;
  others.unknownBytesBefore = minus(bytesBefore_, knownBytesBefore_);
  others.othersKnown = unknownCount_ == (currentKnown ? 0 : 1);
  // A recorded count is exact even while the chapter on screen is still building.
  return estimateBookPage(others, currentBytes, pageInSpine, currentKnown ? counts_[spine] : spinePages,
                          currentKnown || spineExact);
}
