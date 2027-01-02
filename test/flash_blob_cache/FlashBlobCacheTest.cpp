#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <map>
#include <vector>

#include "FakeFlash.h"
#include "FlashBlobCache.h"

namespace {

uint32_t keyOf(const std::vector<uint8_t>& blob) {
  uint32_t hash = 2166136261u;
  for (const uint8_t b : blob) {
    hash ^= b;
    hash *= 16777619u;
  }
  return hash | 1u;
}

std::vector<uint8_t> makeBlob(const uint32_t length, const uint8_t seed) {
  std::vector<uint8_t> blob(length);
  for (uint32_t i = 0; i < length; i++) blob[i] = static_cast<uint8_t>(seed + i * 7);
  return blob;
}

int gReads = 0;
bool gFailReads = false;

bool readBlob(void* ctx, const uint32_t offset, uint8_t* buf, const uint32_t length) {
  gReads++;
  if (gFailReads) return false;
  const auto* blob = static_cast<const std::vector<uint8_t>*>(ctx);
  std::memcpy(buf, blob->data() + offset, length);
  return true;
}

class FlashBlobCacheTest : public testing::Test {
 protected:
  void SetUp() override {
    fake::reset();
    FlashBlobCache::retryFailedCopies();
    gReads = 0;
    gFailReads = false;
  }
  void TearDown() override {
    for (const uint8_t* p : live) FlashBlobCache::release(const_cast<uint8_t*>(p));
    EXPECT_TRUE(fake::maps.empty());
  }

  const uint8_t* acquire(const std::vector<uint8_t>& blob, FlashBlobCache::Kind kind = FlashBlobCache::Kind::Shaping) {
    const uint8_t* p = FlashBlobCache::acquire(keyOf(blob), static_cast<uint32_t>(blob.size()), readBlob,
                                               const_cast<std::vector<uint8_t>*>(&blob), kind);
    if (p != nullptr) live.push_back(p);
    return p;
  }
  void release(const uint8_t* p) {
    FlashBlobCache::release(const_cast<uint8_t*>(p));
    live.erase(std::find(live.begin(), live.end(), p));
  }

  void checkScripts() {
    const unsigned sizes[] = {99196, 39592, 9320, 30156, 31496, 7524, 34472, 45324, 16096, 23324};
    int afterCold = 0;
    for (unsigned pass = 0; pass < 3; ++pass) {
      for (unsigned i = 0; i < std::size(sizes); i += 2) {
        const auto a = makeBlob(sizes[i], 19);
        const auto b = makeBlob(sizes[i + 1], 23);
        const auto* first = acquire(a);
        const auto* second = acquire(b);
        ASSERT_NE(first, nullptr);
        ASSERT_NE(second, nullptr);
        EXPECT_EQ(std::memcmp(first, a.data(), a.size()), 0);
        EXPECT_EQ(std::memcmp(second, b.data(), b.size()), 0);
        release(second);
        release(first);
      }
      if (pass == 0) afterCold = fake::erases;
      EXPECT_EQ(fake::erases, afterCold);
    }
  }

  std::vector<const uint8_t*> live;
};

}  // namespace

#if EXPECTED_SLOTS == 0

TEST_F(FlashBlobCacheTest, DeclinesAPartitionTooSmallForTwoSlots) {
  const auto blob = makeBlob(2000, 1);
  EXPECT_FALSE(FlashBlobCache::canHold(keyOf(blob), static_cast<uint32_t>(blob.size())));
  EXPECT_EQ(acquire(blob), nullptr);
  EXPECT_EQ(fake::erases, 0);
  EXPECT_EQ(fake::writes, 0);
}

#else

TEST_F(FlashBlobCacheTest, SharesALiveSlotUntilTheLastRelease) {
  const auto blob = makeBlob(6000, 41);
  const uint8_t* first = acquire(blob);
  ASSERT_NE(first, nullptr);
  const int writes = fake::writes;
  const uint8_t* second = acquire(blob);
  ASSERT_EQ(second, first);
  EXPECT_EQ(fake::writes, writes);
  EXPECT_EQ(fake::maps.size(), 1u);
  release(first);
  ASSERT_EQ(fake::maps.size(), 1u);
  EXPECT_EQ(std::memcmp(second, blob.data(), blob.size()), 0);
  release(second);
  EXPECT_TRUE(fake::maps.empty());
}

