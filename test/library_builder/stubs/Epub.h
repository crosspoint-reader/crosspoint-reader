#pragma once

#include <map>
#include <optional>
#include <string>

#include "HalStorage.h"

struct FakeMetadata {
  std::string title = "Title";
  std::string author = "Author";
  bool success = true;
  std::string seriesName;
  std::optional<float> seriesIndex;
  // Title and author answered from book.bin because the package could not be read.
  bool fromCacheOnly = false;
};

inline std::map<std::string, FakeMetadata> bookMetadata;

class Epub {
  std::string path;

 public:
  struct Series {
    std::string name;
    std::optional<float> index;
    bool fromPackage = false;
  };

  Epub(const std::string& path, const char*) : path(path) {}

  bool loadMetadata(std::string& title, std::string& author, Series* series = nullptr) {
    ++fake::parses;
    if (series) *series = Series{};
    const auto& metadata = bookMetadata[path];
    if (!metadata.success) return false;
    title = metadata.title;
    author = metadata.author;
    if (series) {
      series->name = metadata.seriesName;
      series->index = metadata.seriesIndex;
      series->fromPackage = !metadata.fromCacheOnly;
    }
    return true;
  }
};
