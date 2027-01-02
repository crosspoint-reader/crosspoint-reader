#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <vector>

// Files in memory. Counts what is read, and can fail from a given read on.
namespace testCard {
inline std::map<std::string, std::vector<uint8_t>> files;
inline int opened = 0, reads = 0, readsLeft = -1;
}  // namespace testCard

class HalFile {
 public:
  bool isOpen() const { return data_ != nullptr; }
  uint64_t fileSize64() const { return data_ ? data_->size() : 0; }
  bool seek(size_t position) {
    position_ = position;
    return data_ && position <= data_->size();
  }
  int read(void* out, size_t count) {
    if (!data_ || testCard::readsLeft == 0) return -1;
    if (testCard::readsLeft > 0) --testCard::readsLeft;
    ++testCard::reads;
    count = std::min(count, data_->size() - position_);
    std::memcpy(out, data_->data() + position_, count);
    position_ += count;
    return static_cast<int>(count);
  }
  const std::vector<uint8_t>* data_ = nullptr;

 private:
  size_t position_ = 0;
};

inline struct {
  bool openFileForRead(const char*, const char* path, HalFile& file) {
    const auto found = testCard::files.find(path);
    if (found == testCard::files.end()) return false;
    file.data_ = &found->second;
    file.seek(0);
    ++testCard::opened;
    return true;
  }
} Storage;
