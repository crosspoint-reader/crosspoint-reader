#include "HotspotPassword.h"

#include <ArduinoJson.h>
#include <HalStorage.h>
#include <Logging.h>
#include <ObfuscationUtils.h>
#include <PersistableStore.h>
#include <esp_random.h>

#include <cstring>

namespace hotspotpassword {

namespace {
// 32 symbols, 5 bits each: 12 characters give 60 bits. No l, o, 0 or 1.
constexpr char ALPHABET[] = "abcdefghijkmnpqrstuvwxyz23456789";
static_assert(sizeof(ALPHABET) - 1 == 32, "5 bits per character");
constexpr size_t CHARS = 12;
constexpr size_t LENGTH = CHARS + CHARS / 4 - 1;  // xxxx-xxxx-xxxx

std::string generate() {
  uint8_t random[CHARS];
  esp_fill_random(random, sizeof(random));
  std::string password;
  password.reserve(LENGTH);
  for (size_t i = 0; i < CHARS; i++) {
    if (i > 0 && i % 4 == 0) password += '-';
    password += ALPHABET[random[i] & 0x1F];
  }
  return password;
}

// Also rejects a value decoded with another device's key, which is garbage.
bool isValid(const std::string& password) {
  if (password.size() != LENGTH) return false;
  for (size_t i = 0; i < LENGTH; i++) {
    const char c = password[i];
    if (i % 5 == 4) {
      if (c != '-') return false;
    } else if (c == '\0' || strchr(ALPHABET, c) == nullptr) {
      return false;
    }
  }
  return true;
}

bool store(const std::string& password) {
  JsonDocument doc;
  doc["password_obf"] = obfuscation::obfuscateToBase64(password);
  return PersistableStoreBase::writeDocToFile(FILE_PATH, doc);
}
}  // namespace

std::string get() {
  JsonDocument doc;
  if (PersistableStoreBase::readDocFromFile(FILE_PATH, doc)) {
    bool ok = false;
    bool tooLong = false;
    std::string stored = obfuscation::deobfuscateFromBase64(doc["password_obf"] | "", LENGTH, &ok, &tooLong);
    if (ok && isValid(stored)) return stored;
    LOG_ERR("HSPW", "Stored hotspot password unreadable, replacing it");
  }
  std::string password = generate();
  if (!store(password)) LOG_ERR("HSPW", "Could not save the hotspot password; it lasts for this session only");
  return password;
}

// Deletes rather than generates: esp_random is only truly random with RF on,
// so the next get() makes the password once the hotspot has started.
bool renew() { return !Storage.exists(FILE_PATH) || Storage.remove(FILE_PATH); }

}  // namespace hotspotpassword
