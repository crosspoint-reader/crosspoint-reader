#include "ReaderProfile.h"

#include <ArduinoJson.h>
#include <CredentialIntegrity.h>
#include <HalStorage.h>
#include <Logging.h>
#include <Memory.h>
#include <strings.h>

#include <cstdio>
#include <cstring>
#include <string>

#include "ProfileMigration.h"

uint32_t ReaderProfile::profileCount = 1;

namespace {
constexpr char DIR[] = "/.crosspoint/profiles";
constexpr char INDEX[] = "/.crosspoint/profiles.json";
constexpr char BACKUP[] = "/.crosspoint/profiles.json.bak";
constexpr size_t INDEX_BYTES = 128;

using Root = char[ReaderProfile::ROOT_BYTES];
void folder(uint32_t id, Root& out) { snprintf(out, sizeof(out), "%s/%lu", DIR, static_cast<unsigned long>(id)); }

template <size_t N, size_t S>
void join(char (&dest)[N], const Root& root, const char (&suffix)[S]) {
  static_assert(N >= sizeof(Root) + S - 1);
  const size_t size = strlen(root);
  memcpy(dest, root, size);
  memcpy(dest + size, suffix, S);
}

void seedPaths(const Root& root, ReaderProfile::SeedPaths& target) {
  join(target.settings, root, "/settings.json");
  join(target.sync, root, "/koreader.json");
}

bool isFolder(const char* path) {
  auto dir = Storage.open(path);
  return dir && dir.isDirectory();
}

using NamePath = char[sizeof(Root) + sizeof("/profile.name.bak")];
void namePath(uint32_t id, NamePath& path) {
  Root root;
  folder(id, root);
  join(path, root, "/profile.name");
}

bool writeBytes(const char* path, std::string_view data) {
  char temp[sizeof(NamePath) + 4];
  const int length = snprintf(temp, sizeof(temp), "%s.tmp", path);
  if (length < 0 || static_cast<size_t>(length) >= sizeof(temp)) return false;
  HalFile file;
  return Storage.openFileForWrite("PROFILE", temp, file) &&
         file.write(reinterpret_cast<const uint8_t*>(data.data()), data.size()) == data.size() && file.close() &&
         Storage.replaceFile(temp, path);
}

bool writeName(uint32_t id, std::string_view name) {
  NamePath path;
  namePath(id, path);
  return writeBytes(path, name);
}

// The index stays small. Only visible names are loaded when browsing profiles.
uint32_t checksum(uint32_t active, uint32_t count, bool pending, bool migrating, bool legacy = false) {
  const uint32_t fields[] = {active, count, pending ? 1u : 0u, 2u, migrating ? 1u : 0u};
  return credential_integrity::crc32(
      {reinterpret_cast<const char*>(fields), legacy ? 3 * sizeof(uint32_t) : sizeof(fields)});
}

bool publish(uint32_t active, uint32_t count, bool pending = false, bool migrating = false) {
  char data[INDEX_BYTES];
  const int length =
      snprintf(data, sizeof(data), R"({"version":2,"active":%lu,"count":%lu,"pending":%s,"migrating":%s,"crc32":%lu})",
               static_cast<unsigned long>(active), static_cast<unsigned long>(count), pending ? "true" : "false",
               migrating ? "true" : "false", static_cast<unsigned long>(checksum(active, count, pending, migrating)));
  return length > 0 && static_cast<size_t>(length) < sizeof(data) &&
         writeBytes(INDEX, {data, static_cast<size_t>(length)});
}

enum class Layout { Legacy, Migrating, Current };

bool readIndex(const char* path, uint32_t& active, uint32_t& count, bool& pending, Layout& layout) {
  char data[INDEX_BYTES];
  auto file = Storage.open(path);
  if (!file) return false;
  const size_t bytes = file.size();
  if (!bytes || bytes >= sizeof(data)) return false;
  const int size = static_cast<int>(bytes);
  if (file.read(data, size) != size || data[size - 1] != '}') return false;
  JsonDocument doc;
  if (deserializeJson(doc, data, size) || !doc["active"].is<uint32_t>() || !doc["count"].is<uint32_t>() ||
      !doc["pending"].is<bool>() || !doc["crc32"].is<uint32_t>())
    return false;
  const bool legacy = doc["version"] == 1;
  if (!legacy && (doc["version"] != 2 || !doc["migrating"].is<bool>())) return false;
  const bool migrating = !legacy && doc["migrating"].as<bool>();
  layout = legacy ? Layout::Legacy : (migrating ? Layout::Migrating : Layout::Current);
  active = doc["active"];
  count = doc["count"];
  pending = doc["pending"];
  return active < count && doc["crc32"] == checksum(active, count, pending, migrating, legacy);
}

void discardSeed(uint32_t id) {
  Root root;
  folder(id, root);
  if (!isFolder(root)) return;
  ReaderProfile::SeedPaths target;
  seedPaths(root, target);
  NamePath path;
  namePath(id, path);
  // Earlier versions also wrote OPDS data before publishing a profile.
  char legacyOpds[sizeof(ReaderProfile::Paths::opds)];
  join(legacyOpds, root, "/opds.json");
  for (const char* file : {target.settings, legacyOpds, target.sync, path}) {
    Storage.remove(file);
    Storage.remove((std::string(file) + ".tmp").c_str());
  }
  Storage.rmdir(root);
}

constexpr char DELETED[] = "/deleted.id";
using RetiredPath = char[sizeof(Root) + sizeof(DELETED)];
void retiredPath(uint32_t id, RetiredPath& path) {
  Root root;
  folder(id, root);
  join(path, root, DELETED);
}

enum class Marker { Absent, Partial, Deleted, Unreadable };

Marker deletionMarker(uint32_t id) {
  RetiredPath path;
  retiredPath(id, path);
  auto marker = Storage.open(path);
  if (!marker) return Storage.exists(path) ? Marker::Unreadable : Marker::Absent;
  Root expected;
  folder(id, expected);
  Root stored{};
  const int bytes = strlen(expected) + 1;
  if (marker.isDirectory()) return Marker::Unreadable;
  if (marker.size() < static_cast<size_t>(bytes)) return Marker::Partial;
  if (marker.size() != static_cast<size_t>(bytes) || marker.read(stored, bytes) != bytes ||
      memcmp(stored, expected, bytes))
    return Marker::Unreadable;
  return Marker::Deleted;
}

// Publish a single, self-validating file in place. A directory rename on FAT
// can leave two entries pointing at the same clusters after power loss.
bool markDeleted(const RetiredPath& path, const Root& original) {
  HalFile marker;
  const size_t bytes = strlen(original) + 1;
  return Storage.openFileForWrite("PROFILE", path, marker) &&
         marker.write(reinterpret_cast<const uint8_t*>(original), bytes) == bytes && marker.close();
}

constexpr size_t NAME_SIZE = 255 * 3 + 1;

// A failed lookup can hide a folder that pending recovery would later erase.
bool folderAvailable(uint32_t id, void (*service)()) {
  Root root;
  folder(id, root);
  if (Storage.exists(root)) return false;
  auto dir = Storage.open(DIR);
  if (!dir) return id == 0 && !Storage.exists(DIR);
  if (!dir.isDirectory()) return false;
  auto name = makeUniqueNoThrow<char[]>(NAME_SIZE);
  if (!name) {
    LOG_ERR("PROFILE", "Cannot allocate %u bytes for folder check", static_cast<unsigned>(NAME_SIZE));
    return false;
  }
  const char* number = root + sizeof(DIR);
  for (auto entry = dir.openNextFile(); entry; entry = dir.openNextFile()) {
    if (service) service();
    if (!entry.getName(name.get(), NAME_SIZE) || strcmp(name.get(), number) == 0) return false;
  }
  return !dir.getError() && !dir.openNextFile() && !dir.getError();
}

bool clearPersonalFiles(HalFile& dir, char* name, unsigned depth, void (*service)()) {
  if (depth > 8 || !dir || !dir.isDirectory()) return false;
  bool changed = false;
  bool sawMarker = false;
  for (;;) {
    auto entry = dir.openNextFile();
    if (!entry) {
      // SdFat can stop at an invalid long name without setting a directory error.
      if (dir.getError() || dir.openNextFile() || dir.getError()) return false;
      if (!changed) return depth || sawMarker;
      dir.rewindDirectory();
      changed = sawMarker = false;
      continue;
    }
    if (service) service();
    if (!depth) {
      if (!entry.getName(name, NAME_SIZE)) return false;
      if (!strcasecmp(name, DELETED + 1)) {
        sawMarker = true;
        continue;
      }
    }
    if (entry.isDirectory() && !clearPersonalFiles(entry, name, depth + 1, service)) return false;
    if (!dir.removeChild(entry)) return false;
    changed = true;
  }
}

bool finishRemoval(const Root& root, char* name, void (*service)()) {
  auto dir = Storage.open(root);
  return clearPersonalFiles(dir, name, 0, service) && dir.close();
}

std::string_view trim(std::string_view text) {
  while (!text.empty() && text.front() == ' ') text.remove_prefix(1);
  while (!text.empty() && text.back() == ' ') text.remove_suffix(1);
  return text;
}

bool validText(std::string_view text) {
  if (text.empty() || text.size() > ReaderProfile::NAME_BYTES || text != trim(text)) return false;
  for (unsigned char ch : text) {
    if (ch < 32 || ch == 127) return false;
  }
  return true;
}
}  // namespace

