#include "PiccoBootRecord.h"

#if FREEINK_DEVICE_PICCO

#include <bit>

namespace picco_loader {

namespace {

// Bitwise zlib CRC-32 (the same as esp_rom_crc32_le(0, ...)), so host tests run this code.
uint32_t crc32(const uint8_t* data, size_t len) {
  uint32_t crc = 0xFFFFFFFFu;
  for (size_t i = 0; i < len; ++i) {
    crc ^= data[i];
    for (int bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
  }
  return ~crc;
}

}  // namespace

uint32_t recordCrc(const BootRecord& r) {
  return crc32(reinterpret_cast<const uint8_t*>(&r), offsetof(BootRecord, crc32));
}

bool isValid(const BootRecord& r) {
  return r.magic == kMagic && r.format == kFormat && r.active <= kSlotB && r.fallback <= kSlotB &&
         (r.state == kStateValid || r.state == kStateTrial) && r.crc32 == recordCrc(r);
}

int pickNewest(const BootRecord& r0, const BootRecord& r1) {
  const bool v0 = isValid(r0);
  const bool v1 = isValid(r1);
  if (v0 && v1) return r1.seq > r0.seq ? 1 : 0;
  if (v0) return 0;
  if (v1) return 1;
  return -1;
}

int triesUsed(const BootRecord& r) { return std::popcount(~r.tries); }

int slotOf(uint32_t addr) {
  for (int slot = kSlotA; slot <= kSlotB; ++slot) {
    if (addr >= kSlotAddr[slot] && addr - kSlotAddr[slot] < kSlotSize) return slot;
  }
  return kNoSlot;
}

BootRecord nextRecord(const BootRecord records[2], int newest) {
  if (newest == 0 || newest == 1) {
    BootRecord r = records[newest];
    ++r.seq;
    return r;
  }
  BootRecord r = {};
  r.magic = kMagic;
  r.format = kFormat;
  r.seq = 1;
  r.active = kSlotA;
  r.state = kStateValid;
  r.fallback = kSlotA;
  r.maxTries = kDefaultMaxTries;
  return r;
}

int targetSector(int newest) { return newest == 0 ? 1 : 0; }

void seal(BootRecord& r) {
  r.tries = 0xFFFFFFFFu;
  r.crc32 = recordCrc(r);
}

}  // namespace picco_loader

#endif  // FREEINK_DEVICE_PICCO
