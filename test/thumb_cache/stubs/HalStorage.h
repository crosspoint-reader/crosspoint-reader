#pragma once

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>

constexpr int O_RDONLY = 0;
constexpr int O_WRONLY = 1;
constexpr int O_CREAT = 2;

class HalFile {
 public:
  HalFile() = default;
  HalFile(const char* path, const char* mode) { open(path, mode); }
  ~HalFile() { close(); }
  HalFile(HalFile&& other) noexcept : file_(other.file_) { other.file_ = nullptr; }
  HalFile& operator=(HalFile&& other) noexcept {
    if (this != &other) {
      close();
      file_ = other.file_;
      other.file_ = nullptr;
    }
    return *this;
  }
  HalFile(const HalFile&) = delete;
  HalFile& operator=(const HalFile&) = delete;

  bool open(const char* path, const char* mode) {
    close();
    file_ = std::fopen(path, mode);
    return file_ != nullptr;
  }
  bool close() {
    if (!file_) return false;
    const bool ok = std::fclose(file_) == 0;
    file_ = nullptr;
    return ok;
  }
  bool isOpen() const { return file_ != nullptr; }
  operator bool() const { return isOpen(); }
  size_t size() {
    if (!file_) return 0;
    const long pos = std::ftell(file_);
    std::fseek(file_, 0, SEEK_END);
    const long end = std::ftell(file_);
    std::fseek(file_, pos, SEEK_SET);
    return end > 0 ? static_cast<size_t>(end) : 0;
  }

 private:
  std::FILE* file_ = nullptr;
};

class HalStorage {
 public:
  static HalStorage& getInstance() {
    static HalStorage instance;
    return instance;
  }

  HalFile open(const char* path, int oflag = O_RDONLY) {
    const char* mode = (oflag & O_WRONLY) ? "wb" : "rb";
    return HalFile(path, mode);
  }
  bool mkdir(const char* path, bool = true) {
    std::error_code ec;
    std::filesystem::create_directories(path, ec);
    return !ec;
  }
  bool exists(const char* path) const {
    std::error_code ec;
    return std::filesystem::exists(path, ec);
  }
  bool remove(const char* path) {
    std::error_code ec;
    return std::filesystem::remove(path, ec);
  }
  bool removeDir(const char* path) {
    std::error_code ec;
    return std::filesystem::remove_all(path, ec) > 0;
  }
};

#define Storage HalStorage::getInstance()
