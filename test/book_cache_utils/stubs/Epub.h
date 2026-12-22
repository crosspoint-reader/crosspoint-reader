#pragma once
#include <HalStorage.h>

#include <functional>
#include <string>

// Same cache keys and path-only migration as lib/Epub/Epub.cpp.
struct Epub {
  static std::string pathOnlyCachePath(const std::string& path, const std::string& cacheDir) {
    return cacheDir + "/epub_" + std::to_string(std::hash<std::string>{}(path));
  }
  static std::string makeCachePath(const std::string& path, const std::string& cacheDir, const std::string& source,
                                   bool* read = nullptr) {
    const HalFile file = Storage.open(source.c_str());
    if (read) *read = static_cast<bool>(file);
    return pathOnlyCachePath(path, cacheDir) + "_" + std::to_string(file.fileSize64()) + "_" +
           std::to_string(file.modificationTime());
  }
  static std::string findCachePath(const std::string& path, const std::string& cacheDir) {
    bool read = false;
    const std::string key = makeCachePath(path, cacheDir, path, &read);
    const std::string pathOnly = pathOnlyCachePath(path, cacheDir);
    if (Storage.exists(key.c_str()) || !Storage.exists(pathOnly.c_str())) return key;
    if (!read) return pathOnly;
    Storage.removeDir((pathOnly + "/sections").c_str());
    return Storage.rename(pathOnly.c_str(), key.c_str()) ? key : pathOnly;
  }
};
