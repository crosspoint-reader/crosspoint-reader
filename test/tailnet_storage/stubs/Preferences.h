#pragma once
#include <cstddef>
#include <map>
#include <string>

extern std::map<std::string, std::map<std::string, size_t>> storage;
extern std::string failClear;
class Preferences {
  std::string ns;

 public:
  bool begin(const char* name, bool = false) {
    ns = name;
    return true;
  }
  size_t getBytesLength(const char* key) { return storage[ns][key]; }
  bool getBool(const char* key, bool fallback = false) {
    auto it = storage[ns].find(key);
    return it == storage[ns].end() ? fallback : it->second != 0;
  }
  size_t putBool(const char* key, bool value) {
    storage[ns][key] = value;
    return 1;
  }
  bool clear() {
    if (failClear == ns) return false;
    storage[ns].clear();
    return true;
  }
};
