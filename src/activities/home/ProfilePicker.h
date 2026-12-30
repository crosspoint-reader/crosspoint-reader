#pragma once

#include <algorithm>
#include <cstdint>

namespace profile_picker {
// Every page starts with the active reader, followed by up to SIZE other readers.
struct Page {
  static constexpr uint32_t SIZE = 4;
  static constexpr uint32_t ACTIVE_ROW = 0;
  uint32_t first;
  uint32_t active;
  uint32_t total;
  uint32_t others[SIZE]{};

  bool load(uint32_t limit, bool (*contains)(uint32_t), void (*service)() = nullptr) {
    if (first >= total) return false;
    uint32_t seen = 0;
    for (uint32_t id = 0; id < limit && seen < first + visible() - 1; ++id) {
      if (service && id && id % 8 == 0) service();
      if (id == active || !contains(id)) continue;
      if (seen >= first) others[seen - first] = id;
      ++seen;
    }
    return seen == first + visible() - 1;
  }

  uint32_t visible() const { return 1 + std::min(SIZE, total - 1 - first); }
  bool hasNext() const { return first + visible() < total; }
  int addRow() const { return static_cast<int>(visible()); }
  int previousRow() const { return first == 0 ? -1 : addRow() + 1; }
  int nextRow() const { return hasNext() ? addRow() + 1 + (first > 0) : -1; }
  uint32_t idAt(uint32_t row) const {
    if (row == ACTIVE_ROW) return active;
    return others[row - 1];
  }
};
}  // namespace profile_picker
