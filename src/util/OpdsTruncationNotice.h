#pragma once

#include <cstddef>
#include <cstdio>

struct OpdsTruncationNotice {
  bool truncated = false;
  size_t shown = 0;
  size_t total = 0;

  void clear() { *this = {}; }

  const char* text(char* buffer, size_t capacity, const char* countFormat, const char* generic) const {
    if (!truncated) return nullptr;
    if (shown != 0 && total > shown) {
      const int length = snprintf(buffer, capacity, countFormat, static_cast<unsigned>(shown),
                                  static_cast<unsigned>(total));
      if (length >= 0 && static_cast<size_t>(length) < capacity) return buffer;
    }
    return generic;
  }
};
