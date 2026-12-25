#pragma once

#include "MobiFile.h"

namespace mobi {

// One entry of an INDX table. Tag values are read with value().
struct IndexEntry {
  char name[40];
  struct Tag {
    uint8_t tag;
    uint32_t count;
    uint32_t values[8];
  } tags[12];
  uint32_t tagCount;

  uint32_t value(uint8_t tag, uint32_t position = 0) const;  // NONE if absent
};

// Calls `use` for every entry of the table at `record` (relative to the header).
void readIndex(uint32_t record, void (*use)(const IndexEntry& entry));
// Appends the string that a navigation entry refers to.
void readIndexString(uint32_t record, uint32_t offset, cpm::Text& out);

}  // namespace mobi
