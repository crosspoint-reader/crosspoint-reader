#pragma once

#include <Utf8.h>

#include <cstddef>
#include <cstdint>
#include <string_view>

#include "htmlEntities.h"

namespace VisibleTextUtils {

inline bool equalsTag(const std::string_view name, const std::string_view tag) {
  if (name.size() != tag.size()) return false;
  for (std::size_t i = 0; i < name.size(); i++) {
    const char c = name[i] >= 'A' && name[i] <= 'Z' ? static_cast<char>(name[i] + ('a' - 'A')) : name[i];
    if (c != tag[i]) return false;
  }
  return true;
}

inline bool isNonVisibleElement(const std::string_view name) {
  return equalsTag(name, "head") || equalsTag(name, "style") || equalsTag(name, "script") || equalsTag(name, "title") ||
         equalsTag(name, "rp");
}

// Which text counts toward a visible-text offset. Page starts are recorded with this rule,
// so every scanner that maps an offset to or from a page must apply it to the raw expat names.
class Scope {
 public:
  void enterElement(const std::string_view name) {
    if (equalsTag(name, "body")) insideBody = true;
    if (insideBody && (hiddenDepth > 0 || isNonVisibleElement(name))) hiddenDepth++;
  }

  void leaveElement(const std::string_view name) {
    if (hiddenDepth > 0) hiddenDepth--;
    if (equalsTag(name, "body")) insideBody = false;
  }

  bool inBody() const { return insideBody; }
  bool counts() const { return insideBody && hiddenDepth == 0; }

 private:
  bool insideBody = false;
  uint16_t hiddenDepth = 0;
};

inline uint32_t countCodepoints(const char* text, const int len) {
  const auto* ptr = reinterpret_cast<const unsigned char*>(text);
  const auto* const end = ptr + len;
  uint32_t count = 0;
  while (ptr < end) {
    utf8NextCodepoint(&ptr);
    count++;
  }
  return count;
}

// Text for markup expat passes to its default handler: an undeclared entity becomes its value,
// or stays literal when unknown. Other markup has no text.
inline std::string_view entityText(const char* markup, const int len) {
  if (len < 3 || markup[0] != '&' || markup[len - 1] != ';') return {};
  const char* value = lookupHtmlEntity(markup, static_cast<size_t>(len));
  return value ? std::string_view(value) : std::string_view(markup, static_cast<size_t>(len));
}

}  // namespace VisibleTextUtils
