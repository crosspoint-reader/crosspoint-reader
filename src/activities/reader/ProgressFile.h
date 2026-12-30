#pragma once

#include <HalStorage.h>
#include <Logging.h>

#include <cstddef>
#include <cstdint>
#include <string>

namespace ProgressFile {

inline std::string positionPath(const std::string& cachePath) {
  std::string path;
  path.reserve(cachePath.size() + sizeof("/progress.bin.bak") - 1);
  path.append(cachePath).append("/progress.bin");
  return path;
}

// After a failed lookup the card can recover before the first page is saved.
inline bool hasSavedPosition(const std::string& cachePath) {
  auto path = positionPath(cachePath);
  if (Storage.exists(path.c_str())) return true;
  path.append(".bak");
  return Storage.exists(path.c_str());
}

// A missing position starts a new book. A read error must not trigger a page-one save.
inline int read(const std::string& cachePath, uint8_t* data, size_t capacity) {
  auto path = positionPath(cachePath);
  auto file = Storage.open(path.c_str());
  if (!file) {
    if (Storage.exists(path.c_str())) return -1;
    path.append(".bak");
    file = Storage.open(path.c_str());
    if (!file) return Storage.exists(path.c_str()) ? -1 : 0;
  }
  const size_t size = file.size();
  if (size > capacity || (size != 4 && size != 6 && size != 10)) return -1;
  if (file.read(data, size) != static_cast<int>(size)) return -1;
  return static_cast<int>(size);
}

// replaceFile keeps the previous complete position in .bak until publication finishes.
inline bool writeAtomic(const std::string& cachePath, const uint8_t* data, size_t len) {
  const std::string finalPath = cachePath + "/progress.bin";
  const std::string tmpPath = cachePath + "/progress.bin.tmp";
  HalFile file;
  if (!Storage.openFileForWrite("PRG", tmpPath, file) || file.write(data, len) != len || !file.close() ||
      !Storage.replaceFile(tmpPath.c_str(), finalPath.c_str())) {
    LOG_ERR("PRG", "Could not save reading position: %s", finalPath.c_str());
    return false;
  }
  return true;
}

}  // namespace ProgressFile
