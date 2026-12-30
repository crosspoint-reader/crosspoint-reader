#include "PersistableStore.h"

#include <HalStorage.h>
#include <Logging.h>
#include <Memory.h>
#include <ObfuscationUtils.h>
#include <strings.h>

#include <cstring>
#include <limits>

bool PersistableStoreBase::writeDocToFile(const char* path, const JsonDocument& doc) {
  if (doc.overflowed()) {
    LOG_ERR("PERSIST", "Incomplete JSON document for %s", path);
    return false;
  }
  Storage.mkdir("/.crosspoint");
  String json;
  serializeJson(doc, json);
  // String drops text it cannot allocate; a short result must not replace the file.
  if (json.length() != measureJson(doc)) {
    LOG_ERR("PERSIST", "Out of memory writing %s", path);
    return false;
  }
  if (!Storage.writeFile(path, json)) {
    LOG_ERR("PERSIST", "Failed to write %s", path);
    return false;
  }
  return true;
}

bool PersistableStoreBase::hasSavedFile(const char* path) {
  return Storage.exists(path) || Storage.exists((std::string(path) + ".bak").c_str());
}

bool PersistableStoreBase::confirmMissing(const char* path) {
  const char* slash = strrchr(path, '/');
  if (!slash || !slash[1]) return false;
  // Reuse the FAT long-name buffer for the parent path before scanning its entries.
  constexpr size_t capacity = 255 * 3 + 1;
  const size_t parentSize = slash == path ? 1 : slash - path;
  if (parentSize >= capacity) return false;
  auto name = makeUniqueNoThrow<char[]>(capacity);
  if (!name) {
    LOG_ERR("PERSIST", "Cannot allocate %u bytes to check %s", static_cast<unsigned>(capacity), path);
    return false;
  }
  memcpy(name.get(), path, parentSize);
  name[parentSize] = 0;
  auto dir = Storage.open(name.get());
  if (!dir || !dir.isDirectory()) return false;
  const char* file = slash + 1;
  const size_t length = strlen(file);
  for (auto entry = dir.openNextFile(); entry; entry = dir.openNextFile()) {
    if (!entry.getName(name.get(), capacity)) return false;
    if (strncasecmp(name.get(), file, length) != 0) continue;
    const char* suffix = name.get() + length;
    if (!*suffix || strcasecmp(suffix, ".bak") == 0) return false;
  }
  // SdFat can stop at an invalid long name without reporting a directory error.
  return !dir.getError() && !dir.openNextFile() && !dir.getError();
}

bool PersistableStoreBase::readDocFromFile(const char* path, JsonDocument& doc) {
  // readFile can recover a missing main file from writeFile's reserved backup.
  if (!hasSavedFile(path)) {
    return false;  // Expected on first boot — not an error.
  }
  String json = Storage.readFile(path);
  if (json.isEmpty()) {
    LOG_ERR("PERSIST", "Failed to read %s (empty)", path);
    return false;
  }
  auto error = deserializeJson(doc, json);
  if (error) {
    LOG_ERR("PERSIST", "JSON parse error in %s: %s", path, error.c_str());
    return false;
  }
  return true;
}

std::string PersistableStoreBase::extractPassword(JsonVariantConst doc, bool& needsResave) {
  bool valid = false;
  return extractPassword(doc, needsResave, std::numeric_limits<size_t>::max(), valid);
}

std::string PersistableStoreBase::extractPassword(JsonVariantConst doc, bool& needsResave, const size_t maxLength,
                                                  bool& valid) {
  valid = true;
  bool ok = false;
  bool tooLong = false;
  std::string pass = obfuscation::deobfuscateFromBase64(doc["password_obf"] | "", maxLength, &ok, &tooLong);
  if (tooLong) {
    valid = false;
    return "";
  }
  if (!ok) {
    // Deobfuscation failed — fall back to legacy plaintext password.
    const char* legacyPassword = doc["password"] | "";
    const size_t legacyLength = strlen(legacyPassword);
    if (legacyLength > maxLength) {
      valid = false;
      return "";
    }
    pass.assign(legacyPassword, legacyLength);
    if (!pass.empty()) needsResave = true;
  }
  // A successfully decoded empty string is a legitimate value; preserve as-is.
  return pass;
}
