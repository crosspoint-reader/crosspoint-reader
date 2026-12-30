#pragma once
#include <string>
#include <string_view>

namespace obfuscation {
// Mark encoded fields without depending on the device MAC.
inline std::string obfuscateToBase64(const std::string& value) { return value.empty() ? "" : "encoded-" + value; }
inline std::string deobfuscateFromBase64(const char* value) {
  return std::string_view(value).starts_with("encoded-") ? value + 8 : "";
}
}  // namespace obfuscation
