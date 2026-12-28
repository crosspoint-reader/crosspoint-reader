#include "LiangHyphenation.h"

#include <Utf8.h>

#include <algorithm>
#include <vector>

#include "generated/shared-patterns.h"

namespace {

// The word includes two boundary dots. One symbol per codepoint keeps the hot path off the heap.
constexpr size_t MAX_WORD_CHARS = 70;

uint8_t symbolFor(const uint32_t cp) {
  return cp < sizeof(hyphenation::symbol) ? hyphenation::symbol[cp] : hyphenation::UNKNOWN;
}

// The generator checks every transition and all sparse row misses before writing the header.
struct Node {
  const uint8_t* data;

  bool single() const { return *data >= 128; }
  bool extended() const { return (*data >> 5) == 3; }
  unsigned levelCount() const {
    if (single()) return 0;
    return extended() ? data[1] : *data >> 5;
  }
  const uint8_t* levels() const { return data + 1 + extended(); }
};

// Target tags encode a common node or a relative offset. See scripts/share_hyphenation.py.
constexpr unsigned targetBytes(const uint8_t tag) { return 1 + (tag >= 192) + (tag >= 252); }

Node readTarget(const uint8_t* p) {
  const uint8_t tag = *p++;
  if (tag < 128) return {hyphenation::nodes + hyphenation::commonNodes[tag]};
  if (tag < 192) return {p + (tag - 128)};
  if (tag < 224) return {p + 1 + (tag - 192) * 256u + p[0]};
  if (tag < 252) return {hyphenation::nodes + sizeof(hyphenation::nodes) - (tag - 224) * 256u - p[0]};
  return {p + 2 + (tag - 252) * 65536u + p[0] * 256u + p[1]};
}

bool advance(Node& node, const uint8_t symbol) {
  if (node.single()) {
    const uint8_t tag = *node.data;
    if (hyphenation::singleChildSymbols[tag & 63] != symbol) return false;
    node = tag >= 192 ? Node{node.data + 1} : readTarget(node.data + 1);
    return true;
  }

  const uint8_t* p = node.levels() + node.levelCount();
  unsigned left = *node.data & 31;
  if (left == 31) left = *p++;
  for (; left; --left) {
    const uint8_t label = *p++;
    if (hyphenation::labels[label] != symbol) {
      if (label < hyphenation::PAIR) p += targetBytes(*p);
      continue;
    }
    if (label < hyphenation::PAIR) {
      node = readTarget(p);
    } else {
      const unsigned target = hyphenation::pairs[label - hyphenation::PAIR];
      node.data = target == hyphenation::NONE ? p : hyphenation::nodes + target;
    }
    return true;
  }
  return false;
}

// A slot belongs to this row only if its stored column matches the input.
bool secondSymbol(Node& node, const unsigned column) {
  if (column == 63) return false;
  const auto* base = node.levels() + node.levelCount();
  const unsigned index = base[0] + 256u * base[1] + column;
  const auto* slot = hyphenation::secondNodes + 3 * index;
  if ((slot[0] & 63) != column) return false;
  const unsigned value = slot[0] | (slot[1] << 8) | (slot[2] << 16);
  node.data = hyphenation::nodes + (value >> 6);
  return true;
}

// Converts odd score positions back into codepoint indexes, honoring min prefix/suffix constraints.
// Each break corresponds to scores[breakIndex + 1] because of the leading '.' sentinel.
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
  if (cps.empty() || cps.size() > MAX_WORD_CHARS - 2) return {};
  const size_t length = cps.size() + 2;
  uint8_t word[MAX_WORD_CHARS];
  word[0] = word[length - 1] = symbolFor('.');
  for (size_t i = 0; i < cps.size(); ++i) {
    if (!config.isLetter(cps[i].value)) return {};
    word[i + 1] = symbolFor(utf8ToLower(cps[i].value));
  }

  // Levels are stored in characters. Each pattern contributes the maximum priority at each split.
  uint8_t scores[MAX_WORD_CHARS]{};
  const auto apply = [&](const Node node, size_t boundary) {
    const uint8_t* levels = node.levels();
    const unsigned count = node.levelCount();
    for (unsigned i = 0; i < count; ++i) {
      boundary += levels[i] / 10;
      if (boundary < 2 || boundary + 2 > length) continue;
      const uint8_t level = levels[i] % 10;
      scores[boundary] = std::max(scores[boundary], level);
    }
  };

  // The first two symbols use direct tables. Later ones walk the shared nodes in flash.
  const auto* firstNodes = hyphenation::firstNodes + patterns.row;
  const auto* secondIndex = hyphenation::secondIndex + patterns.row;
  for (size_t start = 0; start < length; ++start) {
    const uint16_t first = firstNodes[word[start]];
    if (first == UINT16_MAX) continue;
    Node node{hyphenation::heads + first};
    apply(node, start);

    size_t cursor = start + 1;
    if (cursor >= length || !secondSymbol(node, secondIndex[word[cursor]])) continue;
    do {
      apply(node, start);
    } while (++cursor < length && advance(node, word[cursor]));
  }
  return collectBreakIndexes(cps, scores, length, config.minPrefix, config.minSuffix);
}
