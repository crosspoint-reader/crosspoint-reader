#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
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
  size_t size() const { return data ? data->size() : 0; }
  bool seek(size_t offset) {
    if (!open || !data || offset > data->size()) return false;
    position = offset;
    return true;
  }
  int read(void* dst, size_t len) {
    if (!open || !data || position >= data->size()) return 0;
    if (failAtOffset != npos && position >= failAtOffset) return 0;
    const size_t remaining = data->size() - position;
    const size_t count = len < remaining ? len : remaining;
    std::memcpy(dst, data->data() + position, count);
    position += count;
    return static_cast<int>(count);
  }

 private:
  static constexpr size_t npos = std::numeric_limits<size_t>::max();
  bool open = false;
  const std::vector<uint8_t>* data = nullptr;
  size_t position = 0;
  size_t failAtOffset = npos;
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
      ++openCount;
      file.open = true;
      file.data = &fileData;
      if (failOpenNumber == openCount) file.failAtOffset = failAtOffset;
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
    openCount = 0;
    failOpenNumber = 0;
    failAtOffset = 0;
  }

  void setReadFailure(const int openNumber, const size_t offset) {
    failOpenNumber = openNumber;
    failAtOffset = offset;
  }

 private:
  std::string filePath;
  std::vector<uint8_t> fileData;
  bool present = false;
  int openCount = 0;
  int failOpenNumber = 0;
  size_t failAtOffset = 0;
};

#define Storage HalStorage::getInstance()
