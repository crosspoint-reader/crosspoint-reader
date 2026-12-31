#include <HalStorage.h>
#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <new>
#include <string>
#include <vector>

#include "Epub/BookMetadataCache.h"
#include "ZipFile.h"
#include "test/ScopedTempDir.h"

// Counting allocator: heap bytes allocated while `counting` is set and not yet freed.
namespace heap {
bool counting = false;
size_t live = 0;

struct alignas(std::max_align_t) Header {
  size_t size;
  bool counted;
};

void* allocate(const size_t size) {
  auto* header = static_cast<Header*>(std::malloc(sizeof(Header) + size));
  if (!header) return nullptr;
  header->size = size;
  header->counted = counting;
  if (counting) live += size;
  return header + 1;
}

void release(void* p) {
  if (!p) return;
  auto* header = static_cast<Header*>(p) - 1;
  if (header->counted) live -= header->size;
  std::free(header);
}
}  // namespace heap

void* operator new(const size_t size) {
  void* p = heap::allocate(size);
  if (!p) throw std::bad_alloc();
  return p;
}
void* operator new[](const size_t size) { return operator new(size); }
void* operator new(const size_t size, const std::nothrow_t&) noexcept { return heap::allocate(size); }
void* operator new[](const size_t size, const std::nothrow_t&) noexcept { return heap::allocate(size); }
void operator delete(void* p) noexcept { heap::release(p); }
void operator delete[](void* p) noexcept { heap::release(p); }
void operator delete(void* p, size_t) noexcept { heap::release(p); }
void operator delete[](void* p, size_t) noexcept { heap::release(p); }

namespace {

std::string chapterHref(const int i) { return "OEBPS/Text/chapter" + std::to_string(i) + ".xhtml"; }
// Empty chapters, some across the window edge at item 32, give equal running totals.
uint32_t chapterBytes(const int i) {
  return (i % 37 == 5 || (i >= 30 && i < 35)) ? 0 : 1500 + static_cast<uint32_t>(i) * 7919 % 30000;
}

// Writes book.bin through the cache's own writer; returns every chapter's cumulative size.
std::vector<uint32_t> buildBook(const std::string& dir, const int spineCount,
                                const BookMetadataCache::BookMetadata& metadata = {}) {
  zipEntrySizes.clear();
  std::vector<uint32_t> cumulative;
  for (int i = 0; i < spineCount; i++) {
    zipEntrySizes[chapterHref(i)] = chapterBytes(i);
    cumulative.push_back((i > 0 ? cumulative.back() : 0) + chapterBytes(i));
  }
  BookMetadataCache cache(dir);
  EXPECT_TRUE(cache.beginWrite() && cache.beginContentOpfPass());
  for (int i = 0; i < spineCount; i++) cache.createSpineEntry(chapterHref(i));
  EXPECT_TRUE(cache.endContentOpfPass() && cache.beginTocPass());
  for (int i = 0; i < spineCount; i++) cache.createTocEntry("Chapter " + std::to_string(i), chapterHref(i), "", 1);
  EXPECT_TRUE(cache.endTocPass() && cache.endWrite());
  EXPECT_TRUE(cache.buildBookBin("book.epub", metadata));
  EXPECT_TRUE(cache.cleanupTmpFiles());
  return cumulative;
}

}  // namespace

// A loaded book must not hold heap per chapter: 5,000 chapters may hold at most 1 KB more than 30.
TEST(BookMetadataCacheHeap, ResidentHeapDoesNotGrowWithSpineCount) {
  size_t resident[2] = {};
  for (const int spineCount : {30, 5000}) {
    const ScopedTempDir tempDir;
    const auto cacheDir = tempDir.path().string();
    const std::vector<uint32_t> cumulative = buildBook(cacheDir, spineCount);
    BookMetadataCache cache(cacheDir);
    heap::live = 0;
    heap::counting = true;
    EXPECT_TRUE(cache.load());
    const size_t loaded = heap::live;
    for (int i = 0; i < spineCount; i++) EXPECT_EQ(cache.getCumulativeSize(i), cumulative[i]) << "spine " << i;
    EXPECT_EQ(heap::live, loaded) << spineCount << " chapters";
    heap::counting = false;
    resident[spineCount == 5000] = loaded;
  }
  EXPECT_LE(resident[1], resident[0] + 1024) << "30 chapters: " << resident[0] << " B";
}

