#pragma once

#include <cstdint>
#include <string_view>

#include "Fnv1a.h"

// Entry of a sorted index that finds a path by hash without storing the path.
struct PathIndexEntry {
  uint64_t hash;
  uint16_t len;    // tells apart paths whose hashes collide
  uint16_t index;  // caller's item, not part of the order

  static PathIndexEntry of(const std::string_view path, const uint16_t index = 0) {
    return {fnv1a::hash64(path.data(), path.size()), static_cast<uint16_t>(path.size()), index};
  }

  bool operator<(const PathIndexEntry& other) const {
    return hash < other.hash || (hash == other.hash && len < other.len);
  }
};
