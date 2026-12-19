#pragma once

#include <cstddef>
#include <cstdint>

// Boot-state record of the Picco A/B loader. The loader repository's
// common/boot_state/include/boot_state.h is the reference; the asserts pin the
// shared layout. See docs/picco-ab-updates.md.
namespace picco_loader {

inline constexpr uint32_t kMagic = 0x52444C50;  // "PLDR"
inline constexpr uint32_t kFormat = 1;

inline constexpr uint32_t kStateSector[2] = {0xF0000, 0xF1000};
inline constexpr uint32_t kSectorSize = 0x1000;
inline constexpr uint32_t kSlotAddr[2] = {0x100000, 0x820000};
inline constexpr uint32_t kSlotSize = 0x720000;

inline constexpr int kSlotA = 0;
inline constexpr int kSlotB = 1;
inline constexpr int kNoSlot = -1;

inline constexpr uint8_t kStateValid = 1;
inline constexpr uint8_t kStateTrial = 2;
inline constexpr uint8_t kDefaultMaxTries = 3;

struct BootRecord {
  uint32_t magic;
  uint32_t format;
  uint32_t seq;  // the higher of two valid records wins
  uint8_t active;
  uint8_t state;
  uint8_t fallback;  // copy to boot when a trial runs out of tries or fails its check
  uint8_t maxTries;
  uint32_t len[2];        // image length per copy, 0 if unknown
  uint8_t sha256[2][32];  // esptool's appended image hash per copy
  uint32_t crc32;         // zlib CRC-32 of every field above
  uint32_t tries;         // not covered by crc32: the loader clears one bit per trial boot
};
static_assert(sizeof(BootRecord) == 96, "BootRecord must match the loader's boot_state_t");
static_assert(offsetof(BootRecord, len) == 16, "BootRecord must match the loader's boot_state_t");
static_assert(offsetof(BootRecord, sha256) == 24, "BootRecord must match the loader's boot_state_t");
static_assert(offsetof(BootRecord, crc32) == 88, "BootRecord must match the loader's boot_state_t");
static_assert(offsetof(BootRecord, tries) == 92, "BootRecord must match the loader's boot_state_t");

uint32_t recordCrc(const BootRecord& r);

// The loader's rule: magic, format and CRC match, and active, fallback and state are in range.
bool isValid(const BootRecord& r);

// Index (0 or 1) of the newest valid record, or -1 when neither is valid. A tie picks 0.
int pickNewest(const BootRecord& r0, const BootRecord& r1);

int triesUsed(const BootRecord& r);

// Copy (kSlotA or kSlotB) that holds flash address `addr`, or kNoSlot.
int slotOf(uint32_t addr);

// Base for the next record: the newest valid record with seq + 1, or a fresh
// VALID record for copy A with seq 1 when `newest` is -1.
BootRecord nextRecord(const BootRecord records[2], int newest);

// A new record goes to the sector that does not hold the newest one, so a torn
// write leaves the newest record in charge.
int targetSector(int newest);

// Resets tries and fills crc32; call after the last field change.
void seal(BootRecord& r);

}  // namespace picco_loader
