#pragma once

#include <string_view>

namespace FsHelpers {

inline constexpr const char* HIDDEN_ITEMS[] = {"System Volume Information", "XTCache"};

// True for the exact name of a system folder that listings and the Library skip.
inline bool isHiddenItem(const std::string_view name) {
  for (const std::string_view item : HIDDEN_ITEMS) {
    if (name == item) return true;
  }
  return false;
}

}  // namespace FsHelpers
