#include "LiangHyphenation.h"

#include <Utf8.h>

#include <algorithm>
#include <cstring>
#include <vector>

#include "generated/shared-patterns.h"

/*
 * Liang hyphenation pipeline overview (Typst-style binary trie variant)
 * --------------------------------------------------------------------
 * 1.  Input normalization (buildAugmentedWord)
 *     - Accepts a vector of CodepointInfo structs emitted by the EPUB text
 *       parser. Each codepoint is validated with LiangWordConfig::isLetter so
 *       we abort early on digits, punctuation, etc. If the word is valid we
 *       build an "augmented" byte sequence: leading '.', lowercase UTF-8 bytes
 *       for every letter, then a trailing '.'. While doing this we capture the
 *       UTF-8 byte offset for each character and a reverse lookup table that
 *       maps UTF-8 byte indexes back to codepoint indexes. This lets the rest
 *       of the algorithm stay byte-oriented (matching the serialized automaton)
 *       while still emitting hyphen positions in codepoint space.
 *
 * 2.  Shared pattern table
 *     - The patterns of all languages are one automaton in flash, with equal
 *       parts stored once. scripts/share_hyphenation.py generates it from
 *       Typst's binary tries and describes the format. The first two bytes of
 *       a match use direct lookup tables, later bytes walk the nodes in place.
 *
 * 3.  Pattern application
 *     - We walk the augmented bytes left-to-right. For each starting byte we
 *       stream transitions through the table, terminating when a transition
 *       fails. Whenever a node exposes level data we expand the packed
 *       "dist+level" bytes: `dist` is the delta (in UTF-8 bytes) from the
 *       starting cursor and `level` is the Liang priority digit. Using the
 *       byte→codepoint lookup we mark the corresponding index in `scores`.
 *       Scores are only updated if the new level is higher, mirroring Liang's
 *       "max digit wins" rule.
 *
 * 4.  Output filtering
 *     - collectBreakIndexes converts odd-valued score entries back to codepoint
 *       break positions while enforcing `minPrefix`/`minSuffix` constraints from
 *       LiangWordConfig. The caller (language-specific hyphenators) can then
 *       translate these indexes into renderer glyph offsets, page layout data,
 *       etc.
 *
 * Keeping the entire algorithm small and deterministic is critical on the
 * ESP32-C3: we avoid recursion, dynamic allocations per node, or copying the
 * patterns. All lookups stay within the generated table, which lives in flash, and
 * the working buffers (augmented bytes/scores) scale with the word length rather
 * than the pattern corpus.
 *
 * Memory design note (heap fragmentation avoidance)
 * --------------------------------------------------
 * AugmentedWord previously held three std::vector<> members that were heap-
 * allocated and freed for every word during layout. For a German-language section
 * with hundreds of words, these thousands of small alloc/free cycles fragment
 * the heap enough to prevent large contiguous allocations (e.g. a 32 KB inflate
 * ring buffer) even when total free memory is sufficient.
 *
 * The fix replaces those vectors with fixed-size C arrays sized for the longest
 * plausible word. The longest known German word is ~63 codepoints; with up to
 * 2 UTF-8 bytes per German letter + 2 sentinel dots = 128 bytes. MAX_WORD_BYTES=160
 * and MAX_WORD_CHARS=70 give comfortable headroom. Words exceeding these limits
 * are silently skipped (no hyphenation), which is acceptable for correctness.
 * The struct lives on the render-task stack (8 KB) so no permanent DRAM is wasted.
 */

