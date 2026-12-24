#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

class HalFile {
  friend class HalStorage;

 public:
  HalFile() = default;
  explicit operator bool() const { return open; }
  bool close() {
    open = false;
    return true;
  }
  bool seek(size_t offset) {
    if (!open || !data || offset > data->size()) return false;
    position = offset;
    return true;
  }
  int read(void* dst, size_t len) {
    if (!open || !data || position >= data->size()) return 0;
    const size_t remaining = data->size() - position;
    const size_t count = len < remaining ? len : remaining;
    std::memcpy(dst, data->data() + position, count);
    position += count;
    return static_cast<int>(count);
  }

 private:
  bool open = false;
  const std::vector<uint8_t>* data = nullptr;
  size_t position = 0;
};

class HalStorage {
 public:
  static HalStorage& getInstance() {
    static HalStorage instance;
    return instance;
  }

  bool exists(const char* path) { return present && filePath == path; }

  HalFile open(const char* path) {
    HalFile file;
    if (present && filePath == path) {
      file.open = true;
      file.data = &fileData;
    }
    return file;
  }

  void setFile(const std::string& path, const std::string& contents) {
    filePath = path;
    fileData.assign(contents.begin(), contents.end());
    present = true;
  }

  void clearFile() {
    filePath.clear();
    fileData.clear();
    present = false;
  }

 private:
  std::string filePath;
  std::vector<uint8_t> fileData;
  bool present = false;
};

#define Storage HalStorage::getInstance()