TEST_F(FlashBlobCacheTest, IgnoresAStaleDirectoryWhileTheNewCopyIsMapped) {
  const auto previous = makeBlob(FlashBlobCache::MAX_BLOB_BYTES, 78);
  const uint8_t* old = acquire(previous);
  ASSERT_NE(old, nullptr);
  release(old);
  for (int i = 1; i < EXPECTED_SLOTS; ++i) {
    const auto* data = acquire(makeBlob(FlashBlobCache::MAX_BLOB_BYTES, i));
    ASSERT_NE(data, nullptr);
    release(data);
  }
  // Simulate a failed directory erase while recycling the oldest table.
  const std::vector<uint8_t> directory(fake::flash.begin(), fake::flash.begin() + 4096);
  const auto current = makeBlob(FlashBlobCache::MAX_BLOB_BYTES - 128, 48);
  const uint8_t* fresh = acquire(current);
  ASSERT_EQ(fresh, old);
  std::copy(directory.begin(), directory.end(), fake::flash.begin());
  const int writes = fake::writes;
  EXPECT_EQ(acquire(current), fresh);
  EXPECT_EQ(fake::writes, writes);
  const uint8_t* reopened = acquire(previous);
  ASSERT_NE(reopened, nullptr);
  EXPECT_NE(reopened, fresh);
  EXPECT_EQ(std::memcmp(reopened, previous.data(), previous.size()), 0);
  EXPECT_EQ(std::memcmp(fresh, current.data(), current.size()), 0);
}

TEST_F(FlashBlobCacheTest, ReadingWithAnInstalledUiKeepsTenScriptTablesAcrossPasses) {
  // The indexes in a full reader family and a compact UI family.
  for (unsigned length : {62032, 131016, 48840, 93232, 130987, 61664, 120490}) {
    ASSERT_NE(acquire(makeBlob(length, 63), FlashBlobCache::Kind::FontIndex), nullptr);
  }
  checkScripts();
}

TEST_F(FlashBlobCacheTest, SwitchingUiFamiliesLeavesRoomForTheLargestScript) {
  // Old tables and reused indexes alternate before the full reader family opens.
  auto discard = [&](unsigned sectors, uint8_t seed) {
    const auto* p = acquire(makeBlob(sectors * 4096, seed), FlashBlobCache::Kind::FontIndex);
    ASSERT_NE(p, nullptr);
    release(p);
  };
  discard(24, 1);
  ASSERT_NE(acquire(makeBlob(120490, 63), FlashBlobCache::Kind::FontIndex), nullptr);
  discard(24, 2);
  ASSERT_NE(acquire(makeBlob(61664, 63), FlashBlobCache::Kind::FontIndex), nullptr);
  discard(23, 3);
  for (unsigned length : {62032, 131016, 48840, 93232, 130987}) {
    ASSERT_NE(acquire(makeBlob(length, 63), FlashBlobCache::Kind::FontIndex), nullptr);
  }
  checkScripts();
}

TEST_F(FlashBlobCacheTest, AFailedDirectoryWriteDoesNotExposeOrOverwriteLiveData) {
  const auto a = makeBlob(9000, 84);
  const uint8_t* first = acquire(a);
  ASSERT_NE(first, nullptr);
  std::fill_n(fake::flash.begin(), 4096, 0xff);
  const auto b = makeBlob(17000, 32);
  const uint8_t* second = acquire(b);
  ASSERT_NE(second, nullptr);
  EXPECT_EQ(std::memcmp(first, a.data(), a.size()), 0);
  EXPECT_EQ(std::memcmp(second, b.data(), b.size()), 0);
  EXPECT_EQ(acquire(a), first);
}

TEST_F(FlashBlobCacheTest, CopiesOnFirstUseAndMapsTheCopyAfterwards) {
  const auto blob = makeBlob(36736, 1);
  const uint8_t* first = acquire(blob);
  ASSERT_NE(first, nullptr);
  EXPECT_EQ(std::memcmp(first, blob.data(), blob.size()), 0);
  EXPECT_GT(gReads, 0);
  release(first);

  gReads = 0;
  const int writesBefore = fake::writes;
  const uint8_t* second = acquire(blob);
  ASSERT_NE(second, nullptr);
  EXPECT_EQ(std::memcmp(second, blob.data(), blob.size()), 0);
  EXPECT_EQ(gReads, 0) << "a cached blob must not be read from SD again";
  EXPECT_EQ(fake::writes, writesBefore) << "a cached blob must not be rewritten";
}

TEST_F(FlashBlobCacheTest, KeepsDistinctBlobsInDistinctSlots) {
  const auto a = makeBlob(20000, 1), b = makeBlob(30000, 2);
  const uint8_t* pa = acquire(a);
  const uint8_t* pb = acquire(b);
  ASSERT_NE(pa, nullptr);
  ASSERT_NE(pb, nullptr);
  EXPECT_NE(pa, pb);
  EXPECT_EQ(std::memcmp(pa, a.data(), a.size()), 0);
  EXPECT_EQ(std::memcmp(pb, b.data(), b.size()), 0);
}

