#pragma once

#include <cstdio>
#include <string>

// File-backed stand-in for the SD card HAL: just enough for the FB2 converter.
class HalFile {
 public:
  FILE* f = nullptr;
  int read(void* buf, size_t n) { return f ? static_cast<int>(fread(buf, 1, n, f)) : -1; }
  size_t write(const uint8_t* buf, size_t n) { return f ? fwrite(buf, 1, n, f) : 0; }
  bool seek(size_t pos) { return f && fseek(f, static_cast<long>(pos), SEEK_SET) == 0; }
  size_t size() {
    const long here = ftell(f);
    fseek(f, 0, SEEK_END);
    const long end = ftell(f);
    fseek(f, here, SEEK_SET);
    return static_cast<size_t>(end);
  }
  void close() {
    if (f) fclose(f);
    f = nullptr;
  }
};

struct StorageStub {
  bool openFileForRead(const char*, const std::string& path, HalFile& file) {
    file.f = fopen(path.c_str(), "rb");
    return file.f != nullptr;
  }
  bool openFileForWrite(const char*, const std::string& path, HalFile& file) {
    file.f = fopen(path.c_str(), "wb");
    return file.f != nullptr;
  }
  bool exists(const char* path) {
    FILE* f = fopen(path, "rb");
    if (!f) return false;
    fclose(f);
    return true;
  }
  bool remove(const char* path) { return ::remove(path) == 0; }
};

inline StorageStub Storage;
