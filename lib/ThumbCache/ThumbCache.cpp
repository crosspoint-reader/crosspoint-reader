#include "ThumbCache.h"

#include <HalStorage.h>
#include <Logging.h>

namespace ThumbCache {

std::string thumbBmpPath(const std::string& cachePath, const int height) {
  return cachePath + "/thumb_" + std::to_string(height) + ".bmp";
}

std::string noCoverMarkerPath(const std::string& cachePath) { return cachePath + "/.nocover"; }

bool validateOrRemoveThumbBmp(const std::string& thumbPath) {
  if (thumbPath.empty()) return false;
  HalFile f = Storage.open(thumbPath.c_str(), O_RDONLY);
  if (!f) return false;
  const size_t sz = f.size();
  f.close();
  if (sz >= MIN_VALID_BMP_SIZE) return true;
  Storage.remove(thumbPath.c_str());
  return false;
}

bool hasNoCoverMarker(const std::string& cachePath) {
  if (cachePath.empty()) return false;
  return Storage.exists(noCoverMarkerPath(cachePath).c_str());
}

bool writeNoCoverMarker(const std::string& cachePath) {
  if (cachePath.empty()) return false;
  Storage.mkdir(cachePath.c_str());
  HalFile marker = Storage.open(noCoverMarkerPath(cachePath).c_str(), O_WRONLY | O_CREAT);
  if (!marker) {
    LOG_ERR("THM", "Could not cache missing cover marker");
    return false;
  }
  return true;
}

void removeNoCoverMarker(const std::string& cachePath) {
  if (cachePath.empty()) return;
  const std::string markerPath = noCoverMarkerPath(cachePath);
  if (Storage.exists(markerPath.c_str())) {
    Storage.remove(markerPath.c_str());
  }
}

}  // namespace ThumbCache
