#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

// Packs the gray pixels of a text page into a fraction of a gray plane.
//
// The black-and-white frame already marks every text pixel, so only those need a shade: white
// (drawn black), light or dark gray. Five shades fit in one byte. A pixel's place in the packed data is its
// rank, the number of marked pixels before it, found through a directory of running counts.
//
// This lets a board without room for two gray planes keep a page's grays while the panel shows the
// black-and-white frame, instead of drawing the page again in bands afterwards.
namespace inkplane {

inline constexpr auto BIT_COUNT = [] {
  std::array<uint8_t, 256> table{};
  for (unsigned i = 1; i < 256; ++i) table[i] = table[i / 2] + (i & 1);
  return table;
}();

// Pixels drawn in a frame, where a clear bit is ink.
inline unsigned countInk(const uint8_t* data, size_t bytes) {
  unsigned total = 0;
  while (bytes >= 4) {
    uint32_t word;
    memcpy(&word, data, sizeof(word));  // Strips may be unaligned
    if (word != UINT32_MAX) {
      word = ~word;
      total +=
          BIT_COUNT[word & 255] + BIT_COUNT[(word >> 8) & 255] + BIT_COUNT[(word >> 16) & 255] + BIT_COUNT[word >> 24];
    }
    data += 4;
    bytes -= 4;
  }
  while (bytes--) total += BIT_COUNT[uint8_t(~*data++)];
  return total;
}

constexpr size_t SHADES_PER_BYTE = 5;
constexpr size_t packedBytes(const size_t marked) { return (marked + SHADES_PER_BYTE - 1) / SHADES_PER_BYTE; }

inline constexpr uint8_t WEIGHTS[SHADES_PER_BYTE] = {1, 3, 9, 27, 81};

// For each packed byte, five bits of the dark plane and, eight bits up, five of the gray one.
inline constexpr auto SHADE_PLANES = [] {
  std::array<uint16_t, 256> table{};
  for (unsigned code = 0; code < 243; ++code) {
    unsigned digits = code;
    for (unsigned i = 0; i < SHADES_PER_BYTE; ++i, digits /= 3) {
      if (digits % 3) table[code] |= 1u << (8 + i);
      if (digits % 3 == 2) table[code] |= 1u << i;
    }
  }
  return table;
}();

// Exact division by a rounded-up reciprocal. The compiler keeps slow divisions at -Os.
inline unsigned divide5(const uint32_t n) {
  constexpr uint64_t reciprocal = (uint64_t(1) << 34) / 5 + 1;
  return (n * reciprocal) >> 34;
}
inline unsigned divide48(const uint32_t n) {
  constexpr uint64_t reciprocal = (uint64_t(1) << 37) / 48 + 1;
  return (n * reciprocal) >> 37;
}

// Writes shades while the page is drawn.
struct Rank {
  const uint8_t* base;  // The black-and-white frame, `bytes` long
  uint8_t* directory;   // Word aligned, directoryBytes(bytes)
  uint8_t* packed;      // packedBytes(ink), zeroed by init()
  size_t bytes, packedSize;
  bool valid = false;

  // One word for each 48 bytes of the frame: 18 bits of running count, then the ink in the first
  // and second 15 bytes of the block.
  static constexpr size_t BLOCK = 48, GROUP = 15;
  static constexpr size_t directoryBytes(const size_t frame) { return ((frame + BLOCK - 1) / BLOCK) * 4; }

  bool init(const size_t space, const size_t marked) {
    valid = false;
    if (reinterpret_cast<uintptr_t>(directory) % 4 || directoryBytes(bytes) > space) return false;
    if (marked >= (1u << 18) || packedBytes(marked) != packedSize) return false;
    unsigned total = 0;
    for (size_t i = 0; i < bytes; i += BLOCK) {
      const size_t left = bytes - i;
      const unsigned first = countInk(base + i, left < GROUP ? left : GROUP);
      const unsigned second = left <= GROUP ? 0 : countInk(base + i + GROUP, left < 2 * GROUP ? left - GROUP : GROUP);
      const uint32_t entry = total | (first << 18) | (second << 25);
      total += first + second;
      if (left > 2 * GROUP) total += countInk(base + i + 2 * GROUP, (left < BLOCK ? left : BLOCK) - 2 * GROUP);
      memcpy(directory + (i / BLOCK) * 4, &entry, 4);
    }
    if (total != marked) return false;
    memset(packed, 0, packedSize);
    valid = true;
    return true;
  }

