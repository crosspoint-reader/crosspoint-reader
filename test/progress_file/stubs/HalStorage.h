#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <vector>

struct HalFile {
  std::vector<uint8_t>* bytes = nullptr;
  bool closeResult = true;
  bool shortWrite = false;
  size_t position = 0;
  size_t write(const uint8_t* data, size_t size) {
    const size_t count = shortWrite && size > 0 ? size - 1 : size;
    bytes->assign(data, data + count);
    return count;
  }
  void flush() {}
  bool close() { return closeResult; }
  int read(void* out, size_t size) {
    const size_t count = std::min(size, bytes->size() - position);
    std::memcpy(out, bytes->data() + position, count);
    position += count;
    return static_cast<int>(count);
  }
};

struct FakeStorage {
  std::map<std::string, std::vector<uint8_t>> files;
  bool failFinalRename = false;
  bool failClose = false;
  bool failOpenWrite = false;
  bool shortWrite = false;
  bool failBackupRename = false;
  bool failRestore = false;
  bool failBackupRemove = false;
  bool failBackupOpen = false;

  bool openFileForWrite(const char*, const std::string& path, HalFile& file) {
    if (failOpenWrite) return false;
    file.bytes = &files[path];
    file.closeResult = !failClose;
    file.shortWrite = shortWrite;
    file.bytes->clear();
    return true;
  }
  bool openFileForRead(const char*, const std::string& path, HalFile& file) {
    if (failBackupOpen && path.ends_with(".bak")) return false;
    const auto it = files.find(path);
    if (it == files.end()) return false;
    file.bytes = &it->second;
    file.position = 0;
    return true;
  }
  bool exists(const char* path) { return files.count(path) != 0; }
  bool remove(const char* path) {
    if (failBackupRemove && std::string(path).ends_with(".bak")) return false;
    return files.erase(path) != 0;
  }
  bool rename(const char* from, const char* to) {
    if (failFinalRename && std::string(from).ends_with(".tmp")) return false;
    if (failBackupRename && std::string(to).ends_with(".bak")) return false;
    if (failRestore && std::string(from).ends_with(".bak")) return false;
    const auto it = files.find(from);
    if (it == files.end() || files.count(to)) return false;
    files[to] = it->second;
    files.erase(it);
    return true;
  }
  // Models the pinned SDK's backup-then-replace and restore-on-failure contract.
  bool replaceFile(const char* tmp, const char* path) {
    const std::string backup = std::string(path) + ".bak";
    if (files.count(backup)) {
      if (files.count(path) && !remove(path)) return false;
      if (!rename(backup.c_str(), path)) return false;
    }
    const bool previous = files.count(path) != 0;
    if (previous && !rename(path, backup.c_str())) return false;
    if (!rename(tmp, path)) {
      if (previous) rename(backup.c_str(), path);
      return false;
    }
    if (previous && !remove(backup.c_str())) {
      if (files.count(path)) remove(path);
      rename(backup.c_str(), path);
      return false;
    }
    return true;
  }
};

inline FakeStorage storage;
#define Storage storage
