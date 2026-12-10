#pragma once

#include <functional>
#include <map>
#include <string>

#include "HalStorage.h"

struct FakeMetadata {
  std::string title = "Title";
  std::string author = "Author";
  bool success = true;
};

inline std::map<std::string, FakeMetadata> bookMetadata;

class Epub {
  std::string path;

 public:
  static std::string makeCachePath(const std::string& path, const std::string& cacheDir,
                                   const std::string& identitySourcePath) {
    auto file = Storage.open(identitySourcePath.c_str());
    return cacheDir + "/epub_" + std::to_string(std::hash<std::string>{}(path)) + "_" +
           std::to_string(file.fileSize64()) + "_" + std::to_string(file.modificationTime());
  }

  Epub(const std::string& path, const char*) : path(path) {}

  bool loadMetadata(std::string& title, std::string& author) {
    ++fake::parses;
    const auto& metadata = bookMetadata[path];
    if (!metadata.success) return false;
    title = metadata.title;
    author = metadata.author;
    return true;
  }
};
