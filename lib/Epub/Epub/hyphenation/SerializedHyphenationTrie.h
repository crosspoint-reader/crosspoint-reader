#pragma once

#include <cstddef>
#include <cstdint>

// A serialized Liang hyphenation trie. Input of scripts/share_hyphenation.py, not compiled into the firmware.
struct SerializedHyphenationPatterns {
  size_t rootOffset;
  const std::uint8_t* data;
  size_t size;
};

// One language of generated/shared-patterns.h.
struct SharedHyphenationPatterns {
  std::uint16_t row;
};
