#pragma once

#include <cstring>

namespace ota_version {

namespace detail {

// Largest value a major/minor/patch field may hold. Releases use small numbers,
// and the limit keeps the digit loop below from overflowing `unsigned`.
constexpr unsigned MAX_VERSION_FIELD = 999999u;

// Reads one decimal version field at `p`, leaving `p` after its digits. Rejects
// an empty field and anything above MAX_VERSION_FIELD.
inline bool readVersionField(const char*& p, unsigned& out) {
  if (*p < '0' || *p > '9') return false;
  unsigned value = 0;
  do {
    value = value * 10 + static_cast<unsigned>(*p - '0');
    if (value > MAX_VERSION_FIELD) return false;
    ++p;
  } while (*p >= '0' && *p <= '9');
  out = value;
  return true;
}

// Reads a leading "major.minor.patch" from `text`, with no sign, whitespace or
// empty field allowed, and points `suffix` at the first character after it.
inline bool readVersionTriple(const char* text, unsigned (&parts)[3], const char*& suffix) {
  const char* p = text;
  for (unsigned i = 0; i < 3; ++i) {
    if (i > 0) {
      if (*p != '.') return false;
      ++p;
    }
    if (!readVersionField(p, parts[i])) return false;
  }
  suffix = p;
  return true;
}

}  // namespace detail

// Returns true when `candidate` is strictly newer than `current` under SemVer
// precedence for major.minor.patch and pre-release vs stable (a.b.c-d < a.b.c).
// Build metadata (`+...`, e.g. `2.1.0+slim`) does not affect precedence.
inline bool isNewerThan(const char* candidate, const char* current) {
  if (!candidate || !current || std::strcmp(candidate, current) == 0) return false;

  unsigned cand[3] = {0, 0, 0};
  unsigned cur[3] = {0, 0, 0};
  const char* candSuffix = nullptr;
  const char* curSuffix = nullptr;
  if (!detail::readVersionTriple(candidate, cand, candSuffix)) return false;
  if (!detail::readVersionTriple(current, cur, curSuffix)) return false;

  for (unsigned i = 0; i < 3; ++i) {
    if (cand[i] != cur[i]) return cand[i] > cur[i];
  }

  const auto hasPrerelease = [](const char* suffix) {
    return suffix[0] == '-' && suffix[1] != '\0' && suffix[1] != '+';
  };
  return hasPrerelease(curSuffix) && !hasPrerelease(candSuffix);
}

}  // namespace ota_version
