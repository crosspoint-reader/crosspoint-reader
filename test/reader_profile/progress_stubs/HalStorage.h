#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>

struct HalFile {
  std::string* data = nullptr;
  explicit operator bool() const { return data != nullptr; }
  size_t size() const { return data->size(); }
  int read(void* out, size_t length) const {
    const auto count = std::min(length, size());
    std::memcpy(out, data->data(), count);
    return static_cast<int>(count);
  }
  size_t write(const uint8_t* bytes, size_t length) {
    data->assign(reinterpret_cast<const char*>(bytes), length);
    return length;
  }
  bool close() { return true; }
};

struct FakeStorage {
  std::optional<std::string> file;
  std::optional<std::string> backup;
  std::string temporary;
  bool cardFails = false;

  HalFile open(const char* path) {
    if (cardFails) return {};
    auto& contents = std::strcmp(path, "/cache/progress.bin.bak") == 0 ? backup : file;
    return {contents ? &*contents : nullptr};
  }
  bool exists(const char* path) { return static_cast<bool>(open(path)); }
  bool openFileForWrite(const char*, const std::string&, HalFile& out) {
    out.data = &temporary;
    return !cardFails;
  }
  bool replaceFile(const char*, const char*) {
    file = temporary;
    backup.reset();
    return true;
  }
};
inline FakeStorage Storage;
