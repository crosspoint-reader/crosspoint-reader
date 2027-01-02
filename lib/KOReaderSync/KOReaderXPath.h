#pragma once

#include <string>

// CREngine DOM 20260812 adds [1] to each unique body in an EPUB XPointer.
inline void normalizeEpubBodies(std::string& xpath) {
  if (xpath.starts_with("/body[1]/DocFragment[")) xpath.erase(5, 3);
  if (!xpath.starts_with("/body/DocFragment[")) return;
  const auto end = xpath.find(']');
  if (end != std::string::npos && xpath.compare(end + 1, 8, "/body[1]") == 0) xpath.erase(end + 6, 3);
}
