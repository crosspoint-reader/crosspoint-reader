#pragma once

#include "PiccoBootRecord.h"

// Flash access for the Picco A/B loader's boot state. Picco builds only.
namespace picco_loader {

struct BootState {
  BootRecord records[2];  // sector 0 and sector 1, as read
  int newest;             // pickNewest() of the two, or -1
};

// Copy this firmware runs from, or kNoSlot when it runs from 0xE0000, i.e. without the loader.
int runningSlot();

// The loader boots this firmware. A valid record is not required: with none, the loader boots copy A.
bool isPresent();

bool readState(BootState& out);

// Seals `rec`, erases the sector that does not hold `current`'s newest record,
// writes `rec` there and reads it back. Refuses without the loader, because
// then the boot-state sectors lie inside the running image.
bool writeRecord(const BootState& current, BootRecord& rec);

}  // namespace picco_loader