namespace {

// Upper bounds for the fixed word buffers. Sized for German (longest known word
// ≈63 codepoints × 2 UTF-8 bytes + 2 sentinel dots = 128 bytes). Words that
// exceed these limits are skipped rather than heap-allocated.
static constexpr size_t MAX_WORD_BYTES = 160;  // max UTF-8 bytes in augmented word
static constexpr size_t MAX_WORD_CHARS = 70;   // max codepoints + 2 sentinel dots

struct AugmentedWord {
  uint8_t bytes[MAX_WORD_BYTES];
  size_t charByteOffsets[MAX_WORD_CHARS];
  int32_t byteToCharIndex[MAX_WORD_BYTES];
  size_t byteLen = 0;
  size_t charCount_ = 0;
};

// Encode a single Unicode codepoint into UTF-8 and append to word.bytes[].
// Returns the number of bytes written, or 0 if the codepoint is invalid or the
// buffer would overflow. Surrogates (0xD800–0xDFFF) and values above 0x10FFFF
// are not valid Unicode scalar values and are rejected.
size_t encodeUtf8(uint32_t cp, AugmentedWord& word) {
  if ((cp >= 0xD800u && cp <= 0xDFFFu) || cp > 0x10FFFFu) {
    return 0;
  }

  uint8_t encoded[4];
  size_t len = 0;

  if (cp <= 0x7Fu) {
    encoded[len++] = static_cast<uint8_t>(cp);
  } else if (cp <= 0x7FFu) {
    encoded[len++] = static_cast<uint8_t>(0xC0u | ((cp >> 6) & 0x1Fu));
    encoded[len++] = static_cast<uint8_t>(0x80u | (cp & 0x3Fu));
  } else if (cp <= 0xFFFFu) {
    encoded[len++] = static_cast<uint8_t>(0xE0u | ((cp >> 12) & 0x0Fu));
    encoded[len++] = static_cast<uint8_t>(0x80u | ((cp >> 6) & 0x3Fu));
    encoded[len++] = static_cast<uint8_t>(0x80u | (cp & 0x3Fu));
  } else {
    encoded[len++] = static_cast<uint8_t>(0xF0u | ((cp >> 18) & 0x07u));
    encoded[len++] = static_cast<uint8_t>(0x80u | ((cp >> 12) & 0x3Fu));
    encoded[len++] = static_cast<uint8_t>(0x80u | ((cp >> 6) & 0x3Fu));
    encoded[len++] = static_cast<uint8_t>(0x80u | (cp & 0x3Fu));
  }

  if (word.byteLen + len > MAX_WORD_BYTES) {
    return 0;  // overflow: word too long for fixed buffer, skip hyphenation
  }
  for (size_t i = 0; i < len; ++i) {
    word.bytes[word.byteLen++] = encoded[i];
  }
  return len;
}

// Build the dotted, lowercase UTF-8 representation plus lookup tables into `word`.
// Returns false if the word should be skipped (empty, non-letter, or too long).
bool buildAugmentedWord(AugmentedWord& word, const std::vector<CodepointInfo>& cps, const LiangWordConfig& config) {
  word.byteLen = 0;
  word.charCount_ = 0;

  if (cps.empty()) {
    return false;
  }

  // Leading sentinel '.'
  word.charByteOffsets[word.charCount_++] = 0;
  word.bytes[word.byteLen++] = '.';

  for (const auto& info : cps) {
    if (!config.isLetter(info.value)) {
      word.byteLen = 0;
      word.charCount_ = 0;
      return false;
    }
    // Reserve one slot for the trailing sentinel and check byte headroom.
    if (word.charCount_ >= MAX_WORD_CHARS - 1) {
      word.byteLen = 0;
      word.charCount_ = 0;
      return false;  // word too long
    }
    word.charByteOffsets[word.charCount_++] = word.byteLen;
    if (encodeUtf8(utf8ToLower(info.value), word) == 0) {
      word.byteLen = 0;
      word.charCount_ = 0;
      return false;  // byte buffer overflow
    }
  }

  // Trailing sentinel '.'
  if (word.charCount_ >= MAX_WORD_CHARS || word.byteLen >= MAX_WORD_BYTES) {
    word.byteLen = 0;
    word.charCount_ = 0;
    return false;
  }
  word.charByteOffsets[word.charCount_++] = word.byteLen;
  word.bytes[word.byteLen++] = '.';

  // Build byte→char reverse index: -1 for mid-codepoint bytes, char index for start bytes.
  for (size_t i = 0; i < word.byteLen; ++i) {
    word.byteToCharIndex[i] = -1;
  }
  for (size_t i = 0; i < word.charCount_; ++i) {
    const size_t offset = word.charByteOffsets[i];
    if (offset < word.byteLen) {
      word.byteToCharIndex[offset] = static_cast<int32_t>(i);
    }
  }

  return true;
}

struct Node {
  const uint8_t* data;

