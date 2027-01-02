#include <HalMemory.h>
#include <HalStorage.h>
#include <SdCardFontRegistry.h>
#include <gtest/gtest.h>

#include <cstdlib>
#include <new>
#include <string>

namespace {
size_t failNextArraySize = 0;
}  // namespace

// Fail one nothrow array allocation of exactly failNextArraySize bytes; the
// registry copies a non-canonical filename through makeUniqueNoThrow<char[]>.
void* operator new[](size_t size, const std::nothrow_t&) noexcept {
  if (failNextArraySize != 0 && size == failNextArraySize) {
    failNextArraySize = 0;
    return nullptr;
  }
  return std::malloc(size == 0 ? 1 : size);
}
void* operator new[](size_t size) {
  void* allocation = std::malloc(size == 0 ? 1 : size);
  if (!allocation) std::abort();
  return allocation;
}
void operator delete[](void* allocation) noexcept { std::free(allocation); }
void operator delete[](void* allocation, size_t) noexcept { std::free(allocation); }
void operator delete[](void* allocation, const std::nothrow_t&) noexcept { std::free(allocation); }

namespace {

std::string pathOf(const SdCardFontFamilyInfo& family, const SdCardFontFileInfo& file) {
  char out[SdCardFontFamilyInfo::PATH_BUFFER_SIZE];
  EXPECT_TRUE(family.filePath(file, out, sizeof(out)));
  return out;
}

class SdFontRegistryTest : public ::testing::Test {
 protected:
  void SetUp() override { fake::reset(); }
  void TearDown() override {
    HalMemory::available = {200 * 1024, 200 * 1024};
    fake::reset();
  }
  SdCardFontRegistry registry;
};

TEST_F(SdFontRegistryTest, BitmapNamesRequireAPointSizeAndExactExtension) {
  EXPECT_EQ(SdCardFontRegistry::cpfontPointSize("Family_Name_014.cpfont"), 14);
  EXPECT_EQ(SdCardFontRegistry::cpfontPointSize("A_255.cpfont"), 255);
  for (const char* name : {"Family.cpfont", "A_.cpfont", "_10.cpfont", "A_0.cpfont", "A_256.cpfont", "A_+14.cpfont",
                           "A_14.cpfont.tmp", "A_14.inkpack", "A_14.CPFONT"}) {
    EXPECT_EQ(SdCardFontRegistry::cpfontPointSize(name), 0) << name;
  }
}

TEST_F(SdFontRegistryTest, DuplicateSizesPreferTheCatalogNameInEitherOrder) {
  fake::add("/fonts/Lora/Lora_014.cpfont");
  fake::add("/fonts/Lora/Lora_14.cpfont");
  fake::add("/fonts/Lora/Lora_16.cpfont");
  fake::add("/fonts/Lora/Other_16.cpfont");
  ASSERT_TRUE(registry.discover());
  const auto* family = registry.findFamily("Lora");
  ASSERT_NE(family, nullptr);
  ASSERT_EQ(family->files.size(), 2u);
  for (const auto& file : family->files) EXPECT_EQ(file.name, nullptr);
}

TEST_F(SdFontRegistryTest, TightHeapSkipsBitmapEntriesAndRescanRecovers) {
  fake::add("/fonts/Lora/Lora_14.cpfont");
  fake::add("/fonts/Lora/Other_16.cpfont");
  HalMemory::available.freeBytes = 1024;
  EXPECT_FALSE(registry.discover());
  EXPECT_TRUE(registry.scanIncomplete());
  HalMemory::available = {200 * 1024, sizeof(SdCardFontFileInfo) - 1};
  EXPECT_FALSE(registry.discover());
  EXPECT_TRUE(registry.scanIncomplete());
  HalMemory::available.largestBlockBytes = 200 * 1024;
  ASSERT_TRUE(registry.discover());
  EXPECT_FALSE(registry.scanIncomplete());
  ASSERT_NE(registry.findFamily("Lora"), nullptr);
  EXPECT_EQ(registry.findFamily("Lora")->files.size(), 2u);
}

TEST_F(SdFontRegistryTest, CanonicalNamesStoreNoFileString) {
  fake::add("/.fonts/Bitter/Bitter_12.cpfont");
  fake::add("/.fonts/Bitter/Bitter_14.cpfont");

  ASSERT_TRUE(registry.discover());
  const auto* family = registry.findFamily("Bitter");
  ASSERT_NE(family, nullptr);
  EXPECT_STREQ(family->root, SdCardFontRegistry::FONTS_DIR_HIDDEN);
  ASSERT_EQ(family->files.size(), 2u);
  for (const auto& file : family->files) EXPECT_EQ(file.name, nullptr);

  const auto* file14 = family->findFile(14);
  ASSERT_NE(file14, nullptr);
  EXPECT_EQ(pathOf(*family, *file14), "/.fonts/Bitter/Bitter_14.cpfont");
  EXPECT_EQ(pathOf(*family, *family->findFile(12)), "/.fonts/Bitter/Bitter_12.cpfont");
}

TEST_F(SdFontRegistryTest, NeuralPackOffersEverySizeAndReplacesSizedFiles) {
  fake::add("/.fonts/Libron/Libron_14.cpfont");
  fake::add("/.fonts/Libron/Libron.inkpack");
  fake::add("/.fonts/Bitter/Bitter.inkfont");  // SDK outline files are not neural packs.
  fake::add("/.fonts/Bitter/Other.inkpack");   // Not named like its folder

  ASSERT_TRUE(registry.discover());
  EXPECT_EQ(registry.findFamily("Bitter"), nullptr);
  const auto* family = registry.findFamily("Libron");
  ASSERT_NE(family, nullptr);
  EXPECT_TRUE(family->neural);
  EXPECT_TRUE(family->files.empty());
  EXPECT_EQ(family->variants().size(), 15u);
  for (const uint8_t size : {8, 13, 22}) {
    ASSERT_NE(family->findFile(size), nullptr);
    EXPECT_EQ(pathOf(*family, *family->findFile(size)), "/.fonts/Libron/Libron.inkpack");
  }
}

TEST_F(SdFontRegistryTest, OtherStemsAndZeroPaddedSizesKeepTheirFilename) {
  fake::add("/fonts/Bookerly/Bookerly-SD_14.cpfont");
  fake::add("/fonts/Bookerly/Bookerly_016.cpfont");

  ASSERT_TRUE(registry.discover());
  const auto* family = registry.findFamily("Bookerly");
  ASSERT_NE(family, nullptr);
  EXPECT_STREQ(family->root, SdCardFontRegistry::FONTS_DIR_VISIBLE);

  const auto* file14 = family->findFile(14);
  ASSERT_NE(file14, nullptr);
  EXPECT_STREQ(file14->name.get(), "Bookerly-SD_14.cpfont");
  EXPECT_EQ(pathOf(*family, *file14), "/fonts/Bookerly/Bookerly-SD_14.cpfont");

  const auto* file16 = family->findFile(16);
  ASSERT_NE(file16, nullptr);
  EXPECT_STREQ(file16->name.get(), "Bookerly_016.cpfont");
  EXPECT_EQ(pathOf(*family, *file16), "/fonts/Bookerly/Bookerly_016.cpfont");
}

TEST_F(SdFontRegistryTest, HiddenRootWinsAndKeepsItsOwnRoot) {
  fake::add("/.fonts/Lora/Lora_14.cpfont");
  fake::add("/fonts/Lora/Lora_18.cpfont");
  fake::add("/fonts/Inter/Inter_14.cpfont");

  ASSERT_TRUE(registry.discover());
  ASSERT_EQ(registry.getFamilyCount(), 2);
  const auto* lora = registry.findFamily("Lora");
  ASSERT_NE(lora, nullptr);
  EXPECT_STREQ(lora->root, SdCardFontRegistry::FONTS_DIR_HIDDEN);
  EXPECT_FALSE(lora->hasSize(18));
  const auto* inter = registry.findFamily("Inter");
  ASSERT_NE(inter, nullptr);
  EXPECT_EQ(pathOf(*inter, inter->files[0]), "/fonts/Inter/Inter_14.cpfont");
}

TEST_F(SdFontRegistryTest, OutOfMemoryNameCopySkipsOnlyThatFile) {
  fake::add("/.fonts/Bookerly/Bookerly-SD_14.cpfont");
  fake::add("/.fonts/Bookerly/Bookerly_16.cpfont");

  failNextArraySize = sizeof("Bookerly-SD_14.cpfont");
  ASSERT_TRUE(registry.discover());
  EXPECT_TRUE(registry.scanIncomplete());
  EXPECT_EQ(failNextArraySize, 0u);
  const auto* family = registry.findFamily("Bookerly");
  ASSERT_NE(family, nullptr);
  EXPECT_EQ(family->findFile(14), nullptr);
  ASSERT_NE(family->findFile(16), nullptr);
  EXPECT_EQ(pathOf(*family, *family->findFile(16)), "/.fonts/Bookerly/Bookerly_16.cpfont");
  ASSERT_TRUE(registry.discover());
  EXPECT_FALSE(registry.scanIncomplete());
  ASSERT_NE(registry.findFamily("Bookerly"), nullptr);
  EXPECT_TRUE(registry.findFamily("Bookerly")->hasSize(14));
}

TEST_F(SdFontRegistryTest, OverlongPathsAreSkippedAtDiscovery) {
  // "/.fonts/" + 100 + "/" + 100 + "_14.cpfont" = 219 bytes: over PATH_BUFFER_SIZE.
  const std::string longName(100, 'L');
  fake::add("/.fonts/" + longName + "/" + longName + "_14.cpfont");
  fake::add("/.fonts/" + longName + "/Short_16.cpfont");  // 124 bytes: fits
  // The 120-byte filename fits the 128-byte name buffer, but the 239-byte path
  // does not fit PATH_BUFFER_SIZE.
  const std::string onlyLong(110, 'O');
  fake::add("/.fonts/" + onlyLong + "/" + onlyLong + "_12.cpfont");

  ASSERT_TRUE(registry.discover());
  EXPECT_EQ(registry.findFamily(onlyLong), nullptr);  // no loadable file left
  const auto* family = registry.findFamily(longName);
  ASSERT_NE(family, nullptr);
  ASSERT_EQ(family->files.size(), 1u);
  EXPECT_EQ(family->findFile(14), nullptr);
  const auto* nearest = family->findNearestSize(14);
  ASSERT_NE(nearest, nullptr);
  EXPECT_EQ(nearest->pointSize, 16);
  EXPECT_EQ(pathOf(*family, *nearest), "/.fonts/" + longName + "/Short_16.cpfont");
}

TEST_F(SdFontRegistryTest, FilePathReportsTruncation) {
  fake::add("/.fonts/Bitter/Bitter_14.cpfont");
  ASSERT_TRUE(registry.discover());
  const auto* family = registry.findFamily("Bitter");
  ASSERT_NE(family, nullptr);

  char tiny[16];
  EXPECT_FALSE(family->filePath(family->files[0], tiny, sizeof(tiny)));
  EXPECT_EQ(tiny[sizeof(tiny) - 1], '\0');
}

}  // namespace
