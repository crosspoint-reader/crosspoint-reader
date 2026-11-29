#pragma once

#include <GfxRenderer.h>

#include <cstdint>
#include <string>
#include <vector>

#include "DefinitionTextRenderer.h"
#include "DictionaryDefinitionActivity.h"
#include "JapaneseLookup.h"
#include "JapaneseNestedLookup.h"
#include "KanjiPages.h"
#include "WordSelectionScan.h"
#include "activities/Activity.h"
#include "components/DictionaryPanel.h"
#include "util/LookupCounter.h"
#include "util/SentenceMining.h"

struct Rect;

class MangaWordLookupActivity final : public Activity {
 public:
  // Progressive open, same engine as EpubReaderWordLookupActivity (see WordSelectionScan): the
  // constructor only scans far enough to show the first word; the rest of the text is mapped in
  // the background from loop(). When scanCachePath is given, a completed scan is persisted there
  // keyed by (pageIndex, panelIndex) and re-opening the same unchanged text skips scanning.
  // targetGlyph: a character of panelText (codepoint index, line breaks not counted) that a hold on
  // the page landed on. The lookup opens on the word covering it -- or the nearest word -- instead
  // of the first match or the remembered position. -1 when opened from the menu or a key.
  explicit MangaWordLookupActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, const std::string& panelText,
                                   std::string scanCachePath = "", uint16_t pageIndex = 0, uint16_t panelIndex = 0,
                                   int targetGlyph = -1);

  // The book, so a looked-up word can be saved for sentence mining (the sentence is the bubble's).
  void setMiningContext(sentencemining::BookContext context) { mining_ = std::move(context); }

  // The book behind the panel reverses its page turns (Reversed Page Turn in a vertical book).
  void setPageTurnReversed(const bool reversed) { pageTurnReversed = reversed; }
  void onEnter() override;
  bool closeOverPage() override {
    finishCancelled();
    return true;
  }
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;
  // Full CPU + fast main-loop ticks while the progressive scan runs (see EpubReaderWordLookupActivity).
  bool skipLoopDelay() override { return !scan.isDone(); }

 private:
  bool pageTurnReversed = false;
  // The definition panel is open over this activity, which keeps the page's word cursor.
  bool panelOpen = false;
  bool panelFailed = false;  // the panel could not be allocated: low memory until Confirm retries
  // The last lookup found an entry but could not load it, even after a font release.
  bool lowMemoryResult = false;
  japanese_lookup::HeapCare heapCare;
  void openPanel();
  static bool scanTick(void* ctx);
  bool resultEntries(std::vector<DictionaryDefinitionActivity::Entry>& out);
  static bool stepWord(void* ctx, int direction, std::vector<DictionaryDefinitionActivity::Entry>& out);
  WordSelectionScan scan;

  int cursorIndex = 0;
  int targetGlyph = -1;
  // Selectable word covering targetGlyph, else the one whose start is nearest; -1 when the text
  // has none. Scans ahead as far as needed first.
  int selectableForGlyph(size_t glyph);

  bool hasResult = false;
  std::string resultHeadword;
  std::string resultDefinition;
  std::string resultReading;
  std::string resultFurigana;  // the dictionary's per-kanji reading (Anki syntax), if any
  std::string resultGrammar;
  int resultMatchLen = 0;
  // The kanji dictionary's pages for the word, shown after its entry.
  std::array<kanjipages::Page, kanjipages::kMaxPages> resultKanji;
  int resultKanjiCount = 0;

  // Scan-result persistence (empty path = disabled).
  std::string scanCachePath;
  uint16_t scanPage = 0;
  uint16_t scanPanel = 0;

  void initScanFromCacheOrBurst();
  void runInitialBurst();
  void moveCursor(int delta);
  // Sentence mining: the shown entry is saved with the sentence from its speech bubble.
  sentencemining::BookContext mining_;
  LookupCounter lookupCounter;  // distinct headwords shown, for the book's stats
  std::string miningSentence() const;
  void performLookup();
  void performLookupImpl();
  // True while performLookup() executes; render() shows "Loading..." instead of "No match found".
  bool lookupInFlight = false;
  std::string buildLookupText(size_t startIdx) const;

  // Which dictionary the shown entry came from, for the panel footer. Literals, not tr()
  // strings: these are the dictionaries' own names. Null until a lookup lands.
  const char* resultSource = nullptr;
  uint8_t resultDict = 0;  // DictIndex::DICT_* slot the entry came from (0 = none)
  std::string resultDictionaryLabel;
  const char* dictionaryLabel() const {
    return resultDictionaryLabel.empty() ? resultSource : resultDictionaryLabel.c_str();
  }
};
