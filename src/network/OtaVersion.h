#pragma once

#include <cstdio>
#include <cstring>

namespace ota_version {

// Returns true when `candidate` is strictly newer than `current` under SemVer
// precedence for major.minor.patch and pre-release vs stable (a.b.c-d < a.b.c).
// Build metadata (`+...`, e.g. `2.1.0+slim`) does not affect precedence.
inline bool isNewerThan(const char* candidate, const char* current) {
  if (!candidate || !current || std::strcmp(candidate, current) == 0) return false;

  int candMajor = 0, candMinor = 0, candPatch = 0, candEnd = 0;
  int curMajor = 0, curMinor = 0, curPatch = 0, curEnd = 0;
  if (std::sscanf(candidate, "%d.%d.%d%n", &candMajor, &candMinor, &candPatch, &candEnd) != 3) return false;
  if (std::sscanf(current, "%d.%d.%d%n", &curMajor, &curMinor, &curPatch, &curEnd) != 3) return false;

  if (candMajor != curMajor) return candMajor > curMajor;
  if (candMinor != curMinor) return candMinor > curMinor;
  if (candPatch != curPatch) return candPatch > curPatch;

  const auto hasPrerelease = [](const char* suffix) {
    return suffix[0] == '-' && suffix[1] != '\0' && suffix[1] != '+';
  };
  return hasPrerelease(current + curEnd) && !hasPrerelease(candidate + candEnd);
}

}  // namespace ota_version
