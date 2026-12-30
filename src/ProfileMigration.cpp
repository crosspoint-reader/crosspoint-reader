#include "ProfileMigration.h"

#include <HalStorage.h>
#include <Memory.h>
#include <PersistableStore.h>
#include <strings.h>

#include <cstdio>
#include <cstring>
#include <string_view>

#include "DeviceSettings.h"
#include "ReaderProfile.h"

namespace {
// FAT and exFAT allow 255 UTF-16 code units, up to three UTF-8 bytes per unit.
constexpr size_t NAME_BYTES = 255 * 3 + 1;
constexpr char DEVICE[] = "/.crosspoint";
constexpr char FIRST[] = "/.crosspoint/profiles/0";
constexpr char SETTINGS_PATH[] = "/.crosspoint/profiles/0/settings.json";

// SdFat can stop at an invalid long name without setting a directory error.
// A later entry proves the walk ended early. Keep migration pending in that case.
bool reachedEnd(HalFile& directory) {
  return !directory.getError() && !directory.openNextFile() && !directory.getError();
}

// A failed SD lookup also returns false. Cross-check both settings paths
// against the directory listing before replacing either file.
bool inspectSettings(const char* folder, const char* path, bool& found, char* name, void (*service)()) {
  auto dir = Storage.open(folder);
  if (!dir || !dir.isDirectory()) return false;
  found = false;
  for (auto entry = dir.openNextFile(); entry; entry = dir.openNextFile()) {
    if (service) service();
    if (!entry.getName(name, NAME_BYTES)) return false;
    if (strcasecmp(name, "settings.json") == 0 || strcasecmp(name, "settings.json.bak") == 0) {
      if (entry.isDirectory()) return false;
      found = true;
    }
  }
  return reachedEnd(dir) && found == PersistableStoreBase::hasSavedFile(path);
}

// Publish the private copy before replacing the old combined settings. After
// interruption either version of the device file still has the shared keys.
bool splitSettings(char* name, void (*service)()) {
  bool combined, personal;
  if (!inspectSettings(DEVICE, device_settings::PATH, combined, name, service) ||
      !inspectSettings(FIRST, SETTINGS_PATH, personal, name, service))
    return false;
  JsonDocument original;
  if (combined) {
    if (!PersistableStoreBase::readDocFromFile(device_settings::PATH, original) || !original.is<JsonObject>())
      return false;
  }
  if (original["language"].isNull()) original["language"] = "EN";
  JsonDocument device;
  device.to<JsonObject>();
  bool changed;
  if (original.overflowed() || !device_settings::merge(device, original, changed)) return false;

  if (personal) {
    original.clear();
    if (!PersistableStoreBase::readDocFromFile(SETTINGS_PATH, original) || !original["useDeviceWifi"].is<bool>() ||
        !original["useDeviceOpds"].is<bool>())
      return false;
  } else {
    device_settings::removeShared(original);
    original["useDeviceWifi"] = true;
    original["useDeviceOpds"] = true;
    original[device_settings::INITIALIZE_GROUPS] = true;
    if (!PersistableStoreBase::writeDocToFile(SETTINGS_PATH, original)) return false;
  }
  return PersistableStoreBase::writeDocToFile(device_settings::PATH, device);
}

// Cache names contain a path hash and, for newer EPUBs, file size and FAT time.
// Never move a user directory just because its name starts with "epub_".
bool isLegacyCache(std::string_view name) {
  const bool epub = name.starts_with("epub_");
  if (!epub && !name.starts_with("txt_") && !name.starts_with("xtc_")) return false;
  name.remove_prefix(epub ? 5 : 4);
  unsigned fields = 0;
  while (true) {
    const auto length = name.find_first_not_of("0123456789");
    if (name.empty() || length == 0) return false;
    ++fields;
    if (length == std::string_view::npos) return fields == 1 || (epub && fields == 3);
    if (!epub || fields == 3 || name[length] != '_') return false;
    name.remove_prefix(length + 1);
  }
}

bool isPersonalFile(const char* name) {
  const size_t size = strlen(name);
  const size_t length = size > 4 && strcasecmp(name + size - 4, ".bak") == 0 ? size - 4 : size;
  for (const char* file : {"profile.name", "state.json", "recent.json", "koreader.json", "lcp_passphrases.json",
                           "reading_sessions.jsonl", "reading_sessions_sync.json", "sleep_frame.bin"}) {
    if (strlen(file) == length && strncasecmp(name, file, length) == 0) return true;
  }
  return false;
}

bool moveEntry(const char* name, bool cache) {
  char source[128], target[144];
  const int from = snprintf(source, sizeof(source), "%s/%s", DEVICE, name);
  const int to = snprintf(target, sizeof(target), "%s/%s", FIRST, name);
  if (from <= 0 || from >= static_cast<int>(sizeof(source)) || to <= 0 || to >= static_cast<int>(sizeof(target)))
    return false;
  if (Storage.exists(target)) return false;
  if (cache) {
    // Section files contain absolute image paths. Keep them out of the new layout.
    char sections[144], previous[144];
    snprintf(sections, sizeof(sections), "%s/sections", source);
    snprintf(previous, sizeof(previous), "%s/sections.v1", source);
    if (Storage.exists(sections) && (Storage.exists(previous) || !Storage.rename(sections, previous))) return false;
  }
  return Storage.rename(source, target);
}

bool moveEntries(char* name, void (*service)()) {
  auto dir = Storage.open(DEVICE);
  if (!dir || !dir.isDirectory()) return false;
  bool moved;
  do {
    moved = false;
    dir.rewindDirectory();
    for (auto entry = dir.openNextFile(); entry; entry = dir.openNextFile()) {
      if (service) service();
      const size_t length = entry.getName(name, NAME_BYTES);
      if (!length) return false;
      if (length >= 96) continue;
      const bool cache = entry.isDirectory() && isLegacyCache(name);
      if (entry.isDirectory()) {
        if (!cache && strcasecmp(name, "bookmarks") && strcasecmp(name, "clippings")) continue;
      } else if (!isPersonalFile(name)) {
        continue;
      }
      if (!entry.close() || !moveEntry(name, cache)) return false;
      moved = true;
    }
    if (!reachedEnd(dir)) return false;
    // A rename can change directory iteration order. Verify with a clean pass.
  } while (moved);
  return true;
}
// Only a single-reader card has an unambiguous owner for the old export.
bool moveClippingExport(char* name, void (*service)()) {
  constexpr char legacy[] = "/My Clippings.txt";
  if (ReaderProfile::sharedDevice()) return true;
  if (!Storage.exists(legacy)) {
    // A transient lookup failure must not leave the export in the shared browser.
    auto root = Storage.open("/");
    if (!root || !root.isDirectory()) return false;
    for (auto entry = root.openNextFile(); entry; entry = root.openNextFile()) {
      if (service) service();
      if (!entry.getName(name, NAME_BYTES) || strcasecmp(name, legacy + 1) == 0) return false;
    }
    return reachedEnd(root);
  }
  auto file = Storage.open(legacy);
  if (!file) return false;
  if (file.isDirectory()) return true;
  const char* target = ReaderProfile::paths().clippingExport;
  return file.close() && !Storage.exists(target) && Storage.rename(legacy, target);
}
}  // namespace

bool migrateFirstProfile(void (*service)()) {
  if (!Storage.ensureDirectoryExists("/.crosspoint/profiles") || !Storage.ensureDirectoryExists(FIRST)) return false;
  auto name = makeUniqueNoThrow<char[]>(NAME_BYTES);
  return name && splitSettings(name.get(), service) && moveEntries(name.get(), service) &&
         moveClippingExport(name.get(), service);
}
