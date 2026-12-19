#include "PiccoLoader.h"

#if FREEINK_DEVICE_PICCO

#include <Logging.h>
#include <esp_flash.h>
#include <spi_flash_mmap.h>

#include <cstring>

namespace picco_loader {

namespace {

// Kept in flash rodata: its physical address tells which copy is running.
const uint32_t kRunningMarker = kMagic;

}  // namespace

int runningSlot() {
  const size_t phys = spi_flash_cache2phys(&kRunningMarker);
  if (phys == SPI_FLASH_CACHE2PHYS_FAIL) return kNoSlot;
  return slotOf(static_cast<uint32_t>(phys));
}

bool isPresent() { return runningSlot() != kNoSlot; }

bool readState(BootState& out) {
  for (int i = 0; i < 2; ++i) {
    if (esp_flash_read(nullptr, &out.records[i], kStateSector[i], sizeof(BootRecord)) != ESP_OK) {
      LOG_ERR("PLDR", "boot-state read failed (sector %d)", i);
      return false;
    }
  }
  out.newest = pickNewest(out.records[0], out.records[1]);
  return true;
}

bool writeRecord(const BootState& current, BootRecord& rec) {
  if (!isPresent()) {
    LOG_ERR("PLDR", "not running under the loader; boot state not written");
    return false;
  }
  seal(rec);
  if (!isValid(rec)) {
    LOG_ERR("PLDR", "refusing invalid record (active=%u state=%u fallback=%u)", rec.active, rec.state, rec.fallback);
    return false;
  }
  // A record that would not outrank the newest one would be written but never used.
  if (current.newest >= 0 && rec.seq <= current.records[current.newest].seq) {
    LOG_ERR("PLDR", "refusing seq=%u: newest is seq=%u", static_cast<unsigned>(rec.seq),
            static_cast<unsigned>(current.records[current.newest].seq));
    return false;
  }

  const int sector = targetSector(current.newest);
  const uint32_t addr = kStateSector[sector];
  if (esp_flash_erase_region(nullptr, addr, kSectorSize) != ESP_OK ||
      esp_flash_write(nullptr, &rec, addr, sizeof(rec)) != ESP_OK) {
    LOG_ERR("PLDR", "boot-state write failed (sector %d)", sector);
    return false;
  }
  BootRecord back;
  if (esp_flash_read(nullptr, &back, addr, sizeof(back)) != ESP_OK || memcmp(&back, &rec, sizeof(rec)) != 0) {
    LOG_ERR("PLDR", "boot-state read-back mismatch (sector %d)", sector);
    return false;
  }
  LOG_INF("PLDR", "wrote seq=%u active=%u state=%u fallback=%u to sector %d", static_cast<unsigned>(rec.seq),
          rec.active, rec.state, rec.fallback, sector);
  return true;
}

}  // namespace picco_loader

#endif  // FREEINK_DEVICE_PICCO
