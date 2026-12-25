#include "MobiIndex.h"

#include "Html.h"

namespace mobi {
namespace {

using cpm::Vec;

struct TagRule {
  uint8_t tag;
  uint8_t valuesPerItem;
  uint8_t mask;
  uint8_t endOfByte;
};

// A big-endian number with 7 bits a byte; the last byte has its top bit set.
uint32_t readNumber(const uint8_t*& at, const uint8_t* end) {
  uint32_t value = 0;
  for (int i = 0; i < 5 && at < end; i++) {
    const uint8_t part = *at++;
    value = value << 7 | (part & 0x7F);
    if (part & 0x80) break;
  }
  return value;
}

void readEntry(const uint8_t* at, const uint8_t* end, uint32_t controlBytes, const Vec<TagRule>& rules,
               IndexEntry& entry) {
  entry.tagCount = 0;
  if (at >= end) return;
  const uint32_t nameLength = *at++;
  if (nameLength > static_cast<uint32_t>(end - at)) return;
  const uint32_t kept = nameLength < sizeof(entry.name) - 1 ? nameLength : sizeof(entry.name) - 1;
  memcpy(entry.name, at, kept);
  entry.name[kept] = '\0';
  at += nameLength;
  if (controlBytes > static_cast<uint32_t>(end - at)) return;
  const uint8_t* control = at;
  const uint8_t* controlEnd = at + controlBytes;
  at = controlEnd;

  struct Pending {
    const TagRule* rule;
    uint32_t items;
    uint32_t bytes;  // used instead of `items` when it is not NONE
  } pending[12];
  uint32_t pendingCount = 0;
  for (const TagRule& rule : rules) {
    if (rule.endOfByte == 1) {
      ++control;
      continue;
    }
    if (control >= controlEnd || pendingCount == 12 || !rule.mask) continue;
    const uint32_t bits = *control & rule.mask;
    if (!bits) continue;
    if (bits == rule.mask && __builtin_popcount(rule.mask) > 1) {
      pending[pendingCount++] = {&rule, 0, readNumber(at, end)};
    } else {
      pending[pendingCount++] = {&rule, bits >> __builtin_ctz(rule.mask), NONE};
    }
  }
  for (uint32_t i = 0; i < pendingCount; i++) {
    IndexEntry::Tag& tag = entry.tags[entry.tagCount++];
    tag.tag = pending[i].rule->tag;
    tag.count = 0;
    const auto add = [&tag](uint32_t value) {
      if (tag.count < 8) tag.values[tag.count++] = value;
    };
    if (pending[i].bytes == NONE) {
      for (uint32_t left = pending[i].items * pending[i].rule->valuesPerItem; left && at < end; left--) {
        add(readNumber(at, end));
      }
    } else {
      const uint8_t* stop = pending[i].bytes < static_cast<uint32_t>(end - at) ? at + pending[i].bytes : end;
      while (at < stop) add(readNumber(at, stop));
    }
  }
}

bool isIndex(const Vec<uint8_t>& data) { return data.size >= 56 && !memcmp(data.data, "INDX", 4); }

}  // namespace

uint32_t IndexEntry::value(uint8_t tag, uint32_t position) const {
  for (uint32_t i = 0; i < tagCount; i++) {
    if (tags[i].tag == tag) return position < tags[i].count ? tags[i].values[position] : NONE;
  }
  return NONE;
}

void readIndex(uint32_t record, void (*use)(const IndexEntry& entry)) {
  if (record == NONE || header.firstRecord + record >= recordCount()) return;
  Vec<uint8_t> data;
  readRecord(header.firstRecord + record, data);
  if (!isIndex(data)) return;
  const uint32_t parts = be32(&data[24]);
  uint32_t tagTable = be32(&data[4]);
  if (uint64_t{tagTable} + 12 > data.size || memcmp(&data[tagTable], "TAGX", 4)) {
    cpm::fail(CPM_DAMAGED, "index has no tag table");
  }
  const uint32_t tagTableBytes = be32(&data[tagTable + 4]);
  const uint32_t controlBytes = be32(&data[tagTable + 8]);
  if (tagTableBytes > data.size - tagTable) cpm::fail(CPM_DAMAGED, "bad tag table");
  Vec<TagRule> rules;
  for (uint32_t at = 12; at + 4 <= tagTableBytes; at += 4) {
    const uint8_t* rule = &data[tagTable + at];
    rules.push({rule[0], rule[1], rule[2], rule[3]});
  }
  auto* entry = cpm::create<IndexEntry>();
  for (uint32_t part = 1; part <= parts; part++) {
    readRecord(header.firstRecord + record + part, data);
    if (!isIndex(data)) cpm::fail(CPM_DAMAGED, "bad index record");
    const uint32_t offsets = be32(&data[20]);
    const uint32_t count = be32(&data[24]);
    if (uint64_t{offsets} + 4 + uint64_t{count} * 2 > data.size) cpm::fail(CPM_DAMAGED, "bad index record");
    for (uint32_t i = 0; i < count; i++) {
      const uint32_t start = be16(&data[offsets + 4 + i * 2]);
      const uint32_t end = i + 1 < count ? be16(&data[offsets + 6 + i * 2]) : offsets;
      if (start >= end || end > data.size) continue;
      readEntry(&data[start], data.data + end, controlBytes, rules, *entry);
      use(*entry);
    }
  }
  free(entry);
  rules.release();
  data.release();
}

void readIndexString(uint32_t record, uint32_t offset, cpm::Text& out) {
  static Vec<uint8_t> strings;
  static uint32_t loaded = NONE;
  Vec<uint8_t> main;
  readRecord(header.firstRecord + record, main);
  const uint32_t parts = isIndex(main) ? be32(&main[24]) : 0;
  main.release();
  const uint32_t wanted = header.firstRecord + record + 1 + parts + (offset >> 16);
  if (wanted >= recordCount()) return;
  if (loaded != wanted) readRecord(wanted, strings);
  loaded = wanted;
  offset &= 0xFFFF;
  if (offset >= strings.size) return;
  const uint8_t* at = &strings[offset];
  const uint8_t* end = strings.data + strings.size;
  const uint32_t bytes = readNumber(at, end);
  if (bytes <= static_cast<uint32_t>(end - at)) {
    html::decode(reinterpret_cast<const char*>(at), bytes, header.encoding, out);
  }
}

}  // namespace mobi