void ReaderProfile::bindPaths() {
  folder(currentId, bound.root);
  seedPaths(bound.root, bound);
  join(bound.state, bound.root, "/state.json");
  join(bound.recent, bound.root, "/recent.json");
  join(bound.bookmarks, bound.root, "/bookmarks/");
  join(bound.clippings, bound.root, "/clippings");
  join(bound.clippingExport, bound.root, "/My Clippings.txt");
  join(bound.sessions, bound.root, "/reading_sessions.jsonl");
  join(bound.sessionCursor, bound.root, "/reading_sessions_sync.json");
  join(bound.frame, bound.root, "/sleep_frame.bin");
  bindNetwork(networkPaths(false, false));
  join(bound.passphrases, bound.root, "/lcp_passphrases.json");
}

bool ReaderProfile::loadAtBoot(void (*service)()) {
  currentId = 0;
  profileCount = nextId = 1;
  username[0] = 0;
  bool pending = false;
  Layout layout = Layout::Legacy;
  const bool interrupted = Storage.exists(BACKUP);
  if (interrupted || Storage.exists(INDEX)) {
    if (!readIndex(interrupted ? BACKUP : INDEX, currentId, profileCount, pending, layout)) return false;
  } else if (Storage.exists(DIR)) {
    return false;
  }
  bindPaths();
  if (layout == Layout::Legacy) {
    // Reserve the new folder before moving anything. Never adopt an unrelated directory.
    if (!folderAvailable(0, service) || !Storage.ensureDirectoryExists("/.crosspoint") ||
        !publish(currentId, profileCount, pending, true))
      return false;
  }
  if (layout != Layout::Current) {
    if (!migrateFirstProfile(service) || !publish(currentId, profileCount, pending)) return false;
  }
  nextId = profileCount;
  if (!isFolder(root())) return false;
  for (uint32_t id = 0; id < nextId; ++id) {
    if (service && id && id % 8 == 0) service();
    Root original;
    folder(id, original);
    if (id == 0 && !isFolder(original)) return false;
    const auto state = deletionMarker(id);
    if (state == Marker::Absent || state == Marker::Partial) continue;
    if (id == active()) return false;
    --profileCount;
    if (state == Marker::Unreadable) {
      LOG_ERR("PROFILE", "Cannot verify deletion marker for %s", original);
      continue;
    }
    auto name = makeUniqueNoThrow<char[]>(NAME_SIZE);
    if (!name || !finishRemoval(original, name.get(), service)) LOG_ERR("PROFILE", "Cleanup pending for %s", original);
  }
  if (nextId > 1 || Storage.exists("/.crosspoint/profiles/0/profile.name") ||
      Storage.exists("/.crosspoint/profiles/0/profile.name.bak")) {
    if (!readName(currentId, username)) return false;
  }
  if (pending) discardSeed(nextId);
  return true;
}