// book.bin cut short inside a window: the window answers the total before it, never less.
TEST(BookMetadataCacheSizes, TruncatedWindowFallsBackToTheTotalBeforeIt) {
  const ScopedTempDir tempDir;
  const auto cacheDir = tempDir.path().string();
  const std::vector<uint32_t> cumulative = buildBook(cacheDir, 100);
  const auto path = tempDir.path() / "book.bin";
  std::ifstream in(path, std::ios::binary);
  const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  const size_t href = bytes.find(chapterHref(64));
  ASSERT_NE(href, std::string::npos);
  BookMetadataCache cache(cacheDir);
  ASSERT_TRUE(cache.load());
  EXPECT_EQ(cache.getCumulativeSize(0), cumulative[0]);
  std::filesystem::resize_file(path, href + chapterHref(64).size());  // just before item 64's size
  EXPECT_EQ(cache.getCumulativeSize(63), cumulative[63]);
  EXPECT_EQ(cache.getCumulativeSize(64), cumulative[63]);
  // A lookup into that window tries the refill once and keeps the fallback; the next lookup retries.
  for (int attempt = 0; attempt < 2; attempt++) {
    const int opens = Storage.readOpens;
    EXPECT_EQ(cache.getSpineIndexForSize(cumulative[70]), 95);
    EXPECT_EQ(Storage.readOpens - opens, 1) << "attempt " << attempt;
  }
}

// The lookup answers what a scan of every item answers, for every boundary, and reads at most one window.
TEST(BookMetadataCacheSizes, SpineIndexForSizeMatchesLinearScan) {
  for (const int spineCount : {100, 5000}) {
    const ScopedTempDir tempDir;
    const auto cacheDir = tempDir.path().string();
    const std::vector<uint32_t> cumulative = buildBook(cacheDir, spineCount);
    BookMetadataCache scanned(cacheDir);
    BookMetadataCache cache(cacheDir);
    ASSERT_TRUE(scanned.load() && cache.load());
    std::vector<uint32_t> totals;
    for (int i = 0; i < spineCount; i++) totals.push_back(scanned.getCumulativeSize(i));
    const uint32_t bookSize = cumulative.back();
    std::vector<uint32_t> targets = {0, bookSize - 1, bookSize, bookSize + 1, 0};
    for (const uint32_t total : cumulative) targets.insert(targets.end(), {total - 1, total, total + 1});
    for (const uint32_t size : targets) {
      int expected = -1;
      for (int i = 0; i < spineCount && expected < 0; i++) {
        if (totals[i] >= size) expected = i;
      }
      const int opens = Storage.readOpens;
      EXPECT_EQ(cache.getSpineIndexForSize(size), expected) << spineCount << " items, size " << size;
      EXPECT_LE(Storage.readOpens - opens, 1) << spineCount << " items, size " << size;
    }
  }
}

TEST(BookMetadataCacheSizes, CachedProgressReadsOnlyRequiredSpines) {
  for (const int count : {30, 5000}) {
    const ScopedTempDir tempDir;
    const auto dir = tempDir.path().string();
    const auto cumulative = buildBook(dir, count);
    uint32_t before = 0, through = 0, total = 0, first = 0;
    for (const int spine : {0, 5, count - 1, count}) {
      uint16_t spineCount = 0;
      ASSERT_TRUE(BookMetadataCache::readProgressSizes(dir, spine, before, through, total, first, &spineCount));
      EXPECT_EQ(spineCount, count);
      EXPECT_EQ(first, cumulative.front());
      EXPECT_EQ(total, cumulative.back());
      EXPECT_EQ(before, spine ? cumulative[spine - 1] : 0);
      EXPECT_EQ(through, cumulative[std::min(spine, count - 1)]);
    }
    EXPECT_FALSE(BookMetadataCache::readProgressSizes(dir, count + 1, before, through, total, first));
    std::filesystem::resize_file(tempDir.path() / "book.bin", 8);
    EXPECT_FALSE(BookMetadataCache::readProgressSizes(dir, 0, before, through, total, first));
  }
}

