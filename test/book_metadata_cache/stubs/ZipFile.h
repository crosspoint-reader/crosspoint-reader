#pragma once

#include <PathIndexEntry.h>

#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <string>

// Inflated sizes of the archive's entries, by path. The batch lookup finds nothing, so every size
// is looked up by path.
inline std::map<std::string, uint32_t> zipEntrySizes;

class ZipFile {
 public:
  explicit ZipFile(const std::string&) {}
  bool open() { return true; }
  bool close() { return true; }
  int fillUncompressedSizes(std::deque<PathIndexEntry>&, std::deque<uint32_t>&) { return 0; }

  bool getInflatedFileSize(const char* path, size_t* size) const {
    const auto it = zipEntrySizes.find(path);
    if (it == zipEntrySizes.end()) return false;
    *size = it->second;
    return true;
  }
};
