#pragma once

#include <map>
#include <optional>
#include <string>

#include "HalStorage.h"

struct FakeMetadata {
  std::string title = "Title";
  std::string author = "Author";
  bool success = true;
  std::string series;
  std::optional<float> seriesIndex;
  // Simulates a book.bin hit: title/author from cache, series still unknown.
  bool cachedOnly = false;
  bool syncMetadataSuccess = true;
};

inline std::map<std::string, FakeMetadata> bookMetadata;

class Epub {
  std::string path;

 public:
  struct SyncMetadata {
    std::string isbn;
    std::string asin;
    std::string series;
    std::optional<float> seriesIndex;
    bool seriesKnown = false;
  };

  Epub(const std::string& path, const char*) : path(path) {}

  bool loadMetadata(std::string& title, std::string& author, SyncMetadata* sync = nullptr) {
    ++fake::parses;
    if (sync != nullptr) *sync = {};
    const auto& metadata = bookMetadata[path];
    if (!metadata.success) return false;
    title = metadata.title;
    author = metadata.author;
    if (sync != nullptr && !metadata.cachedOnly) {
      sync->series = metadata.series;
      sync->seriesIndex = metadata.seriesIndex;
      sync->seriesKnown = true;
    }
    return true;
  }

  bool loadSyncMetadata(SyncMetadata& sync) {
    ++fake::syncParses;
    const auto& metadata = bookMetadata[path];
    if (!metadata.syncMetadataSuccess) return false;
    sync.series = metadata.series;
    sync.seriesIndex = metadata.seriesIndex;
    sync.seriesKnown = true;
    return true;
  }
};
