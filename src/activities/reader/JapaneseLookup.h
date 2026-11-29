#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

class GfxRenderer;
class WordSelectionScan;

// The Japanese word lookup that the book and the manga lookup share: memory handling around the
// scan and the dictionary reads, and the steps that turn a matched word into its entry.
namespace japanese_lookup {

// Called when HeapCare restarts a scan, under the same render lock.
struct RestartHook {
  void* ctx = nullptr;
  void (*fn)(void*) = nullptr;
};

// Font memory for one lookup session. Both lookups render definitions while they scan and read
// the dictionary, and the three need the heap at different moments.
class HeapCare {
 public:
  // At open: release the font caches when they cap the largest free block. A release that frees
  // nothing contiguous is not tried again this session.
  void reclaimAtOpen(GfxRenderer& renderer, const char* tag);

  // One scan slice. Releases fonts before the slice when the heap is low, and once per session
  // rescans a scan that low heap cut short. `onRestart` runs under the same render lock as the
  // restart, for state the caller derives from the scan.
  bool stepScan(GfxRenderer& renderer, WordSelectionScan& scan, uint32_t budgetMs, const char* tag,
                RestartHook onRestart = {});

  // Before a dictionary read, with the render lock held: hand back the decompressor's buffers.
  static void releaseBeforeRead(GfxRenderer& renderer);

  // After a lookup: true when the dictionary dropped a found entry for want of heap. The caller
  // then releases all font memory (releaseAfterDrop) and looks up once more.
  static bool entryDropped(bool hasResult, const std::string& definition);
  static void releaseAfterDrop(GfxRenderer& renderer, const char* tag);

 private:
  bool reclaimIsFutile = false;
  bool scanHealAttempted = false;
  bool reclaim(GfxRenderer& renderer, const char* tag, const char* when);
};

// Splits a leading number (ASCII or fullwidth digits) off `text` and returns it, so the counter
// after it is what gets looked up (2年, ３人). Empty, and `text` unchanged, when there is no number
// or nothing follows it.
std::string splitDigitPrefix(std::string& text);

// Characters in the first `bytes` bytes of `text`.
int charCount(const std::string& text, size_t bytes);

// The grammar entry for a short all-hiragana match (こと, もの, よう): the vocabulary dictionary's
// entry for those is rarely the one meant. False when the match is longer than 3 characters, not
// all hiragana, or has no grammar entry.
bool shortHiraganaGrammar(const std::string& text, size_t matchBytes, const std::string& headword,
                          std::string& outHeadword, std::string& outDefinition);

// The longest grammar pattern starting up to 3 characters before glyph `allStart`, inside its
// paragraph. Replaces outHeadword/outDefinition and raises bestLen only when longer than bestLen.
// An entry whose headword is *skipHeadword is not taken (nullptr: none is skipped).
void grammarAround(const WordSelectionScan& scan, size_t allStart, const std::string* skipHeadword, int& bestLen,
                   std::string& outHeadword, std::string& outDefinition, const char* tag);

// Appends a grammar entry to a definition, when the merged text fits in the heap.
void appendGrammar(std::string& definition, const std::string& grammarHeadword, const std::string& grammarDefinition,
                   const char* tag);

}  // namespace japanese_lookup
