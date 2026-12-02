#pragma once

#include <string>
#include <string_view>

namespace FsHelpers {
inline std::string getFileNameWithoutExtension(std::string_view path) {
  const auto slash = path.find_last_of('/');
  const auto name = slash == std::string_view::npos ? path : path.substr(slash + 1);
  const auto dot = name.find_last_of('.');
  return std::string(dot == std::string_view::npos ? name : name.substr(0, dot));
}
}  // namespace FsHelpers
