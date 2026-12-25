#pragma once

#include <Encodings.h>
#include <Runtime.h>

// Records, headers and compressed text of a MOBI 6 or KF8 (AZW3) file.

namespace mobi {

constexpr uint32_t NONE = 0xFFFFFFFF;

struct Header {
  uint32_t firstRecord;  // record of this header; its record numbers count from here
  uint32_t version;
  uint32_t compression;
  uint32_t textLength;
  uint32_t textRecords;
  uint32_t huffRecord, huffCount;
  uint32_t extraFlags;
  uint32_t flowTable, navigation, fragments, skeletons;
  const cpm::Encoding* encoding;  // null for UTF-8
};

extern Header header;
extern uint32_t firstImage;  // record
extern cpm::Text title;
extern cpm::Text author;
extern cpm::Text language;
extern uint32_t coverImage;  // image number, or NONE

void openFile();

uint32_t recordCount();
uint32_t recordSize(uint32_t record);
// Reads a whole record into `out`, which keeps its memory for the next call.
void readRecord(uint32_t record, cpm::Vec<uint8_t>& out);
void recordRange(uint32_t record, uint32_t& start, uint32_t& end);  // in the file

// Reads the first `bytes` of a record that is at least that long.
void readRecordStart(uint32_t record, uint8_t* out, uint32_t bytes);

// Start of every text record in the uncompressed text, plus the end of the last one.
extern cpm::Vec<uint32_t> textOffsets;
void measureText();  // fills textOffsets; decompresses the whole book
uint32_t textSize();
void readText(uint32_t start, uint32_t end, cpm::Text& out);  // appends; clips to the text

inline uint32_t be16(const uint8_t* at) { return at[0] << 8 | at[1]; }
inline uint32_t be32(const uint8_t* at) { return be16(at) << 16 | be16(at + 2); }

}  // namespace mobi
