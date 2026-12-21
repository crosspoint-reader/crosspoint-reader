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
std::vector<uint32_t> buildBook(const std::string& dir, const int spineCount) {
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
  EXPECT_TRUE(cache.buildBookBin("book.epub", {}));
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

namespace {

uint32_t readU32At(const std::string& path, const std::streamoff at) {
  std::ifstream file(path, std::ios::binary);
  file.seekg(at);
  uint32_t value = 0;
  file.read(reinterpret_cast<char*>(&value), sizeof(value));
  return value;
}

void writeU32At(const std::string& path, const std::streamoff at, const uint32_t value) {
  std::fstream file(path, std::ios::in | std::ios::out | std::ios::binary);
  file.seekp(at);
  file.write(reinterpret_cast<const char*>(&value), sizeof(value));
}

}  // namespace

// book.bin layout: version (1 byte), then the spine LUT offset (u32 at byte 1).
TEST(BookMetadataCacheCorruption, SpinePointerIntoHeaderIsRejected) {
  const ScopedTempDir tempDir;
  const auto cacheDir = tempDir.path().string();
  buildBook(cacheDir, 1);
  const std::string bookBin = cacheDir + "/book.bin";
  writeU32At(bookBin, readU32At(bookBin, 1), 9);  // spine LUT slot 0 points at the metadata header

  BookMetadataCache cache(cacheDir);
  EXPECT_FALSE(cache.load());
}

TEST(BookMetadataCacheCorruption, OversizedLazyHrefIsRejectedWithoutAffectingSparseReads) {
  const ScopedTempDir tempDir;
  const auto cacheDir = tempDir.path().string();
  const std::vector<uint32_t> cumulative = buildBook(cacheDir, 64);
  const std::string bookBin = cacheDir + "/book.bin";
  const uint32_t lutOffset = readU32At(bookBin, 1);
  const uint32_t entryOneOffset = readU32At(bookBin, lutOffset + sizeof(uint32_t) * 1);
  writeU32At(bookBin, entryOneOffset, 0xffffffffu);  // href length of spine 1

  BookMetadataCache cache(cacheDir);
  // Sparse reads only touch the window anchors (entries SIZE_WINDOW-1 and 63), which stay intact.
  ASSERT_TRUE(cache.load());
  EXPECT_EQ(cache.getSpineEntry(0).href, chapterHref(0));
  EXPECT_EQ(cache.getCumulativeSize(63), cumulative[63]);
  // A window whose entry is corrupt answers the total before the window (0 for window 0).
  EXPECT_EQ(cache.getCumulativeSize(1), 0u);
  EXPECT_TRUE(cache.getSpineEntry(1).href.empty());
  // The damaged book.bin is discarded and this session is unloaded: later reads answer empty.
  EXPECT_EQ(cache.getCumulativeSize(63), 0u);
  EXPECT_TRUE(cache.getSpineEntry(0).href.empty());
  EXPECT_TRUE(cache.getTocEntry(0).title.empty());
  EXPECT_FALSE(BookMetadataCache(cacheDir).load());
}

// Spine 1 is not a window anchor, so load() does not read it; the lazy read must still refuse it.
TEST(BookMetadataCacheCorruption, LazySpinePointerIntoHeaderIsRejected) {
  const ScopedTempDir tempDir;
  const auto cacheDir = tempDir.path().string();
  buildBook(cacheDir, 64);
  const std::string bookBin = cacheDir + "/book.bin";
  writeU32At(bookBin, readU32At(bookBin, 1) + sizeof(uint32_t), 9);  // spine LUT slot 1 -> header

  BookMetadataCache cache(cacheDir);
  ASSERT_TRUE(cache.load());
  EXPECT_EQ(cache.getSpineEntry(0).href, chapterHref(0));
  EXPECT_TRUE(cache.getSpineEntry(1).href.empty());
  EXPECT_TRUE(cache.getSpineEntry(0).href.empty());
  EXPECT_FALSE(BookMetadataCache(cacheDir).load());
}

// Long hrefs from valid EPUBs must round-trip: the lazy read is bounded by the file, not a fixed cap.
TEST(BookMetadataCacheCorruption, LongSpineHrefRoundTrips) {
  const ScopedTempDir tempDir;
  const auto cacheDir = tempDir.path().string();
  const std::string longHref = "OEBPS/" + std::string(2100, 'a') + ".xhtml";
  zipEntrySizes.clear();
  zipEntrySizes[longHref] = 100;
  {
    BookMetadataCache cache(cacheDir);
    ASSERT_TRUE(cache.beginWrite() && cache.beginContentOpfPass());
    cache.createSpineEntry(longHref);
    ASSERT_TRUE(cache.endContentOpfPass() && cache.beginTocPass());
    ASSERT_TRUE(cache.endTocPass() && cache.endWrite());
    ASSERT_TRUE(cache.buildBookBin("book.epub", {}));
    ASSERT_TRUE(cache.cleanupTmpFiles());
  }
  BookMetadataCache reader(cacheDir);
  ASSERT_TRUE(reader.load());
  EXPECT_EQ(reader.getSpineEntry(0).href, longHref);
  EXPECT_EQ(reader.getCumulativeSize(0), 100u);
}
