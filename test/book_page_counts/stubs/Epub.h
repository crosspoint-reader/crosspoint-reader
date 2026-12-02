#pragma once

#include <HalStorage.h>

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

// A book with the given HTML size for each spine item.
class Epub {
 public:
  Epub(std::string cachePath, const std::vector<size_t>& spineSizes) : cachePath_(std::move(cachePath)) {
    size_t total = 0;
    for (const size_t size : spineSizes) cumulativeSizes_.push_back(total += size);
  }
  const std::string& getCachePath() const { return cachePath_; }
  int getSpineItemsCount() const { return static_cast<int>(cumulativeSizes_.size()); }
  size_t getCumulativeSpineItemSize(const int spine) const { return cumulativeSizes_[spine]; }
  size_t getBookSize() const { return cumulativeSizes_.empty() ? 0 : cumulativeSizes_.back(); }

 private:
  std::string cachePath_;
  std::vector<size_t> cumulativeSizes_;
};
