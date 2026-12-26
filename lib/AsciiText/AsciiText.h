#pragma once

#include <charconv>
#include <string_view>
#include <system_error>

// ASCII whitespace as defined by WHATWG (space, tab, LF, CR, FF), which is
// also the CSS whitespace set.
constexpr bool isAsciiWhitespace(const char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }

// Returned view aliases s; it is not null-terminated unless s ends at a terminator.
constexpr std::string_view trimAsciiWhitespace(std::string_view s) {
  while (!s.empty() && isAsciiWhitespace(s.front())) s.remove_prefix(1);
  while (!s.empty() && isAsciiWhitespace(s.back())) s.remove_suffix(1);
  return s;
}

// Parse the entirety of s as a number into `out`. Accepts an optional leading
// '+' (which std::from_chars rejects by spec) so callers can pass signed
// numbers without manual trimming. Returns false on empty input, a non-numeric
// suffix, or any from_chars error. Prefer this over strtof/strtod/sscanf: it
// keeps newlib's format interpreter and float converter out of the firmware.
template <typename T>
bool tryParseNumber(std::string_view s, T& out) {
  const char* begin = s.data();
  const char* end = s.data() + s.size();
  if (begin < end && *begin == '+') ++begin;
  const auto r = std::from_chars(begin, end, out);
  return r.ec == std::errc{} && r.ptr == end;
}