ReaderProfile::NetworkPaths ReaderProfile::networkPaths(bool deviceWifi, bool deviceOpds) {
  NetworkPaths paths;
  Root device = "/.crosspoint";
  join(paths.wifi, deviceWifi ? device : bound.root, "/wifi.json");
  join(paths.opds, deviceOpds ? device : bound.root, "/opds.json");
  join(paths.tokens, deviceOpds ? device : bound.root, "/opds_tokens.json");
  return paths;
}

void ReaderProfile::bindNetwork(const NetworkPaths& paths) {
  strcpy(bound.wifi, paths.wifi);
  strcpy(bound.opds, paths.opds);
  strcpy(bound.tokens, paths.tokens);
}

bool ReaderProfile::setInitialName(std::string_view label) {
  if (username[0]) return true;
  if (!validText(label)) label = "1";
  if (!writeName(active(), label)) return false;
  memcpy(username, label.data(), label.size());
  username[label.size()] = 0;
  return true;
}

bool ReaderProfile::contains(uint32_t id) {
  if (id >= nextId) return false;
  const auto state = deletionMarker(id);
  return state == Marker::Absent || state == Marker::Partial;
}

ReaderProfile::Removal ReaderProfile::removeInactive(uint32_t id, std::string_view expectedName, void (*service)()) {
  Name label;
  if (!sharedDevice() || id == active() || !readName(id, label) || expectedName != label) return Removal::Failed;
  Root original;
  folder(id, original);
  RetiredPath retired;
  retiredPath(id, retired);
  auto name = makeUniqueNoThrow<char[]>(NAME_SIZE);
  if (!name) return Removal::Failed;
  const bool saved = markDeleted(retired, original);
  const auto state = deletionMarker(id);
  if (state == Marker::Absent || state == Marker::Partial) return Removal::Failed;
  --profileCount;
  if (!saved || state != Marker::Deleted || !finishRemoval(original, name.get(), service)) return Removal::Incomplete;
  return Removal::Removed;
}