TEST_F(FlashBlobCacheTest, RecopiesACorruptedSlot) {
  const auto blob = makeBlob(4096, 3);
  const uint8_t* p = acquire(blob);
  ASSERT_NE(p, nullptr);
  const size_t offset = static_cast<size_t>(p - fake::flash.data());
  release(p);
  fake::flash[offset + 100] ^= 0x5A;  // bit rot

  gReads = 0;
  const uint8_t* again = acquire(blob);
  ASSERT_NE(again, nullptr);
  EXPECT_GT(gReads, 0);
  EXPECT_EQ(std::memcmp(again, blob.data(), blob.size()), 0);
}

TEST_F(FlashBlobCacheTest, DoesNotRewriteFlashForABlobThatFailsItsHash) {
  const auto blob = makeBlob(4096, 6);
  const uint32_t wrongKey = keyOf(blob) ^ 0x100;  // e.g. a corrupt hash in the .cpfont header
  EXPECT_EQ(FlashBlobCache::acquire(wrongKey, static_cast<uint32_t>(blob.size()), readBlob,
                                    const_cast<std::vector<uint8_t>*>(&blob)),
            nullptr);
  const int erasesAfterFirst = fake::erases;
  EXPECT_GT(erasesAfterFirst, 0);

  gReads = 0;
  EXPECT_EQ(FlashBlobCache::acquire(wrongKey, static_cast<uint32_t>(blob.size()), readBlob,
                                    const_cast<std::vector<uint8_t>*>(&blob)),
            nullptr);
  EXPECT_EQ(fake::erases, erasesAfterFirst) << "a rejected blob must not erase flash again";
  EXPECT_EQ(gReads, 0);
}

TEST_F(FlashBlobCacheTest, RecyclesTheOldestIdleTableButNeverAMappedOne) {
  std::vector<std::vector<uint8_t> > blobs;
  for (uint8_t i = 0; i <= EXPECTED_SLOTS; i++)
    blobs.push_back(makeBlob(FlashBlobCache::MAX_BLOB_BYTES - i, static_cast<uint8_t>(10 + i)));
  const uint8_t* pinned = acquire(blobs[0]);  // stays mapped throughout
  ASSERT_NE(pinned, nullptr);
  for (int i = 1; i < EXPECTED_SLOTS; i++) {
    gReads = 0;
    const uint8_t* p = acquire(blobs[i]);
    ASSERT_NE(p, nullptr);
    EXPECT_GT(gReads, 0) << "blob " << i << " should have been copied into free space";
    release(p);
  }
  // The next full-size table must evict the oldest idle entry, blobs[1].
  const uint8_t* extra = acquire(blobs[EXPECTED_SLOTS]);
  ASSERT_NE(extra, nullptr);
  EXPECT_EQ(std::memcmp(pinned, blobs[0].data(), blobs[0].size()), 0);
  EXPECT_EQ(std::memcmp(extra, blobs[EXPECTED_SLOTS].data(), blobs[EXPECTED_SLOTS].size()), 0);

  gReads = 0;
  const uint8_t* evicted = acquire(blobs[1]);
  ASSERT_NE(evicted, nullptr);
  EXPECT_GT(gReads, 0) << "blob 1 was the oldest idle entry and should have been recycled";
}

TEST_F(FlashBlobCacheTest, DeclinesWhatItCannotHold) {
  const auto fits = makeBlob(FlashBlobCache::MAX_BLOB_BYTES, 3);
  const auto tooLarge = makeBlob(FlashBlobCache::MAX_BLOB_BYTES + 1, 4);
  EXPECT_TRUE(FlashBlobCache::canHold(keyOf(fits), static_cast<uint32_t>(fits.size())));
  EXPECT_FALSE(FlashBlobCache::canHold(keyOf(tooLarge), static_cast<uint32_t>(tooLarge.size())));
  EXPECT_NE(acquire(fits), nullptr);      // fills a full table
  EXPECT_EQ(acquire(tooLarge), nullptr);  // exceeds the size limit

  const auto blob = makeBlob(2000, 5);
  gFailReads = true;
  EXPECT_EQ(acquire(blob), nullptr);  // SD read failed mid-copy
  gFailReads = false;
  // Each copy erases sectors first, so a failed one is not retried.
  EXPECT_FALSE(FlashBlobCache::canHold(keyOf(blob), static_cast<uint32_t>(blob.size())));
  const int erases = fake::erases;
  gReads = 0;
  EXPECT_EQ(acquire(blob), nullptr);
  EXPECT_EQ(gReads, 0);
  EXPECT_EQ(fake::erases, erases);
  FlashBlobCache::retryFailedCopies();
  ASSERT_NE(acquire(blob), nullptr);
  EXPECT_GT(gReads, 0);
  // Other blobs still copy.
  EXPECT_NE(acquire(makeBlob(2000, 7)), nullptr);
}

#endif
