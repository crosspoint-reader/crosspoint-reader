#include "PluginEventAsset.h"

#include <Bitmap.h>
#include <HalStorage.h>
#include <Logging.h>
#include <Memory.h>

#include <cstdint>

namespace plugineventasset {
namespace {
uint32_t le32(const uint8_t* bytes) {
  uint32_t value = 0;
  for (unsigned shift = 0; shift < 32; shift += 8) {
    value |= static_cast<uint32_t>(bytes[shift / 8]) << shift;
  }
  return value;
}
uint16_t le16(const uint8_t* bytes) { return static_cast<uint16_t>(bytes[0]) | (static_cast<uint16_t>(bytes[1]) << 8); }

// Unreadable: I/O, OOM, or the decoder rejected a header these checks accepted.
enum class BmpCheck : uint8_t { Valid, Invalid, Unreadable };

BmpCheck checkBmp(const std::string& path, const int width, const int height) {
  if ((width || height) && !validSize(width, height)) return BmpCheck::Invalid;
  HalFile file;
  if (!Storage.openFileForRead("PEVT", path, file)) return BmpCheck::Unreadable;
  const uint64_t size = file.fileSize64();
  if (size < 54 || size > MAX_EVENT_DOWNLOAD) return BmpCheck::Invalid;
  uint8_t header[54];
  if (file.read(header, sizeof(header)) != sizeof(header)) return BmpCheck::Unreadable;
  const uint32_t offset = le32(header + 10);
  const uint32_t dibSize = le32(header + 14);
  const uint32_t rawWidth = le32(header + 18);
  const uint32_t rawHeight = le32(header + 22);
  const uint32_t imageHeight = rawHeight & 0x80000000u ? 0u - rawHeight : rawHeight;
  const uint16_t planes = le16(header + 26);
  const uint16_t bpp = le16(header + 28);
  const uint32_t compression = le32(header + 30);
  uint32_t colors = le32(header + 46);
  // Keep the checked profile to a 40-byte DIB so the palette and pixel offsets checked below are exact.
  if (le16(header) != 0x4d42 || le32(header + 2) != size || dibSize != 40 || rawWidth == 0 || rawWidth > 2048 ||
      rawHeight == 0x80000000u || imageHeight == 0 || imageHeight > 3072 ||
      (width && rawWidth != static_cast<uint32_t>(width)) || (height && imageHeight != static_cast<uint32_t>(height))) {
    return BmpCheck::Invalid;
  }
  // The checked profile is the plain BI_RGB form our renderer writes; other encodings use the generic path.
  if (planes != 1 || compression != 0 || (bpp != 1 && bpp != 2 && bpp != 4 && bpp != 8 && bpp != 24 && bpp != 32)) {
    return BmpCheck::Invalid;
  }
  if (colors == 0 && bpp <= 8) colors = 1u << bpp;
  if (colors > 256 || offset < 54 + colors * 4 || offset > size) return BmpCheck::Invalid;
  const uint64_t rowBytes = (static_cast<uint64_t>(rawWidth) * bpp + 31) / 32 * 4;
  if (rowBytes * imageHeight > size - offset) return BmpCheck::Invalid;

  // Use the sleep-screen decoder; heap allocation keeps its palette off the task stack.
  auto bitmap = makeUniqueNoThrow<Bitmap>(file);
  if (!bitmap) {
    LOG_ERR("PEVT", "OOM checking BMP");
    return BmpCheck::Unreadable;
  }
  // The checks above mirror every content rejection in Bitmap::parseHeaders (keep them in step),
  // so a decoder mismatch here is a read error.
  if (bitmap->parseHeaders() != BmpReaderError::Ok || bitmap->getWidth() != static_cast<int>(rawWidth) ||
      bitmap->getHeight() != static_cast<int>(imageHeight)) {
    return BmpCheck::Unreadable;
  }
  return BmpCheck::Valid;
}
}  // namespace

bool validSize(const int width, const int height) { return width > 0 && width <= 2048 && height > 0 && height <= 3072; }

bool validBmp(const std::string& path, const int width, const int height) {
  return checkBmp(path, width, height) == BmpCheck::Valid;
}

bool recover(const std::string& dest) {
  const std::string bak = dest + ".bak";
  if (!Storage.exists(bak.c_str())) return true;
  if (Storage.exists(dest.c_str())) {
    const BmpCheck current = checkBmp(dest, 0, 0);
    // A valid destination takes precedence over a leftover backup.
    if (current == BmpCheck::Valid) return Storage.remove(bak.c_str());
    // Restore only over a destination outside the checked profile; keep both after a read error.
    if (current == BmpCheck::Unreadable) {
      LOG_ERR("PEVT", "image check failed, backup kept: %s", dest.c_str());
      return false;
    }
    if (!validBmp(bak, 0, 0)) {
      LOG_ERR("PEVT", "unusable image backup: %s", bak.c_str());
      return false;
    }
    if (!Storage.remove(dest.c_str())) return false;
  }
  // With dest missing, .bak is the previous dest: restore it as it was, even
  // when it is not in the checked profile.
  if (!Storage.rename(bak.c_str(), dest.c_str())) {
    LOG_ERR("PEVT", "image recovery failed: %s", dest.c_str());
    return false;
  }
  return true;
}

bool commit(const std::string& dest, const int width, const int height, const int status) {
  if (status != 200) return false;
  const std::string tmp = dest + ".part";
  if (!validBmp(tmp, width, height) || !recover(dest)) return false;
  const std::string bak = dest + ".bak";
  const bool hadDest = Storage.exists(dest.c_str());
  if (hadDest && !Storage.rename(dest.c_str(), bak.c_str())) return false;
  if (!Storage.rename(tmp.c_str(), dest.c_str())) {
    if (hadDest && !Storage.rename(bak.c_str(), dest.c_str())) {
      LOG_ERR("PEVT", "image rollback pending: %s", bak.c_str());
    }
    return false;
  }
  // If cleanup fails, the next drain verifies dest before discarding bak.
  if (hadDest) Storage.remove(bak.c_str());
  return true;
}

}  // namespace plugineventasset
