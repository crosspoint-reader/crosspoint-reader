#include <gtest/gtest.h>

#include "DeviceSettings.h"
#include "ReaderProfile.h"
#include "activities/home/ProfilePicker.h"
#include "activities/reader/ProgressFile.h"
#include "components/HomeProfileSlot.h"

namespace {
constexpr char SELECTOR[] = "/.crosspoint/profiles.json";
constexpr char OLD_CACHE[] = "/.crosspoint/epub_123_456_789";
constexpr uint8_t CHAPTER_3[] = {3, 0, 4, 0, 10, 0, 127, 1, 0, 0};
constexpr uint8_t CHAPTER_8[] = {8, 0, 5, 0, 16, 0, 12, 3, 0, 0};

std::string cache() { return std::string(ReaderProfile::root()) + "/epub_123_456_789"; }

void checkPosition(const uint8_t (&expected)[10]) {
  uint8_t data[10]{};
  ASSERT_EQ(ProgressFile::read(cache(), data, sizeof(data)), 10);
  EXPECT_EQ(memcmp(data, expected, sizeof(data)), 0);
}

bool boot() {
  if (!ReaderProfile::loadAtBoot()) return false;
  return ReaderProfile::setInitialName("Standard");
}

TEST(ProfilePicker, HeaderLeavesBothStatusCornersAvailable) {
  for (int width : {320, 480, 600, 800}) {
    for (int inset : {0, 7, 18}) {
      const auto slot = profile_picker::headerSlot(inset, width, 0, 10, 20);
      EXPECT_EQ(slot.statusTop, 10);
      EXPECT_EQ(slot.statusShift, 0);
      EXPECT_TRUE(slot.contains(inset + width / 2, 20));
      EXPECT_TRUE(slot.contains(slot.left, slot.statusTop));
      EXPECT_FALSE(slot.contains(slot.left - 1, 20));
      EXPECT_FALSE(slot.contains(slot.left + slot.width, 20));
      EXPECT_FALSE(slot.contains(inset + 32, 20));
      EXPECT_FALSE(slot.contains(inset + width - 32, 20));
    }
  }
}

TEST(ProfilePicker, EegoA4SharesStatusRowAndClearsTheBezelInEveryOrientation) {
  struct Layout {
    int top, left, right, screenWidth, expectedCenter;
  };
  for (const auto [top, left, right, width, center] :
       {Layout{24, 8, 8, 552, 34}, Layout{16, 8, 8, 552, 26}, Layout{8, 16, 24, 768, 26}, Layout{8, 24, 16, 768, 26}}) {
    const auto slot = profile_picker::headerSlot(left, width - left - right, top, 16, 20);
    EXPECT_EQ(slot.statusTop + 10, center);
    EXPECT_EQ(16 + slot.statusShift, slot.statusTop);
    EXPECT_GE(slot.statusTop, top);
    EXPECT_LT(slot.statusTop + 20, slot.bottom - 2);
    EXPECT_EQ(slot.bottom, std::max(top, 13) + 26);
    EXPECT_TRUE(slot.contains(width / 2, center));
    EXPECT_TRUE(slot.contains(width / 2, slot.bottom - 1));
    EXPECT_FALSE(slot.contains(width / 2, slot.bottom));
    EXPECT_FALSE(slot.contains(left + 40, center));
    EXPECT_FALSE(slot.contains(width - right - 40, center));
    EXPECT_LE(slot.bottom, 50);
    EXPECT_GE(80 - slot.bottom, 30);
  }
}

TEST(ProfilePicker, EveryPageListsActiveThenOtherReadersThenAddBeforeNavigation) {
  using profile_picker::Page;
  for (uint32_t count = 1; count <= 129; ++count) {
    for (uint32_t active = 0; active < count; ++active) {
      uint32_t expected = 0;
      for (uint32_t first = 0;; first += Page::SIZE) {
        Page page{first, active, count};
        ASSERT_TRUE(page.load(count, [](uint32_t) { return true; }));
        ASSERT_EQ(Page::ACTIVE_ROW, 0u);
        ASSERT_EQ(page.idAt(Page::ACTIVE_ROW), active);
        ASSERT_EQ(page.visible(), 1 + std::min(count - 1 - first, Page::SIZE));
        ASSERT_EQ(page.hasNext(), first + Page::SIZE < count - 1);
        for (uint32_t row = 1; row < page.visible(); ++row) {
          if (expected == active) ++expected;
          ASSERT_EQ(page.idAt(row), expected++);
        }
        int action = static_cast<int>(page.visible());
        ASSERT_EQ(page.addRow(), action++);
        ASSERT_EQ(page.previousRow(), first > 0 ? action++ : -1);
        ASSERT_EQ(page.nextRow(), page.hasNext() ? action++ : -1);
        if (!page.hasNext()) break;
      }
      if (expected == active) ++expected;
      ASSERT_EQ(expected, count);
    }
  }
}

TEST(ReaderProfile, FreshCardRetriesTheInitialNameWithoutReplacingSettings) {
  fake::reset();
  ASSERT_TRUE(ReaderProfile::loadAtBoot());
  fake::failWrite = 0;
  EXPECT_FALSE(ReaderProfile::setInitialName("Standard"));
  ASSERT_TRUE(boot());
  ASSERT_TRUE(Storage.exists("/.crosspoint/profiles/0/profile.name"));
  ASSERT_TRUE(ReaderProfile::loadAtBoot());
  ASSERT_TRUE(ReaderProfile::setInitialName("Default"));
  EXPECT_STREQ(ReaderProfile::name(), "Standard");
}

TEST(ReaderProfile, ExistingCardAndTwoPositionsAcrossRestarts) {
  fake::reset();
  fake::add("/.crosspoint/state.json", R"({"openEpubPath":"/same.epub"})");
  fake::add("/.crosspoint/recent.json", R"({"books":[{"path":"/same.epub"}]})");
  fake::add(std::string(OLD_CACHE) + "/progress.bin", std::string(reinterpret_cast<const char*>(CHAPTER_3), 10));
  ASSERT_TRUE(boot());
  EXPECT_STREQ(ReaderProfile::name(), "Standard");
  EXPECT_FALSE(ReaderProfile::sharedDevice());
  EXPECT_STREQ(ReaderProfile::paths().state, "/.crosspoint/profiles/0/state.json");
  EXPECT_STREQ(ReaderProfile::paths().recent, "/.crosspoint/profiles/0/recent.json");
  checkPosition(CHAPTER_3);

  ASSERT_TRUE(ReaderProfile::addOnRestart(
      "Alice", [](const ReaderProfile::SeedPaths& paths) { return Storage.writeFile(paths.settings, "{}"); }));
  // A callback finishing before restart still resolves the old profile.
  EXPECT_EQ(cache(), "/.crosspoint/profiles/0/epub_123_456_789");
  checkPosition(CHAPTER_3);
  ASSERT_TRUE(boot());
  ASSERT_TRUE(ReaderProfile::active() != 0);
  EXPECT_FALSE(Storage.exists(ReaderProfile::paths().state));
  EXPECT_FALSE(Storage.exists(ReaderProfile::paths().recent));
  uint8_t data[10];
  EXPECT_EQ(ProgressFile::read(cache(), data, sizeof(data)), 0);
  ASSERT_TRUE(ProgressFile::writeAtomic(cache(), CHAPTER_8, sizeof(CHAPTER_8)));
  ASSERT_TRUE(boot());
  checkPosition(CHAPTER_8);
  ASSERT_TRUE(ReaderProfile::selectOnRestart(0));
  ASSERT_TRUE(boot());
  EXPECT_EQ(ReaderProfile::active(), 0u);
  EXPECT_TRUE(Storage.exists(ReaderProfile::paths().state));
  EXPECT_TRUE(Storage.exists(ReaderProfile::paths().recent));
  checkPosition(CHAPTER_3);
  ASSERT_TRUE(ReaderProfile::selectOnRestart(1));
  ASSERT_TRUE(boot());
  checkPosition(CHAPTER_8);
}

std::string contents(const std::string& path) {
  const auto& bytes = fake::files.at(path)->bytes;
  return {bytes.begin(), bytes.end()};
}

void legacyCard() {
  fake::reset();
  fake::add(SELECTOR, R"({"version":1,"active":1,"count":2,"pending":false,"crc32":2723515773})");
  fake::add("/.crosspoint/profile.name", "Simon");
  fake::add("/.crosspoint/settings.json", R"({"language":"DE","uiTheme":3,"fontSize":18,"touchReaderControls":1})");
  fake::add("/.crosspoint/profiles/1/profile.name", "Alice");
  fake::add("/.crosspoint/profiles/1/settings.json", R"({"useDeviceWifi":true,"useDeviceOpds":false})");
  fake::add("/.crosspoint/profiles/1/txt_12/progress.bin", "second");
  fake::add("/.crosspoint/koreader.json", "first");
  fake::add("/.crosspoint/state.json.bak", "backup");
  fake::add("/.crosspoint/bookmarks/one", "mark");
  fake::add("/.crosspoint/clippings/two", "text");
  fake::add("/.crosspoint/reading_sessions.jsonl", "session");
  fake::add("/.crosspoint/epub_12/sections/a", "old");
  fake::add("/.crosspoint/txt_12/progress.bin", "text");
  fake::add("/.crosspoint/xtc_345/progress.bin", "comic");
  fake::add("/.crosspoint/epub_notes/one", "notes");
  fake::add("/.crosspoint/wifi.json", "wifi");
  fake::add("/.crosspoint/opds.json", "catalog");
  fake::add("/.crosspoint/opds_tokens.json", "token");
}

TEST(ReaderProfile, OldExportMovesOnlyWhenTheOwnerIsKnown) {
  fake::reset();
  fake::add("/My Clippings.txt", "original");
  ASSERT_TRUE(boot());
  EXPECT_EQ(contents("/.crosspoint/profiles/0/My Clippings.txt"), "original");
  EXPECT_FALSE(Storage.exists("/My Clippings.txt"));
  ASSERT_TRUE(boot());
  EXPECT_EQ(contents(ReaderProfile::paths().clippingExport), "original");

  legacyCard();
  fake::add("/My Clippings.txt", "mixed");
  ASSERT_TRUE(boot());
  EXPECT_EQ(contents("/My Clippings.txt"), "mixed");
  EXPECT_FALSE(Storage.exists("/.crosspoint/profiles/0/My Clippings.txt"));
  EXPECT_FALSE(Storage.exists("/.crosspoint/profiles/1/My Clippings.txt"));
}

TEST(ReaderProfile, InterruptedDirectoryScanKeepsMigrationPending) {
  for (const char* folder : {"/.crosspoint/", "/"}) {
    fake::reset();
    fake::add("/.crosspoint/state.json", "resume");
    fake::add(std::string(folder) + "broken.txt", "keep");
    fake::add(std::string(folder) + "later.txt", "keep");
    fake::interruptedEntry = std::string(folder) + "broken.txt";
    ASSERT_FALSE(boot());
    JsonDocument index;
    ASSERT_FALSE(deserializeJson(index, contents(SELECTOR)));
    EXPECT_TRUE(index["migrating"].as<bool>());
    fake::interruptedEntry.clear();
    ASSERT_TRUE(boot());
    EXPECT_EQ(contents(ReaderProfile::paths().state), "resume");
    EXPECT_EQ(contents(std::string(folder) + "later.txt"), "keep");
  }
}

TEST(ReaderProfile, InterruptedMoveScanRetriesFilesAfterTheGap) {
  fake::reset();
  fake::add("/.crosspoint/first.txt");
  fake::add("/.crosspoint/gap.txt");
  fake::add("/.crosspoint/state.json", "resume");
  // Let settings inspection finish, then interrupt the move pass.
  ASSERT_FALSE(ReaderProfile::loadAtBoot([] {
    if (Storage.exists("/.crosspoint/profiles/0/settings.json")) fake::interruptedEntry = "/.crosspoint/gap.txt";
  }));
  EXPECT_EQ(contents("/.crosspoint/state.json"), "resume");
  fake::interruptedEntry.clear();
  ASSERT_TRUE(boot());
  EXPECT_EQ(contents(ReaderProfile::paths().state), "resume");
}

TEST(ReaderProfile, ExportLookupErrorKeepsMigrationPending) {
  fake::reset();
  fake::add("/My Clippings.txt", "original");
  fake::failExistsPath = "/My Clippings.txt";
  ASSERT_FALSE(boot());
  EXPECT_EQ(contents("/My Clippings.txt"), "original");
  ASSERT_TRUE(boot());
  EXPECT_EQ(contents(ReaderProfile::paths().clippingExport), "original");
  EXPECT_FALSE(Storage.exists("/My Clippings.txt"));

  fake::reset();
  fake::directoryErrorPath = "/";
  EXPECT_FALSE(boot());
  fake::directoryErrorPath.clear();
  ASSERT_TRUE(boot());
  EXPECT_FALSE(Storage.exists(ReaderProfile::paths().clippingExport));
}

TEST(ReaderProfile, InterruptedClippingExportMovePreservesBothFilesOnConflict) {
  fake::reset();
  fake::add("/My Clippings.txt", "original");
  fake::failRename = 3;
  ASSERT_FALSE(boot());
  EXPECT_EQ(contents("/My Clippings.txt"), "original");
  fake::add("/.crosspoint/profiles/0/My Clippings.txt", "keep");
  ASSERT_FALSE(boot());
  EXPECT_EQ(contents("/My Clippings.txt"), "original");
  EXPECT_EQ(contents("/.crosspoint/profiles/0/My Clippings.txt"), "keep");
  ASSERT_TRUE(Storage.rename("/My Clippings.txt", "/Archive.txt"));
  ASSERT_TRUE(boot());
  EXPECT_EQ(contents(ReaderProfile::paths().clippingExport), "keep");
}

TEST(ReaderProfile, UpgradeKeepsActiveUserAndSeparatesDeviceData) {
  legacyCard();
  ASSERT_TRUE(boot());
  EXPECT_STREQ(ReaderProfile::name(), "Alice");
  EXPECT_EQ(contents("/.crosspoint/profiles/1/txt_12/progress.bin"), "second");
  ASSERT_TRUE(ReaderProfile::selectOnRestart(0));
  ASSERT_TRUE(boot());
  EXPECT_STREQ(ReaderProfile::name(), "Simon");
  ASSERT_TRUE(ReaderProfile::renameActive("Alex"));
  ASSERT_TRUE(boot());
  EXPECT_STREQ(ReaderProfile::root(), "/.crosspoint/profiles/0");
  EXPECT_EQ(contents("/.crosspoint/profiles/0/profile.name"), "Alex");
  EXPECT_EQ(contents("/.crosspoint/profiles/0/state.json.bak"), "backup");
  EXPECT_EQ(contents("/.crosspoint/profiles/0/bookmarks/one"), "mark");
  EXPECT_EQ(contents("/.crosspoint/profiles/0/clippings/two"), "text");
  EXPECT_EQ(contents(ReaderProfile::paths().sessions), "session");
  EXPECT_EQ(contents(ReaderProfile::paths().sync), "first");
  EXPECT_FALSE(Storage.exists("/.crosspoint/koreader.json"));
  EXPECT_EQ(contents("/.crosspoint/epub_notes/one"), "notes");
  ReaderProfile::bindNetwork(ReaderProfile::networkPaths(true, true));
  EXPECT_EQ(contents(ReaderProfile::paths().wifi), "wifi");
  EXPECT_EQ(contents(ReaderProfile::paths().opds), "catalog");
  EXPECT_EQ(contents(ReaderProfile::paths().tokens), "token");
  ReaderProfile::bindNetwork(ReaderProfile::networkPaths(false, false));
  EXPECT_STREQ(ReaderProfile::paths().wifi, "/.crosspoint/profiles/0/wifi.json");
  EXPECT_STREQ(ReaderProfile::paths().opds, "/.crosspoint/profiles/0/opds.json");
  EXPECT_STREQ(ReaderProfile::paths().tokens, "/.crosspoint/profiles/0/opds_tokens.json");
}

TEST(ReaderProfile, RetryEveryInterruptedMigrationStep) {
  for (int step = 0; step < 32; ++step) {
    SCOPED_TRACE(step);
    legacyCard();
    fake::failRename = step;
    const bool completed = boot();
    fake::failRename = -1;
    ASSERT_TRUE(boot());
    ASSERT_TRUE(boot());
    EXPECT_EQ(ReaderProfile::active(), 1u);
    EXPECT_EQ(contents("/.crosspoint/profiles/0/txt_12/progress.bin"), "text");
    EXPECT_EQ(contents("/.crosspoint/profiles/0/xtc_345/progress.bin"), "comic");
    EXPECT_EQ(contents("/.crosspoint/profiles/0/epub_12/sections.v1/a"), "old");
    JsonDocument device, personal;
    ASSERT_FALSE(deserializeJson(device, contents(device_settings::PATH)));
    ASSERT_FALSE(deserializeJson(personal, contents("/.crosspoint/profiles/0/settings.json")));
    EXPECT_EQ(device["language"], "DE");
    EXPECT_EQ(device["uiTheme"], 3);
    EXPECT_EQ(device.size(), 2u);
    EXPECT_EQ(personal["fontSize"], 18);
    EXPECT_EQ(personal["touchReaderControls"], 1);
    EXPECT_EQ(personal["useDeviceWifi"], true);
    EXPECT_EQ(personal["useDeviceOpds"], true);
    EXPECT_EQ(personal[device_settings::INITIALIZE_GROUPS], true);
    EXPECT_EQ(personal.size(), 5u);
    if (completed) {
      EXPECT_GT(step, 10);
      return;
    }
  }
  FAIL() << "Migration never completed";
}

TEST(ReaderProfile, FreshSettingsSeedOnlyDeviceSourcesBeforeBoardDefaults) {
  fake::reset();
  ASSERT_TRUE(boot());
  JsonDocument profile;
  ASSERT_FALSE(deserializeJson(profile, contents(ReaderProfile::paths().settings)));
  EXPECT_EQ(profile.size(), 3u);
  EXPECT_EQ(profile[device_settings::INITIALIZE_GROUPS], true);
  EXPECT_EQ(profile["useDeviceWifi"], true);
  EXPECT_EQ(profile["useDeviceOpds"], true);
}

TEST(ReaderProfile, NoMemoryForDirectoryScanLeavesDataInPlace) {
  legacyCard();
  const auto original = contents(device_settings::PATH);
  fake::failAlloc = 0;
  EXPECT_FALSE(boot());
  EXPECT_EQ(contents(device_settings::PATH), original);
  EXPECT_EQ(contents("/.crosspoint/koreader.json"), "first");
  ASSERT_TRUE(boot());
  EXPECT_EQ(contents("/.crosspoint/profiles/0/koreader.json"), "first");
}

TEST(ReaderProfile, LongUnrelatedNamesStayInPlace) {
  legacyCard();
  const std::string other = "/.crosspoint/" + std::string(120, 'x') + "/file";
  fake::add(other, "keep");
  ASSERT_TRUE(boot());
  EXPECT_EQ(contents(other), "keep");
  EXPECT_EQ(contents("/.crosspoint/profiles/0/txt_12/progress.bin"), "text");
}

TEST(ReaderProfile, InconsistentLookupsAndDirectoryErrorsStopBeforeOverwritingSettings) {
  legacyCard();
  const auto original = contents(device_settings::PATH);
  fake::directoryErrorPath = "/.crosspoint";
  EXPECT_FALSE(boot());
  EXPECT_EQ(contents(device_settings::PATH), original);
  fake::directoryErrorPath.clear();
  fake::failExistsPath = device_settings::PATH;
  EXPECT_FALSE(boot());
  EXPECT_EQ(contents(device_settings::PATH), original);

  // Interrupt after publishing personal settings, before replacing the device file.
  fake::failRename = 1;
  ASSERT_FALSE(boot());
  const char* path = "/.crosspoint/profiles/0/settings.json";
  const auto personal = contents(path);
  fake::failExistsPath = path;
  EXPECT_FALSE(boot());
  EXPECT_EQ(contents(path), personal);
  EXPECT_EQ(contents(device_settings::PATH), original);
  ASSERT_TRUE(boot());
  EXPECT_EQ(contents(path), personal);
}

TEST(ReaderProfile, ConflictOrBadSettingsStopsMigration) {
  legacyCard();
  fake::add("/.crosspoint/profiles/0/koreader.json", "conflict");
  EXPECT_FALSE(boot());
  EXPECT_EQ(contents("/.crosspoint/profiles/0/koreader.json"), "conflict");
  EXPECT_EQ(contents("/.crosspoint/koreader.json"), "first");
  legacyCard();
  fake::add("/.crosspoint/settings.json", "{");
  EXPECT_FALSE(boot());
  EXPECT_EQ(contents("/.crosspoint/settings.json"), "{");
  EXPECT_EQ(contents("/.crosspoint/koreader.json"), "first");
}

bool seed(const ReaderProfile::SeedPaths& target) { return Storage.writeFile(target.settings, R"({"language":"DE"})"); }

TEST(ReaderProfile, FailedFolderLookupDoesNotClaimExistingProfiles) {
  legacyCard();
  const auto legacy = contents(SELECTOR);
  fake::add("/.crosspoint/profiles/0/profile.name", "Existing");
  fake::failExistsPath = "/.crosspoint/profiles/0";
  EXPECT_FALSE(boot());
  EXPECT_EQ(contents(SELECTOR), legacy);
  EXPECT_EQ(contents("/.crosspoint/profiles/0/profile.name"), "Existing");
  EXPECT_TRUE(Storage.exists("/.crosspoint/koreader.json"));

  fake::reset();
  ASSERT_TRUE(boot());
  const auto original = contents(SELECTOR);
  fake::add("/.crosspoint/profiles/1/settings.json", "untouched");
  fake::failExistsPath = "/.crosspoint/profiles/1";
  EXPECT_FALSE(ReaderProfile::addOnRestart("Alice", seed));
  EXPECT_EQ(contents(SELECTOR), original);
  ASSERT_TRUE(boot());
  ASSERT_TRUE(Storage.exists("/.crosspoint/profiles/1/settings.json"));
  EXPECT_EQ(contents("/.crosspoint/profiles/1/settings.json"), "untouched");
}

TEST(ReaderProfile, DirectoryReadErrorStopsReservation) {
  fake::reset();
  ASSERT_TRUE(boot());
  const auto original = contents(SELECTOR);
  fake::directoryErrorPath = "/.crosspoint/profiles";
  EXPECT_FALSE(ReaderProfile::addOnRestart("Alice", seed));
  EXPECT_EQ(contents(SELECTOR), original);
  EXPECT_FALSE(Storage.exists("/.crosspoint/profiles/1"));
  fake::directoryErrorPath.clear();
  EXPECT_TRUE(ReaderProfile::addOnRestart("Alice", seed));
}

TEST(ReaderProfile, BadIndexOrMissingFolderStopsBootBeforeAccounts) {
  fake::reset();
  ASSERT_TRUE(boot());
  ASSERT_TRUE(ReaderProfile::addOnRestart("Alice", seed));
  fake::failRead = 0;
  EXPECT_FALSE(ReaderProfile::loadAtBoot());
  ASSERT_TRUE(boot());
  ASSERT_TRUE(Storage.rename(SELECTOR, "/.crosspoint/profiles.json.bak"));
  fake::add(SELECTOR, "incomplete");
  ASSERT_TRUE(boot());
  EXPECT_STREQ(ReaderProfile::name(), "Alice");
  Storage.remove(ReaderProfile::root());
  EXPECT_FALSE(ReaderProfile::loadAtBoot());
  Storage.remove("/.crosspoint/profiles.json.bak");
  EXPECT_FALSE(ReaderProfile::loadAtBoot());
  Storage.remove(SELECTOR);
  EXPECT_FALSE(ReaderProfile::loadAtBoot());
}

TEST(ReaderProfile, NamedFoldersAreStableAndStartSignedOut) {
  fake::reset();
  ASSERT_TRUE(boot());
  ASSERT_TRUE(ReaderProfile::renameActive("Simon"));
  fake::add(ReaderProfile::paths().sync, "first");
  fake::add(ReaderProfile::paths().tokens, "private");
  EXPECT_FALSE(ReaderProfile::addOnRestart(" Simon ", seed));
  EXPECT_FALSE(ReaderProfile::addOnRestart("  ", seed));
  EXPECT_FALSE(ReaderProfile::addOnRestart(std::string(25, 'a'), seed));
  ASSERT_TRUE(ReaderProfile::addOnRestart(" Alice ", seed));
  ASSERT_TRUE(boot());
  EXPECT_STREQ(ReaderProfile::name(), "Alice");
  EXPECT_TRUE(Storage.exists(ReaderProfile::paths().settings));
  EXPECT_FALSE(Storage.exists(ReaderProfile::paths().tokens));
  EXPECT_FALSE(Storage.exists(ReaderProfile::paths().sync));
  fake::add(ReaderProfile::paths().sync, "second");
  ASSERT_TRUE(ReaderProfile::renameActive("../Éva"));
  ASSERT_TRUE(boot());
  EXPECT_STREQ(ReaderProfile::name(), "../Éva");
  EXPECT_STREQ(ReaderProfile::paths().sync, "/.crosspoint/profiles/1/koreader.json");
  ASSERT_TRUE(ReaderProfile::addOnRestart("Third", seed));
  ASSERT_TRUE(boot());
  ASSERT_TRUE(ReaderProfile::addOnRestart("Fourth", seed));
  ASSERT_TRUE(boot());
  ASSERT_TRUE(ReaderProfile::addOnRestart("Fifth", seed));
  ASSERT_TRUE(boot());
  EXPECT_EQ(ReaderProfile::count(), 5u);
  ASSERT_TRUE(ReaderProfile::selectOnRestart(0));
  ASSERT_TRUE(boot());
  EXPECT_STREQ(ReaderProfile::name(), "Simon");
  EXPECT_EQ(Storage.open(ReaderProfile::paths().sync).size(), 5u);
  ASSERT_TRUE(ReaderProfile::selectOnRestart(1));
  ASSERT_TRUE(boot());
  EXPECT_EQ(Storage.open(ReaderProfile::paths().sync).size(), 6u);
  fake::files.at(SELECTOR)->bytes[1] = 0;
  EXPECT_FALSE(ReaderProfile::loadAtBoot());
}

TEST(ReaderProfile, RenameInactiveChangesOnlyTheDisplayedReaderAndKeepsTheActiveSelection) {
  fake::reset();
  ASSERT_TRUE(boot());
  fake::add(ReaderProfile::paths().sync, "first");
  ASSERT_TRUE(ReaderProfile::addOnRestart("Alice", seed));
  ASSERT_TRUE(boot());
  const auto selector = contents(SELECTOR);
  EXPECT_FALSE(ReaderProfile::renameInactive(1, "Alice", "New"));
  EXPECT_FALSE(ReaderProfile::renameInactive(2, "Missing", "New"));
  EXPECT_FALSE(ReaderProfile::renameInactive(0, "Stale", "New"));
  EXPECT_FALSE(ReaderProfile::renameInactive(0, "Standard", " Alice "));
  EXPECT_FALSE(ReaderProfile::renameInactive(0, "Standard", "   "));
  fake::failWrite = 0;
  EXPECT_FALSE(ReaderProfile::renameInactive(0, "Standard", "New"));
  ASSERT_TRUE(ReaderProfile::renameInactive(0, "Standard", " Éva "));
  EXPECT_STREQ(ReaderProfile::name(), "Alice");
  EXPECT_EQ(contents(SELECTOR), selector);
  EXPECT_EQ(contents("/.crosspoint/profiles/0/koreader.json"), "first");
  ASSERT_TRUE(boot());
  EXPECT_EQ(ReaderProfile::active(), 1u);
  EXPECT_FALSE(ReaderProfile::renameActive("Éva"));
  ReaderProfile::Name label;
  ASSERT_TRUE(ReaderProfile::readName(0, label));
  EXPECT_STREQ(label, "Éva");
  ASSERT_EQ(ReaderProfile::removeInactive(0, "Éva"), ReaderProfile::Removal::Removed);
  EXPECT_FALSE(ReaderProfile::renameInactive(0, "Éva", "New"));
}

TEST(ReaderProfile, DeleteKeepsOtherIdsAndSharedFilesAndNeverReusesAFolder) {
  fake::reset();
  ASSERT_TRUE(boot());
  using Removal = ReaderProfile::Removal;
  EXPECT_EQ(ReaderProfile::removeInactive(0, "Standard"), Removal::Failed);
  fake::add("/.crosspoint/opds.json", "device");
  fake::add("/Books/Shared.epub", "shared");
  fake::add(ReaderProfile::paths().sync, "first");
  ASSERT_TRUE(ReaderProfile::addOnRestart("../Alice", seed));
  ASSERT_TRUE(boot());
  fake::add(ReaderProfile::paths().sync, "personal");
  fake::add(ReaderProfile::paths().clippingExport);
  fake::add(cache() + "/sections/1.bin");
  fake::add(std::string(ReaderProfile::paths().bookmarks) + "b.json");
  ASSERT_TRUE(ReaderProfile::addOnRestart("Other", seed));
  ASSERT_TRUE(boot());
  fake::add(ReaderProfile::paths().sync, "last");
  EXPECT_EQ(ReaderProfile::removeInactive(2, "Other"), Removal::Failed);
  EXPECT_EQ(ReaderProfile::removeInactive(1, "wrong"), Removal::Failed);
  EXPECT_EQ(ReaderProfile::removeInactive(3, "missing"), Removal::Failed);
  ASSERT_EQ(ReaderProfile::removeInactive(1, "../Alice", [] { ++fake::delays; }), Removal::Removed);
  EXPECT_GT(fake::delays, 3u);
  EXPECT_TRUE(Storage.exists("/.crosspoint/profiles/1/deleted.id"));
  for (const auto& entry : fake::files) {
    if (entry.first.starts_with("/.crosspoint/profiles/1/"))
      EXPECT_EQ(entry.first, "/.crosspoint/profiles/1/deleted.id");
  }
  EXPECT_FALSE(ReaderProfile::selectOnRestart(1));
  EXPECT_EQ(ReaderProfile::removeInactive(1, "../Alice"), Removal::Failed);
  ASSERT_TRUE(boot());
  EXPECT_EQ(ReaderProfile::count(), 2u);
  EXPECT_EQ(ReaderProfile::active(), 2u);
  EXPECT_EQ(contents(ReaderProfile::paths().sync), "last");
  EXPECT_EQ(contents("/.crosspoint/profiles/0/koreader.json"), "first");
  EXPECT_EQ(contents("/.crosspoint/opds.json"), "device");
  EXPECT_EQ(contents("/Books/Shared.epub"), "shared");
  ASSERT_TRUE(ReaderProfile::selectOnRestart(0));
  ASSERT_TRUE(boot());
  EXPECT_FALSE(ReaderProfile::renameActive("Other"));
  ASSERT_TRUE(ReaderProfile::addOnRestart("../Alice", seed));
  ASSERT_TRUE(boot());
  EXPECT_EQ(ReaderProfile::active(), 3u);
  EXPECT_FALSE(Storage.exists(ReaderProfile::paths().sync));
  EXPECT_EQ(ReaderProfile::count(), 3u);
}

TEST(ReaderProfile, RemovingFirstLeavesOnlyActiveAndDoesNotRunMigrationAgain) {
  fake::reset();
  ASSERT_TRUE(boot());
  ASSERT_TRUE(ReaderProfile::addOnRestart("Alice", seed));
  ASSERT_TRUE(boot());
  EXPECT_TRUE(ReaderProfile::sharedDevice());
  ASSERT_EQ(ReaderProfile::removeInactive(0, "Standard"), ReaderProfile::Removal::Removed);
  EXPECT_FALSE(ReaderProfile::sharedDevice());
  ASSERT_TRUE(boot());
  EXPECT_FALSE(ReaderProfile::sharedDevice());
  EXPECT_FALSE(ReaderProfile::contains(0));
  EXPECT_FALSE(ReaderProfile::selectOnRestart(0));
  EXPECT_TRUE(Storage.exists("/.crosspoint/profiles/0/deleted.id"));
  EXPECT_EQ(ReaderProfile::count(), 1u);
  ASSERT_TRUE(ReaderProfile::renameActive("Standard"));
  ASSERT_TRUE(ReaderProfile::addOnRestart("New", seed));
  ASSERT_TRUE(boot());
  EXPECT_EQ(ReaderProfile::active(), 2u);
  EXPECT_EQ(ReaderProfile::count(), 2u);
}

TEST(ReaderProfile, RemovalRequiresCompleteMarkerAndRetriesOnlyConfirmedCleanup) {
  fake::reset();
  ASSERT_TRUE(boot());
  ASSERT_TRUE(ReaderProfile::addOnRestart("Alice", seed));
  ASSERT_TRUE(boot());
  ASSERT_TRUE(ReaderProfile::selectOnRestart(0));
  ASSERT_TRUE(boot());
  using Removal = ReaderProfile::Removal;
  fake::failAlloc = 0;
  EXPECT_EQ(ReaderProfile::removeInactive(1, "Alice"), Removal::Failed);
  fake::failWrite = 0;
  EXPECT_EQ(ReaderProfile::removeInactive(1, "Alice"), Removal::Failed);
  fake::shortWrite = 5;
  EXPECT_EQ(ReaderProfile::removeInactive(1, "Alice"), Removal::Failed);
  ASSERT_TRUE(boot());
  ASSERT_TRUE(ReaderProfile::contains(1));
  EXPECT_EQ(contents("/.crosspoint/profiles/1/profile.name"), "Alice");
  fake::failNamePath = "/.crosspoint/profiles/1/settings.json";
  EXPECT_EQ(ReaderProfile::removeInactive(1, "Alice"), Removal::Incomplete);
  EXPECT_FALSE(ReaderProfile::selectOnRestart(1));
  EXPECT_TRUE(Storage.exists("/.crosspoint/profiles/1/deleted.id"));
  fake::failNamePath.clear();
  ASSERT_TRUE(boot());
  EXPECT_FALSE(Storage.exists("/.crosspoint/profiles/1/settings.json"));
  EXPECT_TRUE(Storage.exists("/.crosspoint/profiles/1/deleted.id"));
  fake::add("/.crosspoint/profiles/1/deleted.id", std::string("/.crosspoint/profiles/0") + char(0));
  fake::add("/.crosspoint/profiles/1/unknown", "keep");
  ASSERT_TRUE(boot());
  EXPECT_EQ(contents("/.crosspoint/profiles/1/unknown"), "keep");
}

TEST(ReaderProfile, InterruptedListingDoesNotReportSuccessfulCleanup) {
  fake::reset();
  ASSERT_TRUE(boot());
  ASSERT_TRUE(ReaderProfile::addOnRestart("Alice", seed));
  ASSERT_TRUE(boot());
  fake::interruptedEntry = "/.crosspoint/profiles/0/profile.name";
  EXPECT_EQ(ReaderProfile::removeInactive(0, "Standard"), ReaderProfile::Removal::Incomplete);
  EXPECT_TRUE(Storage.exists("/.crosspoint/profiles/0/settings.json"));
  EXPECT_FALSE(ReaderProfile::selectOnRestart(0));
  fake::interruptedEntry.clear();
  ASSERT_TRUE(boot());
  EXPECT_FALSE(Storage.exists("/.crosspoint/profiles/0/settings.json"));
  EXPECT_FALSE(Storage.exists("/.crosspoint/profiles/0/profile.name"));
  EXPECT_STREQ(ReaderProfile::name(), "Alice");
}

TEST(ReaderProfile, PowerCutAfterMarkerKeepsOtherReaderBootableAndNeverSelectsRetiredId) {
  fake::reset();
  ASSERT_TRUE(boot());
  ASSERT_TRUE(ReaderProfile::addOnRestart("Alice", seed));
  ASSERT_TRUE(boot());
  fake::add("/.crosspoint/profiles/0/deleted.id", std::string("/.crosspoint/profiles/0") + char(0));
  fake::add("/.crosspoint/profiles/0/epub_2/sections/2.bin");
  fake::failAlloc = 0;
  ASSERT_TRUE(boot());
  EXPECT_EQ(ReaderProfile::active(), 1u);
  EXPECT_EQ(ReaderProfile::count(), 1u);
  EXPECT_TRUE(Storage.exists("/.crosspoint/profiles/0/profile.name"));
  fake::failRead = 0;
  EXPECT_FALSE(ReaderProfile::selectOnRestart(0));
  ASSERT_TRUE(boot());
  EXPECT_FALSE(Storage.exists("/.crosspoint/profiles/0/profile.name"));
  EXPECT_FALSE(Storage.exists("/.crosspoint/profiles/0/epub_2"));
  EXPECT_TRUE(Storage.exists("/.crosspoint/profiles/0/deleted.id"));
  EXPECT_STREQ(ReaderProfile::name(), "Alice");
}

TEST(ProfilePicker, PagesKeepTheDisplayedIdsAcrossGaps) {
  using profile_picker::Page;
  const auto contains = [](uint32_t id) { return id != 0 && id != 3 && id != 8; };
  Page first{0, 5, 7};
  ASSERT_TRUE(first.load(10, contains));
  EXPECT_EQ(first.idAt(0), 5u);
  EXPECT_EQ(first.idAt(1), 1u);
  EXPECT_EQ(first.idAt(2), 2u);
  EXPECT_EQ(first.idAt(3), 4u);
  EXPECT_EQ(first.idAt(4), 6u);
  EXPECT_TRUE(first.hasNext());
  Page last{4, 5, 7};
  ASSERT_TRUE(last.load(10, contains));
  EXPECT_EQ(last.idAt(1), 7u);
  EXPECT_EQ(last.idAt(2), 9u);
  EXPECT_FALSE(last.hasNext());
  EXPECT_FALSE(last.load(9, contains));
}

TEST(ReaderProfile, FailedSwitchKeepsPreviousSelection) {
  fake::reset();
  ASSERT_TRUE(boot());
  EXPECT_FALSE(ReaderProfile::selectOnRestart(4));
  fake::failWrite = 0;
  EXPECT_FALSE(ReaderProfile::addOnRestart("Alice", seed));
  ASSERT_TRUE(boot());
  EXPECT_EQ(ReaderProfile::active(), 0u);
  ASSERT_TRUE(ReaderProfile::renameActive("Simon"));
  fake::failWrite = 0;
  EXPECT_FALSE(ReaderProfile::addOnRestart("Alice", seed));
  ASSERT_TRUE(boot());
  EXPECT_FALSE(ReaderProfile::sharedDevice());
  fake::failRename = 3;
  EXPECT_FALSE(ReaderProfile::addOnRestart("Alice", seed));
  ASSERT_TRUE(boot());
  EXPECT_FALSE(ReaderProfile::sharedDevice());
  ASSERT_TRUE(ReaderProfile::addOnRestart("Alice", seed));
  ASSERT_TRUE(boot());
  fake::failRename = 0;
  EXPECT_FALSE(ReaderProfile::selectOnRestart(0));
  ASSERT_TRUE(boot());
  EXPECT_STREQ(ReaderProfile::name(), "Alice");
}

TEST(ReaderProfile, SyncWriteFailureKeepsTheOriginalAndReleasesTheNewFolder) {
  fake::reset();
  ASSERT_TRUE(boot());
  fake::add(ReaderProfile::paths().sync, "first");
  const auto copy = [](const ReaderProfile::SeedPaths& target) {
    return seed(target) && Storage.writeFile(target.sync, R"({"syncOnSleep":true})");
  };
  fake::failWritePath = "/.crosspoint/profiles/1/koreader.json.tmp";
  EXPECT_FALSE(ReaderProfile::addOnRestart("Alice", copy));
  ASSERT_TRUE(boot());
  EXPECT_EQ(ReaderProfile::active(), 0u);
  EXPECT_EQ(contents(ReaderProfile::paths().sync), "first");
  EXPECT_FALSE(Storage.exists("/.crosspoint/profiles/1"));
  ASSERT_TRUE(ReaderProfile::addOnRestart("Alice", copy));
  ASSERT_TRUE(boot());
  EXPECT_EQ(contents(ReaderProfile::paths().sync), R"({"syncOnSleep":true})");
  EXPECT_EQ(contents("/.crosspoint/profiles/0/koreader.json"), "first");
}

TEST(ReaderProfile, InterruptedCreationReleasesUnpublishedId) {
  fake::reset();
  ASSERT_TRUE(boot());
  ASSERT_TRUE(ReaderProfile::addOnRestart("Alice", seed));
  ASSERT_TRUE(boot());
  ASSERT_TRUE(ReaderProfile::addOnRestart("Bob", seed));
  ASSERT_TRUE(boot());
  // Leave the reservation on disk, then model a power cut after seeding the folder.
  fake::failRename = 3;
  ASSERT_FALSE(ReaderProfile::addOnRestart("Carol", seed));
  Storage.mkdir("/.crosspoint/profiles/3");
  fake::add("/.crosspoint/profiles/3/settings.json", "{}");
  fake::add("/.crosspoint/profiles/3/opds.json.tmp", "{");
  fake::add("/.crosspoint/profiles/3/koreader.json", "{}");
  fake::add("/.crosspoint/profiles/3/koreader.json.tmp", "{");
  ASSERT_TRUE(boot());
  EXPECT_STREQ(ReaderProfile::name(), "Bob");
  EXPECT_EQ(ReaderProfile::count(), 3u);
  ASSERT_TRUE(ReaderProfile::addOnRestart("Carol", seed));
  ASSERT_TRUE(boot());
  EXPECT_STREQ(ReaderProfile::name(), "Carol");
}

TEST(ReaderProfile, ManyUsersRequireOnlyTheActiveNameAtBoot) {
  fake::reset();
  ASSERT_TRUE(boot());
  for (unsigned id = 1; id <= 128; ++id) {
    const std::string name = "Reader " + std::to_string(id);
    ASSERT_TRUE(ReaderProfile::addOnRestart(name, seed));
    fake::reads = 0;
    ASSERT_TRUE(boot());
    EXPECT_LE(fake::reads, 2u);
    EXPECT_EQ(ReaderProfile::name(), name);
    EXPECT_EQ(ReaderProfile::active(), id);
    EXPECT_EQ(ReaderProfile::root(), "/.crosspoint/profiles/" + std::to_string(id));
  }
  EXPECT_EQ(ReaderProfile::count(), 129u);
  EXPECT_LT(Storage.open(SELECTOR).size(), 128u);
  EXPECT_FALSE(ReaderProfile::renameActive("Reader 3"));
  ASSERT_TRUE(ReaderProfile::selectOnRestart(3));
  ASSERT_TRUE(boot());
  EXPECT_STREQ(ReaderProfile::name(), "Reader 3");
  ReaderProfile::Name name;
  EXPECT_TRUE(ReaderProfile::readName(128, name));
  EXPECT_STREQ(name, "Reader 128");
  EXPECT_FALSE(ReaderProfile::readName(129, name));
  fake::delays = 0;
  ASSERT_TRUE(ReaderProfile::renameActive("Léa", [] { ++fake::delays; }));
  EXPECT_EQ(fake::delays, 16u);
  ASSERT_TRUE(ReaderProfile::selectOnRestart(128));
  ASSERT_TRUE(boot());
  EXPECT_STREQ(ReaderProfile::name(), "Reader 128");
  EXPECT_TRUE(ReaderProfile::readName(3, name));
  EXPECT_STREQ(name, "Léa");
}

TEST(DeviceSettings, MergeBothDirectionsPreservesPrivateValuesAndResetsOptionalFields) {
  JsonDocument device;
  JsonDocument profile;
  ASSERT_FALSE(deserializeJson(device, R"({"language":"DE","uiTheme":3,"clockFormat":1,"libraryUseMetadata":1,
    "fontSize":14,"orientation":1,"touchReaderControls":1,"unknown":"keep","pluginsEnabled":0})"));
  ASSERT_FALSE(deserializeJson(profile, R"({"language":"EN","uiTheme":0,"uiFontFamilyName":"Old","keyboardLayouts":8,
    "fontSize":19,"orientation":2,"touchReaderControls":0,"useDeviceWifi":true,"pluginsEnabled":1})"));
  bool changed = false;
  ASSERT_TRUE(device_settings::merge(profile, device, changed));
  EXPECT_TRUE(changed);
  EXPECT_EQ(profile["language"], "DE");
  EXPECT_EQ(profile["clockFormat"], 1);
  EXPECT_EQ(profile["uiTheme"], 3);
  EXPECT_EQ(profile["libraryUseMetadata"], 1);
  EXPECT_TRUE(profile["uiFontFamilyName"].isNull());
  EXPECT_TRUE(profile["keyboardLayouts"].isNull());
  EXPECT_EQ(profile["fontSize"], 19);
  EXPECT_EQ(profile["orientation"], 2);
  EXPECT_EQ(profile["touchReaderControls"], 0);
  EXPECT_EQ(profile["pluginsEnabled"], 1);
  EXPECT_TRUE(profile["useDeviceWifi"].as<bool>());
  ASSERT_TRUE(device_settings::merge(device, profile, changed));
  EXPECT_FALSE(changed);

  profile["uiFontFamilyName"] = "New";
  profile["clockFormat"] = 0;
  profile["keyboardLayouts"] = 12;
  ASSERT_TRUE(device_settings::merge(device, profile, changed));
  EXPECT_TRUE(changed);
  profile.clear();
  EXPECT_EQ(device["uiFontFamilyName"], "New");
  EXPECT_EQ(device["clockFormat"], 0);
  EXPECT_EQ(device["keyboardLayouts"], 12);
  EXPECT_EQ(device["unknown"], "keep");
  EXPECT_EQ(device["pluginsEnabled"], 0);
  EXPECT_EQ(device["fontSize"], 14);
  EXPECT_EQ(device["touchReaderControls"], 1);
  EXPECT_TRUE(device["useDeviceWifi"].isNull());
  EXPECT_FALSE(device_settings::merge(device, profile, changed));
  EXPECT_EQ(device["language"], "DE");
}

TEST(ReaderProfile, DeviceSourcesCanChangeIndependentlyWithoutSharingSync) {
  fake::reset();
  ASSERT_TRUE(boot());
  ASSERT_TRUE(ReaderProfile::addOnRestart("Alice", seed));
  ASSERT_TRUE(boot());
  ReaderProfile::bindNetwork(ReaderProfile::networkPaths(true, false));
  EXPECT_STREQ(ReaderProfile::paths().wifi, "/.crosspoint/wifi.json");
  EXPECT_STREQ(ReaderProfile::paths().opds, "/.crosspoint/profiles/1/opds.json");
  EXPECT_STREQ(ReaderProfile::paths().tokens, "/.crosspoint/profiles/1/opds_tokens.json");
  fake::add(ReaderProfile::paths().opds, "own");
  ReaderProfile::bindNetwork(ReaderProfile::networkPaths(false, true));
  EXPECT_STREQ(ReaderProfile::paths().wifi, "/.crosspoint/profiles/1/wifi.json");
  EXPECT_STREQ(ReaderProfile::paths().opds, "/.crosspoint/opds.json");
  EXPECT_STREQ(ReaderProfile::paths().tokens, "/.crosspoint/opds_tokens.json");
  EXPECT_STREQ(ReaderProfile::paths().sync, "/.crosspoint/profiles/1/koreader.json");
  EXPECT_STREQ(ReaderProfile::paths().settings, "/.crosspoint/profiles/1/settings.json");
  EXPECT_FALSE(Storage.exists(ReaderProfile::paths().opds));
  ReaderProfile::bindNetwork(ReaderProfile::networkPaths(false, false));
  EXPECT_TRUE(Storage.exists(ReaderProfile::paths().opds));
}

TEST(ReaderProfile, InterruptedNameAndCorruptSelector) {
  fake::reset();
  ASSERT_TRUE(boot());
  ASSERT_TRUE(ReaderProfile::renameActive("Original"));
  ASSERT_TRUE(ReaderProfile::addOnRestart("Alice", seed));
  ASSERT_TRUE(boot());
  ASSERT_TRUE(Storage.rename("/.crosspoint/profiles/1/profile.name", "/.crosspoint/profiles/1/profile.name.bak"));
  fake::add("/.crosspoint/profiles/1/profile.name", "uncommitted");
  ASSERT_TRUE(boot());
  EXPECT_STREQ(ReaderProfile::name(), "Alice");
  fake::add(SELECTOR, R"({"version":1,"active":0,"count":2,"pending":false,"crc32":0})");
  EXPECT_FALSE(ReaderProfile::loadAtBoot());
  fake::add(SELECTOR, std::string(129, 'x'));
  EXPECT_FALSE(ReaderProfile::loadAtBoot());
}

TEST(ReaderProfile, FailedReadIsNotANewBook) {
  fake::reset();
  ASSERT_TRUE(boot());
  uint8_t data[10];
  ASSERT_TRUE(ProgressFile::writeAtomic(cache(), CHAPTER_3, sizeof(CHAPTER_3)));
  fake::failRead = 0;
  EXPECT_EQ(ProgressFile::read(cache(), data, sizeof(data)), -1);
  checkPosition(CHAPTER_3);
  ASSERT_TRUE(Storage.rename((cache() + "/progress.bin").c_str(), (cache() + "/progress.bin.bak").c_str()));
  fake::failRead = 0;
  EXPECT_EQ(ProgressFile::read(cache(), data, sizeof(data)), -1);
  checkPosition(CHAPTER_3);
  fake::add(cache() + "/progress.bin", "bad");
  EXPECT_EQ(ProgressFile::read(cache(), data, sizeof(data)), -1);
}

TEST(ReaderProfile, FailedProgressWriteKeepsPreviousPosition) {
  fake::reset();
  ASSERT_TRUE(boot());
  ASSERT_TRUE(ProgressFile::writeAtomic(cache(), CHAPTER_3, sizeof(CHAPTER_3)));
  fake::shortWrite = 3;
  EXPECT_FALSE(ProgressFile::writeAtomic(cache(), CHAPTER_8, sizeof(CHAPTER_8)));
  checkPosition(CHAPTER_3);
  fake::failClosePath = cache() + "/progress.bin.tmp";
  EXPECT_FALSE(ProgressFile::writeAtomic(cache(), CHAPTER_8, sizeof(CHAPTER_8)));
  checkPosition(CHAPTER_3);
  fake::failRename = 0;
  EXPECT_FALSE(ProgressFile::writeAtomic(cache(), CHAPTER_8, sizeof(CHAPTER_8)));
  checkPosition(CHAPTER_3);
  ASSERT_TRUE(Storage.rename((cache() + "/progress.bin").c_str(), (cache() + "/progress.bin.bak").c_str()));
  checkPosition(CHAPTER_3);
}
}  // namespace
