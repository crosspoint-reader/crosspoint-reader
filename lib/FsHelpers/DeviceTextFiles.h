#pragma once

#include <string_view>

namespace FsHelpers {
// A .txt file the device writes for itself rather than a book: the crash and reset logs (HalSystem), or the
// clippings export (ClippingsManager). Home and the Library leave these out; the file browser
// still lists and opens them. Takes a path or a bare file name.
// Any letter case: FAT names are case-insensitive, and a copy can turn the name to capitals.
inline bool isDeviceTextFile(const std::string_view path) {
  const size_t slash = path.rfind('/');
  const std::string_view name = path.substr(slash == std::string_view::npos ? 0 : slash + 1);
  const auto equalsIgnoringCase = [name](const std::string_view lower) {
    if (name.size() != lower.size()) return false;
    for (size_t i = 0; i < name.size(); i++) {
      const char c = name[i] >= 'A' && name[i] <= 'Z' ? static_cast<char>(name[i] + ('a' - 'A')) : name[i];
      if (c != lower[i]) return false;
    }
    return true;
  };
  return equalsIgnoringCase("crash_report.txt") || equalsIgnoringCase("reset_report.txt") ||
         equalsIgnoringCase("my clippings.txt");
}
}  // namespace FsHelpers