// A nav title with soft hyphens (Calibre adds them to every HTML file) is stored without them.
TEST(BookMetadataCacheToc, TitleIsStoredWithoutSoftHyphens) {
  const ScopedTempDir tempDir;
  zipEntrySizes.clear();
  zipEntrySizes[chapterHref(0)] = 1000;
  BookMetadataCache cache(tempDir.path().string());
  ASSERT_TRUE(cache.beginWrite() && cache.beginContentOpfPass());
  cache.createSpineEntry(chapterHref(0));
  ASSERT_TRUE(cache.endContentOpfPass() && cache.beginTocPass());
  cache.createTocEntry(
      "\xC2\xAD"
      "Ca\xC2\xADp\xC3\xADtu\xC2\xADlo 1\xC2\xAD"
      // A soft hyphen between a letter and its combining mark must not stop them composing.
      " caf"
      "e\xC2\xAD\xCC\x81",
      chapterHref(0), "", 1);
  ASSERT_TRUE(cache.endTocPass() && cache.endWrite());
  ASSERT_TRUE(cache.buildBookBin("book.epub", {}));
  ASSERT_TRUE(cache.load());
  EXPECT_EQ(cache.getTocEntry(0).title, "Cap\xC3\xADtulo 1 caf\xC3\xA9");
}

// Books with 400 or more spine items find a TOC entry's chapter through the hash index.
TEST(BookMetadataCacheToc, EntriesPointAtTheirSpineItemWithAndWithoutTheIndex) {
  for (const int spineCount : {30, 1000}) {
    const ScopedTempDir tempDir;
    BookMetadataCache cache(tempDir.path().string());
    ASSERT_TRUE(cache.beginWrite() && cache.beginContentOpfPass());
    for (int i = 0; i < spineCount; i++) cache.createSpineEntry(chapterHref(i));
    ASSERT_TRUE(cache.endContentOpfPass() && cache.beginTocPass());
    for (int i = spineCount - 1; i >= 0; i--) cache.createTocEntry("Chapter", chapterHref(i), "", 1);
    cache.createTocEntry("Missing", "OEBPS/Text/missing.xhtml", "", 1);
    ASSERT_TRUE(cache.endTocPass() && cache.endWrite());
    ASSERT_TRUE(cache.buildBookBin("book.epub", {}));
    ASSERT_TRUE(cache.load());
    for (int i = 0; i < spineCount; i++) {
      EXPECT_EQ(cache.getTocEntry(i).spineIndex, spineCount - 1 - i) << spineCount << " chapters, entry " << i;
    }
    EXPECT_EQ(cache.getTocEntry(spineCount).spineIndex, -1) << spineCount << " chapters";
  }
}

// An optimized EPUB carries the original file's KOReader ID; sync reads it by cache path.
TEST(BookMetadataCacheOriginalId, StoredIdIsReadByCachePath) {
  const ScopedTempDir tempDir;
  const std::string dir = tempDir.path().string();
  BookMetadataCache::BookMetadata metadata;
  metadata.originalDocumentId = "0123456789abcdef0123456789abcdef";
  buildBook(dir, 3, metadata);

  EXPECT_EQ(BookMetadataCache::readOriginalDocumentId(dir), "0123456789abcdef0123456789abcdef");
}

TEST(BookMetadataCacheOriginalId, EmptyWhenNoIdWasStored) {
  const ScopedTempDir tempDir;
  const std::string dir = tempDir.path().string();
  buildBook(dir, 3);

  EXPECT_TRUE(BookMetadataCache::readOriginalDocumentId(dir).empty());
}

TEST(BookMetadataCacheOriginalId, EmptyWhenThereIsNoCache) {
  const ScopedTempDir tempDir;

  EXPECT_TRUE(BookMetadataCache::readOriginalDocumentId(tempDir.path().string()).empty());
}

// A cache whose ID length is one too long reaches into the lookup table; it must give no ID.
TEST(BookMetadataCacheOriginalId, IdThatCrossesTheMetadataBoundaryIsRejected) {
  const ScopedTempDir tempDir;
  const std::string dir = tempDir.path().string();
  BookMetadataCache::BookMetadata metadata;
  metadata.originalDocumentId = "0123456789abcdef0123456789abcdef";
  buildBook(dir, 3, metadata);

  const std::string path = dir + "/book.bin";
  std::string bytes;
  {
    std::ifstream in(path, std::ios::binary);
    bytes.assign(std::istreambuf_iterator<char>(in), {});
  }
  // The four bytes before the ID hold its length (32). Make it 33.
  const size_t idAt = bytes.find(metadata.originalDocumentId);
  ASSERT_NE(idAt, std::string::npos);
  ASSERT_EQ(bytes[idAt - 4], 32);
  bytes[idAt - 4] = 33;
  {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  }

  EXPECT_TRUE(BookMetadataCache::readOriginalDocumentId(dir).empty());
}

