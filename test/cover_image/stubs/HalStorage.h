#pragma once

#include <Print.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <map>
#include <string>

// In-memory card. Like the SD card, a file exists from the moment it is opened for writing.
namespace fake {
inline std::map<std::string, std::string> files;
inline bool failClose = false;
inline bool failRename = false;
inline size_t writeLimit = SIZE_MAX;
}  // namespace fake

class HalFile : public Print {
  std::string* bytes = nullptr;
  size_t pos = 0;
  bool writing = false;

 public:
  HalFile() = default;
  HalFile(std::string* bytes, bool writing) : bytes(bytes), writing(writing) {}
  explicit operator bool() const { return bytes != nullptr; }
  size_t size() const { return bytes ? bytes->size() : 0; }
  int available() const { return static_cast<int>(size() - pos); }
  int read(void* out, size_t count) {
    count = std::min(count, bytes->size() - pos);
    std::memcpy(out, bytes->data() + pos, count);
    pos += count;
    return static_cast<int>(count);
  }
  size_t write(uint8_t value) override { return write(&value, 1); }
  size_t write(const uint8_t* data, size_t count) override {
    count = std::min(count, fake::writeLimit - std::min(fake::writeLimit, bytes->size()));
    bytes->append(reinterpret_cast<const char*>(data), count);
    return count;
  }
  bool close() {
    const bool failed = writing && fake::failClose;
    bytes = nullptr;
    return !failed;
  }
};

class HalStorage {
 public:
  static HalStorage& getInstance() {
    static HalStorage instance;
    return instance;
  }
  bool exists(const char* path) const { return fake::files.count(path) != 0; }
  bool mkdir(const char*) { return true; }
  bool removeDir(const char*) { return true; }
  bool remove(const char* path) { return fake::files.erase(path) != 0; }
  bool rename(const char* from, const char* to) {
    if (fake::failRename || !exists(from) || exists(to)) return false;
    fake::files[to] = fake::files[from];
    return remove(from);
  }
  bool openFileForRead(const char*, const std::string& path, HalFile& file) {
    const auto found = fake::files.find(path);
    if (found == fake::files.end()) return false;
    file = HalFile(&found->second, false);
    return true;
  }
  bool openFileForWrite(const char*, const std::string& path, HalFile& file) {
    fake::files[path].clear();
    file = HalFile(&fake::files[path], true);
    return true;
  }
};

#define Storage HalStorage::getInstance()

inline uint32_t millis() { return 0; }