  bool single() const { return *data >= 192; }
  size_t levelCount() const { return single() ? 0 : *data >> 5; }
  const uint8_t* levels() const { return data + 1; }
};

constexpr unsigned targetBytes(const uint8_t tag) { return 1 + (tag >= 192) + (tag >= 252); }

// `p` points at a target.
Node readTarget(const uint8_t* p) {
  const uint8_t tag = *p++;
  if (tag < 128) return {hyphenation::nodes + hyphenation::commonNodes[tag]};
  if (tag < 192) return {p + (tag - 128)};
  if (tag < 252) return {p + 1 + (tag - 192) * 256u + p[0]};
  return {p + 2 + (tag - 252) * 65536u + p[0] * 256u + p[1]};
}

// Follows one byte. Returns false if no pattern continues with it.
bool advance(Node& node, const uint8_t byte) {
  if (node.single()) {
    if (hyphenation::singleChildBytes[*node.data - 192] != byte) return false;
    ++node.data;
    return true;
  }
  const uint8_t* p = node.levels() + node.levelCount();
  const unsigned children = *node.data & 31;
  if (children >= 4) {
    const auto* match = static_cast<const uint8_t*>(memchr(p, byte, children));
    if (!match) return false;
    const unsigned index = match - p;
    p += children;
    for (unsigned i = 0; i < index; ++i) p += targetBytes(*p);
    node = readTarget(p);
    return true;
  }
  for (unsigned i = 0; i < children && *p <= byte; ++i) {
    if (*p++ == byte) {
      node = readTarget(p);
      return true;
    }
    p += targetBytes(*p);
  }
  return false;
}

// Converts odd score positions back into codepoint indexes, honoring min prefix/suffix constraints.
// Each break corresponds to scores[breakIndex + 1] because of the leading '.' sentinel.
// Convert odd score entries into hyphen positions while honoring prefix/suffix limits.
std::vector<size_t> collectBreakIndexes(const std::vector<CodepointInfo>& cps, const uint8_t* scores,
                                        const size_t scoresSize, const size_t minPrefix, const size_t minSuffix) {
  std::vector<size_t> indexes;
  const size_t cpCount = cps.size();
  if (cpCount < 2) {
    return indexes;
  }

  for (size_t breakIndex = 1; breakIndex < cpCount; ++breakIndex) {
    if (breakIndex < minPrefix) {
      continue;
    }

    const size_t suffixCount = cpCount - breakIndex;
    if (suffixCount < minSuffix) {
      continue;
    }

    const size_t scoreIdx = breakIndex + 1;
    if (scoreIdx >= scoresSize) {
      break;
    }
    if ((scores[scoreIdx] & 1u) == 0) {
      continue;
    }
    indexes.push_back(breakIndex);
  }

  return indexes;
}

}  // namespace

// Entry point that runs the full Liang pipeline for a single word.
std::vector<size_t> liangBreakIndexes(const std::vector<CodepointInfo>& cps, const SharedHyphenationPatterns& patterns,
                                      const LiangWordConfig& config) {
  // AugmentedWord uses fixed-size C arrays (no heap allocation) to avoid
  // fragmenting the heap across hundreds of words during page layout.
  AugmentedWord augmented;
  if (!buildAugmentedWord(augmented, cps, config)) {
    return {};
  }

  // Liang scores: one entry per augmented char (leading/trailing dots included).
  // Stack-allocated to avoid heap fragmentation (see memory design note above).
  uint8_t scores[MAX_WORD_CHARS];
  for (size_t i = 0; i < augmented.charCount_; ++i) {
    scores[i] = 0;
  }

  // Each packed byte stores the byte-distance delta and the Liang level digit.
  const auto apply = [&](const Node node, const size_t byteStart) {
    size_t splitByte = byteStart;
    const uint8_t* levels = node.levels();
    for (size_t i = 0; i < node.levelCount(); ++i) {
      splitByte += levels[i] / 10;
      const uint8_t level = levels[i] % 10;
      if (splitByte >= augmented.byteLen) break;

      const int32_t boundary = augmented.byteToCharIndex[splitByte];
      // Skip mid-codepoint bytes and splits that land in the leading/trailing sentinels.
      if (boundary < 2 || boundary + 2 > static_cast<int32_t>(augmented.charCount_)) continue;
      scores[boundary] = std::max(scores[boundary], level);
    }
  };

  // Walk every starting character position and stream bytes through the table.
  const uint32_t* firstNodes = hyphenation::firstNodes + patterns.row;
  const uint8_t* secondIndex = hyphenation::secondIndex + patterns.row;
  for (size_t charStart = 0; charStart < augmented.charCount_; ++charStart) {
    const size_t byteStart = augmented.charByteOffsets[charStart];
    const uint32_t first = firstNodes[hyphenation::byteIndex[augmented.bytes[byteStart]]];
    if (first == hyphenation::NONE) continue;
    apply({hyphenation::nodes + (first & ((1u << hyphenation::NODE_BITS) - 1))}, byteStart);

    size_t cursor = byteStart + 1;
    if (cursor >= augmented.byteLen) continue;
    const uint32_t second = hyphenation::secondNodes[(first >> hyphenation::NODE_BITS) +
                                                     secondIndex[hyphenation::byteIndex[augmented.bytes[cursor]]]];
    if (second == hyphenation::NONE) continue;
    Node node{hyphenation::nodes + second};
    do {
      apply(node, byteStart);
    } while (++cursor < augmented.byteLen && advance(node, augmented.bytes[cursor]));
  }

  return collectBreakIndexes(cps, scores, augmented.charCount_, config.minPrefix, config.minSuffix);
}