// One damaged ID byte keeps the length and the table boundary right; the lookup must still give no ID.
TEST(BookMetadataCacheOriginalId, IdWithANonHexByteIsRejected) {
  const ScopedTempDir tempDir;
  const std::string dir = tempDir.path().string();
  BookMetadataCache::BookMetadata metadata;
  metadata.originalDocumentId = "0123456789abcdef0123456789abcdef";
  buildBook(dir, 3, metadata);

  const std::string path = dir + "/book.bin";
  std::string bytes;
  {
    std::ifstream in(path, std::ios::binary);
    bytes.assign(std::istreambuf_iterator<char>(in), {});
  }
  const size_t idAt = bytes.find(metadata.originalDocumentId);
  ASSERT_NE(idAt, std::string::npos);
  bytes[idAt + 5] = 'q';
  {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  }

  EXPECT_TRUE(BookMetadataCache::readOriginalDocumentId(dir).empty());
}

// The parser stores lower case; the server holds lower-case IDs, so an upper-case digit means a damaged cache.
TEST(BookMetadataCacheOriginalId, IdWithAnUpperCaseDigitIsRejected) {
  const ScopedTempDir tempDir;
  const std::string dir = tempDir.path().string();
  BookMetadataCache::BookMetadata metadata;
  metadata.originalDocumentId = "0123456789abcdef0123456789abcdef";
  buildBook(dir, 3, metadata);

  const std::string path = dir + "/book.bin";
  std::string bytes;
  {
    std::ifstream in(path, std::ios::binary);
    bytes.assign(std::istreambuf_iterator<char>(in), {});
  }
  const size_t idAt = bytes.find(metadata.originalDocumentId);
  ASSERT_NE(idAt, std::string::npos);
  ASSERT_EQ(bytes[idAt + 10], 'a');
  bytes[idAt + 10] = 'A';
  {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  }

  EXPECT_TRUE(BookMetadataCache::readOriginalDocumentId(dir).empty());
}

// A failed cache move leaves the book's cache in the old folder; the lookup follows the reader there.
TEST(BookMetadataCacheOriginalId, ReadsTheLegacyFolderWhenTheKeyedFolderIsMissing) {
  const ScopedTempDir tempDir;
  const std::string legacy = tempDir.path().string();
  const std::string keyed = legacy + "_keyed";
  BookMetadataCache::BookMetadata metadata;
  metadata.originalDocumentId = "0123456789abcdef0123456789abcdef";
  buildBook(legacy, 3, metadata);

  EXPECT_EQ(BookMetadataCache::readOriginalDocumentId(keyed, legacy), "0123456789abcdef0123456789abcdef");
}

// The keyed folder wins when it exists, as it does for the reader, even if it holds no ID.
TEST(BookMetadataCacheOriginalId, KeyedFolderWinsOverTheLegacyFolder) {
  const ScopedTempDir keyedDir;
  const ScopedTempDir legacyDir;
  BookMetadataCache::BookMetadata metadata;
  metadata.originalDocumentId = "0123456789abcdef0123456789abcdef";
  buildBook(keyedDir.path().string(), 3);
  buildBook(legacyDir.path().string(), 3, metadata);

  EXPECT_TRUE(BookMetadataCache::readOriginalDocumentId(keyedDir.path().string(), legacyDir.path().string()).empty());
}

// The new header string must not break the size reader that skips the header strings.
TEST(BookMetadataCacheOriginalId, ProgressSizesStillReadWithAnIdStored) {
  const ScopedTempDir tempDir;
  const std::string dir = tempDir.path().string();
  BookMetadataCache::BookMetadata metadata;
  metadata.originalDocumentId = "0123456789abcdef0123456789abcdef";
  const auto cumulative = buildBook(dir, 5, metadata);

  uint32_t before = 0, through = 0, total = 0, first = 0;
  ASSERT_TRUE(BookMetadataCache::readProgressSizes(dir, 2, before, through, total, first));
  EXPECT_EQ(through, cumulative[2]);
  EXPECT_EQ(total, cumulative.back());
}
