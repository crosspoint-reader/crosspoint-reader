#pragma once

enum class StrId {
  STR_SECTION_PREFIX,
};

using enum StrId;

inline const char* tr(const StrId id) {
  if (id == STR_SECTION_PREFIX) {
    return "Section ";
  }
  return "";
}
