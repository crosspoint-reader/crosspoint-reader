#include <HalStorage.h>
#include <ThumbCache.h>
#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <string>

namespace {

namespace fs = std::filesystem;

void writeBytes(const std::string& path, size_t count) {
  fs::create_directories(fs::path(path).parent_path());
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  for (size_t i = 0; i < count; ++i) {
    out.put(static_cast<char>(i == 0 ? 'B' : (i == 1 ? 'M' : 0)));
  }
}

class ThumbCacheTest : public ::testing::Test {
 protected:
  void SetUp() override {
    const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
    rootDir_ = (fs::temp_directory_path() / ("crosspoint_thumb_cache_" + std::string(info->name()))).string();
    fs::remove_all(rootDir_);
    fs::create_directories(rootDir_);
    cacheDir_ = rootDir_ + "/epub_12345";
  }

  void TearDown() override { fs::remove_all(rootDir_); }

  std::string rootDir_;
  std::string cacheDir_;
};

TEST_F(ThumbCacheTest, ValidateOrRemoveAcceptsValidBmpAndMissingReturnsFalse) {
  const std::string missing = ThumbCache::thumbBmpPath(cacheDir_, 226);
  EXPECT_FALSE(ThumbCache::validateOrRemoveThumbBmp(missing));
  EXPECT_FALSE(ThumbCache::validateOrRemoveThumbBmp(""));

  const std::string valid = ThumbCache::thumbBmpPath(cacheDir_, 226);
  writeBytes(valid, ThumbCache::MIN_VALID_BMP_SIZE);
  EXPECT_TRUE(ThumbCache::validateOrRemoveThumbBmp(valid));
  EXPECT_TRUE(Storage.exists(valid.c_str()));
}

TEST_F(ThumbCacheTest, ValidateOrRemoveUnlinksLegacyZeroByteAndTruncatedFiles) {
  const std::string legacySentinel = ThumbCache::thumbBmpPath(cacheDir_, 400);
  writeBytes(legacySentinel, 0);
  ASSERT_TRUE(Storage.exists(legacySentinel.c_str()));
  EXPECT_FALSE(ThumbCache::validateOrRemoveThumbBmp(legacySentinel));
  EXPECT_FALSE(Storage.exists(legacySentinel.c_str()));

  const std::string truncated = ThumbCache::thumbBmpPath(cacheDir_, 300);
  writeBytes(truncated, ThumbCache::MIN_VALID_BMP_SIZE - 1);
  ASSERT_TRUE(Storage.exists(truncated.c_str()));
  EXPECT_FALSE(ThumbCache::validateOrRemoveThumbBmp(truncated));
  EXPECT_FALSE(Storage.exists(truncated.c_str()));
}

TEST_F(ThumbCacheTest, NoCoverMarkerWriteCheckRemoveAndCacheDirClear) {
  EXPECT_FALSE(ThumbCache::hasNoCoverMarker(cacheDir_));
  EXPECT_FALSE(ThumbCache::hasNoCoverMarker(""));
  EXPECT_FALSE(ThumbCache::writeNoCoverMarker(""));

  ASSERT_TRUE(ThumbCache::writeNoCoverMarker(cacheDir_));
  EXPECT_TRUE(ThumbCache::hasNoCoverMarker(cacheDir_));
  EXPECT_TRUE(Storage.exists(ThumbCache::noCoverMarkerPath(cacheDir_).c_str()));

  // Removing heals stale markers (e.g., when book.bin rebuild finds a cover).
  ThumbCache::removeNoCoverMarker(cacheDir_);
  EXPECT_FALSE(ThumbCache::hasNoCoverMarker(cacheDir_));
  // Safe no-op when already absent.
  ThumbCache::removeNoCoverMarker(cacheDir_);

  // Removing the cache directory clears `.nocover` automatically.
  ASSERT_TRUE(ThumbCache::writeNoCoverMarker(cacheDir_));
  ASSERT_TRUE(Storage.removeDir(cacheDir_.c_str()));
  EXPECT_FALSE(ThumbCache::hasNoCoverMarker(cacheDir_));
}

}  // namespace
