#include "QrUtils.h"

#include <Logging.h>
#include <Memory.h>
#include <qrcode.h>

#include <algorithm>
#include <cstdint>

#include "CrossPointSettings.h"
#include "util/QrEncoding.h"

void QrUtils::drawQrCode(const GfxRenderer& renderer, const Rect& bounds, const std::string_view textPayload) {
  if (bounds.width <= 0 || bounds.height <= 0 || textPayload.empty()) return;

  const size_t len = textPayload.size();
  if (len > QrEncoding::MAX_BYTE_CAPACITY) {
    LOG_ERR("QR", "Payload of %u bytes exceeds %u byte QR capacity", static_cast<unsigned>(len),
            static_cast<unsigned>(QrEncoding::MAX_BYTE_CAPACITY));
    return;
  }

  const uint8_t version = QrEncoding::pickVersion(len);
  const uint16_t bufferSize = qrcode_getBufferSize(version);
  auto qrcodeBytes = makeUniqueNoThrow<uint8_t[]>(bufferSize);
  if (!qrcodeBytes) {
    LOG_ERR("QR", "OOM allocating QR buffer (%u bytes)", static_cast<unsigned>(bufferSize));
    return;
  }

  QRCode qrcode;
  // qrcode_initBytes() reads data without mutating it; its C signature omits const.
  const int8_t res =
      qrcode_initBytes(&qrcode, qrcodeBytes.get(), version, ECC_LOW,
                       reinterpret_cast<uint8_t*>(const_cast<char*>(textPayload.data())), static_cast<uint16_t>(len));
  if (res != 0) {
    LOG_ERR("QR", "Failed to encode QR version %u (%u bytes)", static_cast<unsigned>(version),
            static_cast<unsigned>(len));
    return;
  }

  const int totalModules = static_cast<int>(qrcode.size) + 2 * QrEncoding::QUIET_ZONE_MODULES;
  const int maxDim = std::min(bounds.width, bounds.height);
  const int px = std::max(1, maxDim / totalModules);

  const int boxSize = totalModules * px;
  const int boxX = bounds.x + (bounds.width - boxSize) / 2;
  const int boxY = bounds.y + (bounds.height - boxSize) / 2;
  const int xOff = boxX + QrEncoding::QUIET_ZONE_MODULES * px;
  const int yOff = boxY + QrEncoding::QUIET_ZONE_MODULES * px;

  // Keep physically dark modules on a physically light quiet zone even when Night Mode inverts display output.
  const bool inverted = SETTINGS.screenInverted != 0;
  const bool lightInk = inverted;
  const bool darkInk = !inverted;

  renderer.fillRect(boxX, boxY, boxSize, boxSize, lightInk);
  for (uint8_t cy = 0; cy < qrcode.size; ++cy) {
    for (uint8_t cx = 0; cx < qrcode.size; ++cx) {
      if (qrcode_getModule(&qrcode, cx, cy)) {
        renderer.fillRect(xOff + px * cx, yOff + px * cy, px, px, darkInk);
      }
    }
  }
}
