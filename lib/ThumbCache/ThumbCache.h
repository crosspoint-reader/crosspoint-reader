#pragma once

#include <cstddef>
#include <string>

namespace ThumbCache {

constexpr size_t MIN_VALID_BMP_SIZE = 54;

std::string thumbBmpPath(const std::string& cachePath, int height);
std::string noCoverMarkerPath(const std::string& cachePath);

// Quietly checks whether `thumbPath` is a valid (>= 54-byte) BMP file.
// Removes legacy 0-byte sentinels or truncated files so they never persist.
bool validateOrRemoveThumbBmp(const std::string& thumbPath);

bool hasNoCoverMarker(const std::string& cachePath);
bool writeNoCoverMarker(const std::string& cachePath);
void removeNoCoverMarker(const std::string& cachePath);

}  // namespace ThumbCache
