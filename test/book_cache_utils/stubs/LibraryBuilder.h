#pragma once
#include <string_view>

namespace library {
inline bool dirty = false;
inline bool isLibraryBookFile(const std::string_view path) { return path.ends_with(".epub") || path.ends_with(".xtc"); }
inline bool markLibraryIndexDirty() { return dirty = true; }
}  // namespace library
