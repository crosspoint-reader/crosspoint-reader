#pragma once
#include <cstdlib>
#include <string>

namespace base64 {
inline std::string encode(const char*) { std::abort(); }
}  // namespace base64
