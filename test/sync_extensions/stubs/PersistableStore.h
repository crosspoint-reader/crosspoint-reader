#pragma once
#include <ArduinoJson.h>
#include <HalStorage.h>

#include <string>

struct PersistableStoreBase {
  static bool hasSavedFile(const char* path) {
    return Storage.exists(path) || Storage.exists((std::string(path) + ".bak").c_str());
  }
  static bool writeDocToFile(const char* path, const JsonDocument& doc) {
    std::string json;
    serializeJson(doc, json);
    return !doc.overflowed() && Storage.writeFile(path, json);
  }
  static bool readDocFromFile(const char* path, JsonDocument& doc) {
    const std::string backup = std::string(path) + ".bak";
    const auto found = fake::files.find(Storage.exists(backup.c_str()) ? backup : path);
    if (found == fake::files.end()) return false;
    return !deserializeJson(doc, std::string(found->second->bytes.begin(), found->second->bytes.end()));
  }
};
