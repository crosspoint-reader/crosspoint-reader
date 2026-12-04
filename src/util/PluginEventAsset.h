#pragma once

#include <cstddef>
#include <string>

namespace plugineventasset {

// Response cap for download handlers: generous for images (a 4-bit 800x480
// BMP is ~192KB), still bounded.
constexpr size_t MAX_EVENT_DOWNLOAD = 1024 * 1024;

// True for dimensions the sleep-screen decoder accepts: 1..2048 by 1..3072.
bool validSize(int width, int height);

// True for a complete BMP in the checked profile with exactly these dimensions.
bool validBmp(const std::string& path, int width, int height);

// Resolve a leftover .bak: keep an existing dest, otherwise restore it; false if that fails.
bool recover(const std::string& dest);

// Replaces dest with a checked .part file; false leaves the old bytes at dest
// or at dest.bak for recovery on the next drain.
bool commit(const std::string& dest, int width, int height, int status);

}  // namespace plugineventasset
