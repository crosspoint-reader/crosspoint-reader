#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

struct XtcStorageIoStats {
  size_t openCalls = 0;
  size_t readCalls = 0;
  size_t seekCalls = 0;
  size_t bytesRead = 0;
};

inline XtcStorageIoStats& storageIoStats() {
  static XtcStorageIoStats stats;
  return stats;
}

// In-memory read-only file with the subset of HalFile that XtcParser uses.
class HalFile {
  friend class HalStorage;

 public:
  uint64_t fileSize64() const { return data ? data->size() : 0; }
  size_t position() const { return pos; }
  bool seek(uint64_t offset) { return seek64(offset); }
  bool seek64(uint64_t offset) {
    ++storageIoStats().seekCalls;
    if (!data || offset > data->size()) return false;
    pos = static_cast<size_t>(offset);
    return true;
  }
  size_t read(void* dst, size_t len) {
    ++storageIoStats().readCalls;
    if (!data) return 0;
    const size_t remaining = data->size() - pos;
    const size_t count = len < remaining ? len : remaining;
    if (count > 0) std::memcpy(dst, data->data() + pos, count);
    pos += count;
    storageIoStats().bytesRead += count;
    return count;
  }
  bool close() {
    data = nullptr;
    pos = 0;
    return true;
  }
  bool isOpen() const { return data != nullptr; }

 private:
  const std::vector<uint8_t>* data = nullptr;
  size_t pos = 0;
};

class HalStorage {
 public:
  static HalStorage& getInstance() {
    static HalStorage instance;
    return instance;
  }

  bool openFileForRead(const char*, const std::string& path, HalFile& file) {
    ++storageIoStats().openCalls;
    if (path != filePath) return false;
    file.data = &fileData;
    file.pos = 0;
    return true;
  }

  void setFile(const std::string& path, std::vector<uint8_t> bytes) {
    filePath = path;
    fileData = std::move(bytes);
  }

 private:
  std::string filePath;
  std::vector<uint8_t> fileData;
};

#define Storage HalStorage::getInstance()
