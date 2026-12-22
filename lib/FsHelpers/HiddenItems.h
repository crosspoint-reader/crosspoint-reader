#pragma once

#include <algorithm>
#include <iterator>
#include <string_view>

namespace FsHelpers {

inline constexpr const char* HIDDEN_ITEMS[] = {"System Volume Information", "XTCache"};

// True for the exact name of a system folder that listings and the Library skip.
inline bool isHiddenItem(const std::string_view name) {
  return std::any_of(std::begin(HIDDEN_ITEMS), std::end(HIDDEN_ITEMS),
                     [name](const std::string_view item) { return name == item; });
}

}  // namespace FsHelpers
