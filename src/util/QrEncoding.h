#pragma once

#include <Utf8.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace QrEncoding {

// Exact ISO/IEC 18004 byte-mode capacities at ECC_LOW matching qrcode.c's
// NUM_RAW_DATA_MODULES and NUM_ERROR_CORRECTION_CODEWORDS tables. Capped at
// version 20 (858 bytes) so qrcode_initBytes()'s stack VLAs (~3.35 KB total)
// stay safely within the ESP32-C3 8 KB render task stack.
inline constexpr uint8_t MAX_QR_VERSION = 20;
inline constexpr std::array<uint16_t, MAX_QR_VERSION> BYTE_CAPACITY_LOW = {
    17, 32, 53, 78, 106, 134, 154, 192, 230, 271, 321, 367, 425, 458, 520, 586, 644, 718, 792, 858};
inline constexpr size_t MAX_BYTE_CAPACITY = BYTE_CAPACITY_LOW.back();

// Cap each paginated QR chunk at 360 bytes so every chunk fits in version <= 12
// (65x65 modules + 4-module quiet zone = 73 modules -> >= 5 px/module on a 480 px axis).
inline constexpr size_t MAX_QR_CHUNK_BYTES = 360;

// Mandatory QR quiet zone (4 light modules on each side).
inline constexpr int QUIET_ZONE_MODULES = 4;

struct ChunkSpan {
  size_t offset = 0;
  size_t length = 0;
};

inline uint8_t pickVersion(const size_t byteLength) {
  const auto it = std::lower_bound(BYTE_CAPACITY_LOW.begin(), BYTE_CAPACITY_LOW.end(), byteLength);
  if (it == BYTE_CAPACITY_LOW.end()) return MAX_QR_VERSION;
  return static_cast<uint8_t>((it - BYTE_CAPACITY_LOW.begin()) + 1);
}

inline bool isChunkWhitespace(const char c) { return c == ' ' || c == '\n' || c == '\r' || c == '\t'; }

inline bool isHorizontalSpace(const char c) { return c == ' ' || c == '\t'; }

inline std::vector<ChunkSpan> splitChunks(const std::string_view text, const size_t maxBytes = MAX_QR_CHUNK_BYTES) {
  std::vector<ChunkSpan> chunks;
  if (text.empty() || maxBytes == 0) return chunks;

  size_t pos = 0;
  size_t end = text.size();
  while (pos < end && isChunkWhitespace(text[pos])) {
    ++pos;
  }
  while (end > pos && isChunkWhitespace(text[end - 1])) {
    --end;
  }
  if (pos >= end) return chunks;

  chunks.reserve((end - pos + maxBytes - 1) / maxBytes);

  while (pos < end) {
    if (!chunks.empty()) {
      while (pos < end && isHorizontalSpace(text[pos])) {
        ++pos;
      }
      if (pos >= end) break;
    }

    const size_t remaining = end - pos;
    if (remaining <= maxBytes) {
      size_t len = remaining;
      while (len > 0 && isHorizontalSpace(text[pos + len - 1])) {
        --len;
      }
      if (len > 0) chunks.push_back({pos, len});
      break;
    }

    size_t cut = static_cast<size_t>(utf8SafeTruncateBuffer(text.data() + pos, static_cast<int>(maxBytes)));
    if (cut == 0) {
      // Advance past a single UTF-8 sequence if maxBytes is smaller than one codepoint.
      cut = 1;
      while (pos + cut < end && (static_cast<uint8_t>(text[pos + cut]) & 0xC0) == 0x80) {
        ++cut;
      }
    } else {
      // Prefer breaking on whitespace in the second half of the chunk to keep words intact.
      size_t wordCut = cut;
      const size_t minWordCut = cut / 2;
      while (wordCut >= minWordCut && wordCut > 0 && !isChunkWhitespace(text[pos + wordCut])) {
        --wordCut;
      }
      if (wordCut >= minWordCut && wordCut > 0 && isChunkWhitespace(text[pos + wordCut])) {
        if (text[pos + wordCut] == '\n' && wordCut < cut) {
          // Keep the paragraph separator attached to the end of this chunk.
          cut = wordCut + 1;
        } else {
          cut = wordCut;
        }
      }
    }

    size_t len = cut;
    while (len > 0 && isHorizontalSpace(text[pos + len - 1])) {
      --len;
    }
    if (len > 0) chunks.push_back({pos, len});
    pos += cut;
  }

  return chunks;
}

}  // namespace QrEncoding
