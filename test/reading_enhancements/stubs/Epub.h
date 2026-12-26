#pragma once

#include <Print.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

class Epub {
 public:
  struct SpineItem {
    std::string href;
  };
  struct TocItem {
    std::string title;
  };

  explicit Epub(std::vector<std::string> spineContents, std::vector<std::string> titles = {})
      : spineContents(std::move(spineContents)), titles(std::move(titles)) {}

  int getSpineItemsCount() const { return static_cast<int>(spineContents.size()); }

  SpineItem getSpineItem(const int spineIndex) const {
    if (spineIndex < 0 || spineIndex >= getSpineItemsCount()) {
      return {};
    }
    return {"chapter" + std::to_string(spineIndex) + ".xhtml"};
  }

  int getTocIndexForSpineIndex(const int spineIndex) const {
    if (spineIndex < 0 || spineIndex >= static_cast<int>(titles.size()) || titles[spineIndex].empty()) {
      return -1;
    }
    return spineIndex;
  }

  TocItem getTocItem(const int tocIndex) const {
    if (tocIndex < 0 || tocIndex >= static_cast<int>(titles.size())) {
      return {};
    }
    return {titles[tocIndex]};
  }

  bool readItemContentsToStream(const std::string& itemHref, Print& out, const size_t chunkSize,
                                const bool allowEarlyStop = false) const {
    for (int spineIndex = 0; spineIndex < getSpineItemsCount(); ++spineIndex) {
      if (itemHref != getSpineItem(spineIndex).href) {
        continue;
      }

      const auto& contents = spineContents[spineIndex];
      size_t offset = 0;
      while (offset < contents.size()) {
        const size_t size = std::min(chunkSize, contents.size() - offset);
        const size_t written = out.write(reinterpret_cast<const uint8_t*>(contents.data() + offset), size);
        if (written < size) {
          return allowEarlyStop;
        }
        offset += size;
      }
      return true;
    }
    return false;
  }

 private:
  std::vector<std::string> spineContents;
  std::vector<std::string> titles;
};