bool ReaderProfile::readName(uint32_t id, Name& out) {
  if (!contains(id)) return false;
  if (id == active() && username[0]) {
    memmove(out, username, sizeof(username));
    return true;
  }
  NamePath path;
  namePath(id, path);
  const size_t length = strlen(path);
  strcpy(path + length, ".bak");
  if (!Storage.exists(path)) path[length] = 0;
  auto file = Storage.open(path);
  if (!file) return false;
  const size_t size = file.size();
  if (size == 0 || size > NAME_BYTES) return false;
  if (file.read(out, size) != static_cast<int>(size) || !validText({out, size})) return false;
  out[size] = 0;
  return true;
}

bool ReaderProfile::validName(std::string_view text, uint32_t except, void (*service)()) {
  if (!validText(text)) return false;
  Name other;
  for (uint32_t id = 0; id < nextId; ++id) {
    if (service && id != 0 && id % 8 == 0) service();
    if (id != except && contains(id) && (!readName(id, other) || text == other)) return false;
  }
  return true;
}

bool ReaderProfile::renameActive(std::string_view text, void (*service)()) {
  text = trim(text);
  if (!validName(text, active(), service) || !Storage.ensureDirectoryExists(root()) || !writeName(active(), text))
    return false;
  memmove(username, text.data(), text.size());
  username[text.size()] = 0;
  return true;
}

bool ReaderProfile::renameInactive(uint32_t id, std::string_view expectedName, std::string_view text,
                                   void (*service)()) {
  Name label;
  text = trim(text);
  return id != active() && readName(id, label) && expectedName == label && validName(text, id, service) &&
         writeName(id, text);
}

bool ReaderProfile::selectOnRestart(uint32_t id) {
  Name label;
  Root target;
  folder(id, target);
  return id != active() && readName(id, label) && isFolder(target) && publish(id, nextId);
}

bool ReaderProfile::addOnRestart(std::string_view text, bool (*seed)(const SeedPaths&), void (*service)()) {
  text = trim(text);
  const uint32_t id = nextId;
  if (!username[0] || id == UINT32_MAX || !validName(text, id, service)) return false;
  Root root;
  folder(id, root);
  if (!folderAvailable(id, service)) return false;
  // Reserve the next ID before mkdir, retaining the old selection until the seed is complete.
  if (!publish(active(), nextId, true) || !Storage.ensureDirectoryExists(DIR) || !Storage.mkdir(root)) return false;
  SeedPaths target;
  seedPaths(root, target);
  if (seed(target) && writeName(id, text) && publish(id, id + 1)) return true;
  discardSeed(id);
  return false;
}