  // ink: 1 is light gray, 2 is dark. Where glyphs overlap the darker one stays.
  void paint(const int bit, const uint8_t ink) {
    unsigned slot, pos;
    if (!find(bit, slot, pos)) {
      valid = false;
      return;
    }
    const unsigned old = shade(slot, pos);
    if (ink > old) packed[slot] += (ink - old) * WEIGHTS[pos];
  }

  // Solid black, as in rules and underlines, covers any gray below it.
  void clear(const int bit) {
    unsigned slot, pos;
    if (find(bit, slot, pos)) packed[slot] -= shade(slot, pos) * WEIGHTS[pos];
  }

 private:
  unsigned shade(const unsigned slot, const unsigned pos) const {
    const unsigned planes = SHADE_PLANES[packed[slot]] >> pos;
    return ((planes >> 8) & 1) + (planes & 1);
  }

  // Place of a pixel in the packed data. False if the frame has no ink there.
  bool find(const int bit, unsigned& slot, unsigned& pos) const {
    const size_t at = unsigned(bit) / 8;
    const unsigned mask = 128u >> (bit & 7);
    if (at >= bytes || (base[at] & mask)) return false;
    const size_t block = divide48(at);
    uint32_t entry;
    memcpy(&entry, __builtin_assume_aligned(directory + block * 4, 4), 4);
    unsigned n = entry & 0x3FFFF;
    size_t start = block * BLOCK;
    const size_t inside = at - start;
    if (inside >= GROUP) {
      n += (entry >> 18) & 127;
      start += GROUP;
    }
    if (inside >= 2 * GROUP) {
      n += entry >> 25;
      start += GROUP;
    }
    for (size_t k = start; k < at; ++k) n += BIT_COUNT[uint8_t(~base[k])];
    n += BIT_COUNT[(~base[at]) & (mask - 1)];
    slot = divide5(n);
    pos = n - slot * SHADES_PER_BYTE;
    return slot < packedSize;
  }
};

// Moves the low bits of a nibble to the set bits of a mask, indexed by mask * 16 + bits.
inline constexpr auto SPREAD = [] {
  std::array<uint8_t, 256> table{};
  for (unsigned mask = 0; mask < 16; ++mask) {
    for (unsigned bits = 0; bits < 16; ++bits) {
      unsigned src = bits;
      for (unsigned k = 1; k < 16; k *= 2) {
        if (!(mask & k)) continue;
        if (src & 1) table[mask * 16 + bits] |= k;
        src >>= 1;
      }
    }
  }
  return table;
}();

// Rebuilds the two gray planes from the top of the page down.
struct ShadeReader {
  const uint8_t* data;
  size_t size;
  size_t cursor = 0;
  unsigned available = 0;
  uint32_t pending = 0;  // Dark bits in the low half, gray bits in the high half

  bool unpack(const uint8_t* base, uint8_t* lsb, uint8_t* msb, const size_t bytes) {
    for (size_t i = 0; i < bytes; ++i) {
      const unsigned mask = uint8_t(~base[i]);
      if (!mask) {
        lsb[i] = msb[i] = 0;
        continue;
      }
      const unsigned count = BIT_COUNT[mask];
      while (available < count) {
        if (cursor >= size) return false;
        const uint32_t planes = SHADE_PLANES[data[cursor++]];
        pending |= ((planes * 257u) & 0x001F001Fu) << available;
        available += SHADES_PER_BYTE;
      }
      const unsigned low = (mask & 15) * 16, high = mask & 240;
      const unsigned shift = BIT_COUNT[mask & 15];
      lsb[i] = SPREAD[low + (pending & 15)] | (SPREAD[high + ((pending >> shift) & 15)] << 4);
      msb[i] = SPREAD[low + ((pending >> 16) & 15)] | (SPREAD[high + ((pending >> (16 + shift)) & 15)] << 4);
      pending = (pending >> count) & 0x000F000Fu;
      available -= count;
    }
    return true;
  }
};
}  // namespace inkplane
