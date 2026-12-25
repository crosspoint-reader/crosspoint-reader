#include "MobiFile.h"

#include "Html.h"

namespace mobi {

Header header;
uint32_t firstImage = NONE;
cpm::Text title;
cpm::Text author;
cpm::Text language;
uint32_t coverImage = NONE;
cpm::Vec<uint32_t> textOffsets;

namespace {

using cpm::Text;
using cpm::Vec;

constexpr uint32_t PDB_HEADER_BYTES = 78;
constexpr uint32_t MAX_TEXT_RECORD_BYTES = 64 * 1024;
constexpr uint32_t PALMDOC = 2;
constexpr uint32_t HUFF_CDIC = 17480;
constexpr int MAX_PHRASE_DEPTH = 32;

Vec<uint32_t> recordOffsets;  // one more than there are records
Vec<uint8_t> packed;
Text unpacked;  // the text record `cachedRecord`
uint32_t cachedRecord = NONE;

struct Phrase {
  const uint8_t* data;
  uint16_t bytes;
  bool final;  // plain text; otherwise compressed again
};

struct HuffTables {
  uint32_t first[256];  // by the top byte of a code: length, flag 0x80 for a complete code, maximum
  uint32_t minimum[33];
  uint32_t maximum[33];
  Vec<Phrase> phrases;
};
HuffTables* huff = nullptr;

void unpackPalmDoc(const uint8_t* at, const uint8_t* end) {
  while (at < end) {
    const uint8_t c = *at++;
    if (c >= 1 && c <= 8) {
      const size_t count = c < end - at ? c : end - at;
      unpacked.append(reinterpret_cast<const char*>(at), count);
      at += count;
    } else if (c < 0x80) {
      unpacked.add(static_cast<char>(c));
    } else if (c >= 0xC0) {
      unpacked.add(' ');
      unpacked.add(static_cast<char>(c ^ 0x80));
    } else {
      if (at >= end) return;
      const uint32_t pair = (c << 8 | *at++) & 0x3FFF;
      const uint32_t distance = pair >> 3;
      if (!distance || distance > unpacked.size) cpm::fail(CPM_DAMAGED, "bad PalmDOC data");
      for (uint32_t count = (pair & 7) + 3; count; count--) unpacked.add(unpacked[unpacked.size - distance]);
    }
  }
}

void loadHuff() {
  if (header.huffRecord == NONE || header.huffCount < 2) cpm::fail(CPM_DAMAGED, "no Huffman tables");
  huff = cpm::create<HuffTables>();
  Vec<uint8_t> data;
  readRecord(header.firstRecord + header.huffRecord, data);
  if (data.size < 16 || memcmp(data.data, "HUFF", 4)) cpm::fail(CPM_DAMAGED, "bad HUFF record");
  const uint32_t firstTable = be32(&data[8]);
  const uint32_t lengthTable = be32(&data[12]);
  if (uint64_t{firstTable} + 1024 > data.size || uint64_t{lengthTable} + 256 > data.size) {
    cpm::fail(CPM_DAMAGED, "bad HUFF record");
  }
  for (uint32_t i = 0; i < 256; i++) huff->first[i] = be32(&data[firstTable + i * 4]);
  for (uint32_t length = 1; length <= 32; length++) {
    huff->minimum[length] = be32(&data[lengthTable + (length - 1) * 8]) << (32 - length);
    huff->maximum[length] = ((be32(&data[lengthTable + (length - 1) * 8 + 4]) + 1) << (32 - length)) - 1;
  }
  data.release();
  for (uint32_t i = 1; i < header.huffCount; i++) {
    Vec<uint8_t> phrases;  // stays allocated: the phrases point into it
    readRecord(header.firstRecord + header.huffRecord + i, phrases);
    if (phrases.size < 16 || memcmp(phrases.data, "CDIC", 4)) cpm::fail(CPM_DAMAGED, "bad CDIC record");
    const uint32_t total = be32(&phrases[8]);
    const uint32_t bits = be32(&phrases[12]);
    if (bits > 16 || total < huff->phrases.size) cpm::fail(CPM_DAMAGED, "bad CDIC record");
    const uint32_t left = total - huff->phrases.size;
    const uint32_t count = left < 1u << bits ? left : 1u << bits;
    if (16 + uint64_t{count} * 2 > phrases.size) cpm::fail(CPM_DAMAGED, "bad CDIC record");
    for (uint32_t entry = 0; entry < count; entry++) {
      const uint32_t offset = 16 + be16(&phrases[16 + entry * 2]);
      if (offset + 2 > phrases.size) cpm::fail(CPM_DAMAGED, "bad CDIC phrase");
      const uint32_t length = be16(&phrases[offset]);
      if (offset + 2 + (length & 0x7FFF) > phrases.size) cpm::fail(CPM_DAMAGED, "bad CDIC phrase");
      huff->phrases.push({&phrases[offset] + 2, static_cast<uint16_t>(length & 0x7FFF), (length & 0x8000) != 0});
    }
  }
}

void unpackHuff(const uint8_t* data, uint32_t bytes, int depth) {
  if (depth > MAX_PHRASE_DEPTH) cpm::fail(CPM_DAMAGED, "Huffman phrases are nested too deep");
  const uint64_t bits = uint64_t{bytes} * 8;
  uint64_t position = 0;
  while (position < bits) {
    // The next 32 bits; zeros follow the data.
    uint64_t window = 0;
    for (uint32_t i = 0; i < 5; i++) {
      const uint64_t at = position / 8 + i;
      window = window << 8 | (at < bytes ? data[at] : 0);
    }
    const uint32_t code = static_cast<uint32_t>(window >> (8 - position % 8));
    const uint32_t entry = huff->first[code >> 24];
    uint32_t length = entry & 0x1F;
    if (!length) cpm::fail(CPM_DAMAGED, "bad Huffman code");
    uint32_t maximum = (((entry >> 8) + 1) << (32 - length)) - 1;
    if (!(entry & 0x80)) {
      while (length <= 32 && code < huff->minimum[length]) ++length;
      if (length > 32) cpm::fail(CPM_DAMAGED, "bad Huffman code");
      maximum = huff->maximum[length];
    }
    position += length;
    if (position > bits) break;
    const uint32_t index = (maximum - code) >> (32 - length);
    if (index >= huff->phrases.size) cpm::fail(CPM_DAMAGED, "bad Huffman phrase");
    const Phrase& phrase = huff->phrases[index];
    if (phrase.final) {
      unpacked.append(reinterpret_cast<const char*>(phrase.data), phrase.bytes);
    } else {
      unpackHuff(phrase.data, phrase.bytes, depth + 1);
    }
    if (unpacked.size > MAX_TEXT_RECORD_BYTES) cpm::fail(CPM_DAMAGED, "text record is too long");
  }
}

// Bytes at the end of a text record that are not text.
uint32_t trailingBytes(const Vec<uint8_t>& record) {
  uint32_t end = record.size;
  for (uint32_t flags = header.extraFlags >> 1; flags; flags >>= 1) {
    if (!(flags & 1)) continue;
    uint32_t bytes = 0;
    for (uint32_t i = 0; i < 4 && i < end; i++) {  // a number stored backwards, 7 bits a byte
      const uint8_t part = record[end - 1 - i];
      bytes |= (part & 0x7F) << (7 * i);
      if (part & 0x80) break;
    }
    if (bytes > end) return record.size;
    end -= bytes;
  }
  if ((header.extraFlags & 1) && end) {
    const uint32_t bytes = (record[end - 1] & 3) + 1;
    end = bytes > end ? 0 : end - bytes;
  }
  return record.size - end;
}

void unpackTextRecord(uint32_t index) {
  if (cachedRecord == index) return;
  cachedRecord = NONE;
  unpacked.clear();
  readRecord(header.firstRecord + 1 + index, packed);
  const uint32_t bytes = packed.size - trailingBytes(packed);
  if (header.compression == PALMDOC) {
    unpackPalmDoc(packed.data, packed.data + bytes);
  } else if (header.compression == HUFF_CDIC) {
    if (!huff) loadHuff();
    unpackHuff(packed.data, bytes, 0);
  } else {
    unpacked.append(reinterpret_cast<const char*>(packed.data), bytes);
  }
  cachedRecord = index;
}

const char* languageName(uint32_t code) {
  static constexpr struct {
    uint8_t code;
    const char* name;
  } NAMES[] = {{0x07, "de"}, {0x09, "en"}, {0x0A, "es"}, {0x0B, "fi"}, {0x0C, "fr"}, {0x0E, "hu"}, {0x10, "it"},
               {0x13, "nl"}, {0x14, "no"}, {0x15, "pl"}, {0x16, "pt"}, {0x19, "ru"}, {0x1D, "sv"}, {0x22, "uk"}};
  for (const auto& entry : NAMES) {
    if (entry.code == (code & 0xFF)) return entry.name;
  }
  return "";
}

// Reads one header. Descriptive fields are only taken when `describe` is set.
uint32_t readHeader(uint32_t record, Header& out, bool describe) {
  Vec<uint8_t> data;
  readRecord(record, data);
  if (data.size < 24 || memcmp(&data[16], "MOBI", 4)) cpm::fail(CPM_UNSUPPORTED, "no MOBI header");
  const uint32_t headerEnd = 16 + be32(&data[20]);
  const auto field = [&](uint32_t offset) {
    return offset + 4 <= headerEnd && offset + 4 <= data.size ? be32(&data[offset]) : NONE;
  };
  if (be16(&data[12])) cpm::fail(CPM_PROTECTED, "the book is encrypted");
  out = {};
  out.firstRecord = record;
  out.version = field(36);
  out.compression = be16(&data[0]);
  out.textLength = be32(&data[4]);
  out.textRecords = be16(&data[8]);
  out.encoding = field(28) == 65001 ? nullptr : cpm::findEncoding("windows-1252");
  out.huffRecord = field(112);
  out.huffCount = field(116);
  out.extraFlags = field(240) == NONE ? 0 : field(240) & 0xFFFF;
  out.flowTable = field(192);
  out.navigation = field(244);
  out.fragments = field(248);
  out.skeletons = field(252);
  if (out.compression != 1 && out.compression != PALMDOC && out.compression != HUFF_CDIC) {
    cpm::fail(CPM_UNSUPPORTED, "unknown compression");
  }
  if (record + 1 + out.textRecords > recordCount()) cpm::fail(CPM_DAMAGED, "text records are missing");

  uint32_t boundary = NONE;
  const auto decodeInto = [&](Text& target, uint32_t offset, uint32_t bytes) {
    html::decode(reinterpret_cast<const char*>(&data[0]) + offset, bytes, out.encoding, target);
  };
  if (describe) {
    firstImage = field(108);
    language.clear();
    if (field(92) != NONE) language.add(languageName(field(92)));
  }
  bool hasTitle = false;
  const uint32_t flags = field(128);
  if (flags != NONE && (flags & 0x40) && uint64_t{headerEnd} + 12 <= data.size &&
      !memcmp(&data[headerEnd], "EXTH", 4)) {
    uint32_t at = headerEnd + 12;
    for (uint32_t left = be32(&data[headerEnd + 8]); left && at + 8 <= data.size; left--) {
      const uint32_t type = be32(&data[at]);
      const uint32_t bytes = be32(&data[at + 4]);
      if (bytes < 8 || bytes > data.size - at) break;
      const uint32_t value = bytes >= 12 ? be32(&data[at + 8]) : NONE;
      if (type == 121) boundary = value;
      if (describe) {
        if (type == 100) {
          if (author.size) author.add(", ");
          decodeInto(author, at + 8, bytes - 8);
        } else if (type == 503) {
          title.clear();
          decodeInto(title, at + 8, bytes - 8);
          hasTitle = title.size > 0;
        } else if (type == 524) {
          language.clear();
          decodeInto(language, at + 8, bytes - 8);
        } else if (type == 201) {
          coverImage = value;
        }
      }
      at += bytes;
    }
  }
  const uint32_t nameOffset = field(84);
  const uint32_t nameBytes = field(88);
  if (describe && !hasTitle && uint64_t{nameOffset} + nameBytes <= data.size) decodeInto(title, nameOffset, nameBytes);
  data.release();
  return boundary;
}

}  // namespace

uint32_t recordCount() { return recordOffsets.size - 1; }

uint32_t recordSize(uint32_t record) {
  return record < recordCount() ? recordOffsets[record + 1] - recordOffsets[record] : 0;
}

void recordRange(uint32_t record, uint32_t& start, uint32_t& end) {
  if (record >= recordCount()) cpm::fail(CPM_DAMAGED, "record is missing");
  start = recordOffsets[record];
  end = start + recordSize(record);
}

void readRecord(uint32_t record, Vec<uint8_t>& out) {
  uint32_t start, end;
  recordRange(record, start, end);
  out.clear();
  out.reserve(end - start + 1);
  out.size = end - start;
  cpm::readSource(start, out.data, out.size);
}

void readRecordStart(uint32_t record, uint8_t* out, uint32_t bytes) {
  if (recordSize(record) < bytes) cpm::fail(CPM_DAMAGED, "record is too short");
  cpm::readSource(recordOffsets[record], out, bytes);
}

void openFile() {
  uint8_t start[PDB_HEADER_BYTES];
  cpm::readSource(0, start, sizeof(start));
  if (!memcmp(start, "TPZ", 3)) cpm::fail(CPM_UNSUPPORTED, "Topaz file");
  if (memcmp(start + 60, "BOOKMOBI", 8)) cpm::fail(CPM_UNSUPPORTED, "not a MOBI file");
  const uint32_t count = be16(start + 76);
  if (!count) cpm::fail(CPM_DAMAGED, "no records");
  Vec<uint8_t> table;
  table.reserve(count * 8);
  cpm::readSource(sizeof(start), table.data, count * 8);
  recordOffsets.reserve(count + 1);
  const uint32_t size = cpm::source().size;
  uint32_t previous = 0;
  for (uint32_t i = 0; i < count; i++) {
    const uint32_t offset = be32(table.data + i * 8);
    if (offset < previous || offset > size) cpm::fail(CPM_DAMAGED, "bad record table");
    recordOffsets.push(offset);
    previous = offset;
  }
  recordOffsets.push(size);
  table.release();

  const uint32_t boundary = readHeader(0, header, true);
  if (header.version < 8 && boundary != NONE && boundary > 0 && boundary < recordCount()) {
    // A file with both formats: the second one keeps the publisher's styles.
    readHeader(boundary, header, false);
  }
}

void measureText() {
  textOffsets.clear();
  textOffsets.push(0);
  for (uint32_t i = 0; i < header.textRecords; i++) {
    unpackTextRecord(i);
    textOffsets.push(textOffsets.back() + unpacked.size);
  }
}

uint32_t textSize() {
  const uint32_t unpackedBytes = textOffsets.size ? textOffsets.back() : 0;
  return unpackedBytes < header.textLength ? unpackedBytes : header.textLength;
}

void readText(uint32_t start, uint32_t end, Text& out) {
  if (end > textSize()) end = textSize();
  uint32_t low = 0;
  uint32_t high = header.textRecords;
  while (high - low > 1) {
    const uint32_t middle = (low + high) / 2;
    (textOffsets[middle] <= start ? low : high) = middle;
  }
  if (start < end) out.reserve(out.size + (end - start) + 1);
  for (uint32_t record = low; start < end; record++) {
    unpackTextRecord(record);
    const uint32_t skip = start - textOffsets[record];
    if (skip >= unpacked.size) continue;
    const uint32_t part = end - start < unpacked.size - skip ? end - start : unpacked.size - skip;
    out.append(unpacked.data + skip, part);
    start += part;
  }
}

}  // namespace mobi
