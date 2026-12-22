#pragma once
#include <string_view>
namespace library {
bool isLibraryBookFile(std::string_view path);
bool markLibraryIndexDirty();
}  // namespace library
