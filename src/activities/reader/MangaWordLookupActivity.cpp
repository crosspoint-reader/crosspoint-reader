#include "MangaWordLookupActivity.h"

#include <Arduino.h>
#include <DictIndex.h>
#include <FontCacheManager.h>
#include <Furigana.h>
#include <GfxRenderer.h>
#include <HalStorage.h>
#include <I18n.h>
#include <Logging.h>
#include <SdCardFontSystem.h>
#include <Utf8.h>
#include <WordLookup.h>

#include <algorithm>
#include <cstdint>

#include "BookStats.h"
#include "CrossPointSettings.h"
#include "DefinitionTextRenderer.h"
#include "DictSourceNames.h"
#include "DictionaryDefinitionActivity.h"
#include "HapticFeedback.h"
#include "JapaneseNestedLookup.h"
#include "MappedInputManager.h"
#include "ReaderUtils.h"
#include "components/DictionaryPanel.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "util/SentenceMining.h"

MangaWordLookupActivity::MangaWordLookupActivity(GfxRenderer& renderer, MappedInputManager& mappedInput,
                                                 const std::string& panelText, std::string scanCachePath,
                                                 const uint16_t pageIndex, const uint16_t panelIndex,
                                                 const int targetGlyph)
    : Activity("MangaWordLookup", renderer, mappedInput),
      targetGlyph(targetGlyph),
      scanCachePath(std::move(scanCachePath)),
      scanPage(pageIndex),
      scanPanel(panelIndex) {
  scan.initFromUtf8Text(panelText);
  initScanFromCacheOrBurst();
}

// A persisted scan for this exact text skips all scanning; otherwise start progressively.
void MangaWordLookupActivity::initScanFromCacheOrBurst() {
  heapCare.reclaimAtOpen(renderer, "MWLA");
  if (!scanCachePath.empty() && scan.tryLoadCache(scanCachePath, scanPage, scanPanel)) {
    return;
  }
  runInitialBurst();
}

// Progressive open: scan only far enough to find the FIRST selectable word; the rest of the
// text is mapped incrementally from loop(). Manga texts are short, so this usually completes
// in well under a second anyway -- the burst just guarantees a fast open on long combined text.
void MangaWordLookupActivity::runInitialBurst() {
  const uint32_t scanStart = millis();
  LOG_INF("MWLA", "progressive scan: %u characters", static_cast<unsigned>(scan.allGlyphs.size()));
  while (!scan.isDone() && scan.selectableGlyphs.empty() && millis() - scanStart < 1500) {
    heapCare.stepScan(renderer, scan, 50, "MWLA");
  }
  LOG_INF("MWLA", "progressive scan: first word after %u ms", millis() - scanStart);
}

void MangaWordLookupActivity::onEnter() {
  Activity::onEnter();
  // Heap telemetry for the word-lookup OOM crash hunt -- see EpubReaderWordLookupActivity.
  LOG_INF("MWLA", "onEnter heap: free=%u maxAlloc=%u", ESP.getFreeHeap(), ESP.getMaxAllocHeap());
  // A hold on the page names its own character, which beats both the remembered position and the
  // first match: the reader pointed at something.
  if (targetGlyph >= 0) {
    const int hit = selectableForGlyph(static_cast<size_t>(targetGlyph));
    if (hit >= 0) {
      cursorIndex = hit;
      performLookup();
      requestUpdate();
      return;
    }
  }
  // A scan-cache hit remembers the last cursor position for this exact panel/page text -- see
  // EpubReaderWordLookupActivity::onEnter().
  if (scan.restoredCursorIndex != WordSelectionScan::kNoRestoredCursor &&
      scan.restoredCursorIndex < scan.selectableGlyphs.size()) {
    cursorIndex = scan.restoredCursorIndex;
    performLookup();
    requestUpdate();
    return;
  }
  const int maxIdx = static_cast<int>(scan.selectableGlyphs.size()) - 1;
  for (cursorIndex = 0; cursorIndex <= maxIdx; cursorIndex++) {
    performLookup();
    if (hasResult || lowMemoryResult) break;  // a word that matched but could not load is not skipped
  }
  if (cursorIndex > maxIdx) cursorIndex = 0;
  requestUpdate();
}

int MangaWordLookupActivity::selectableForGlyph(const size_t glyph) {
  // Segmentation is sequential, so the word covering `glyph` is known once the scan has mapped a
  // word starting past it (or finished). A view's text is a few bubbles, so this is short --
  // moveCursor() scans ahead synchronously the same way.
  auto mappedPast = [&] { return !scan.selectToAllIdx.empty() && scan.selectToAllIdx.back() > glyph; };
  while (!scan.isDone() && !mappedPast()) heapCare.stepScan(renderer, scan, 50, "MWLA");

  int nearest = -1;
  size_t nearestDistance = SIZE_MAX;
  for (size_t i = 0; i < scan.selectToAllIdx.size(); i++) {
    const size_t start = scan.selectToAllIdx[i];
    const size_t span = std::max<size_t>(scan.selectableGlyphs[i].matchLen, 1);
    if (glyph >= start && glyph < start + span) return static_cast<int>(i);
    // A character no word covers (punctuation, a particle the dictionary skipped): the closest
    // word by position, preferring the one it ends -- the same snap the book panel makes.
    const size_t distance = glyph >= start + span ? glyph - (start + span - 1) : start - glyph;
    if (distance < nearestDistance) {
      nearestDistance = distance;
      nearest = static_cast<int>(i);
    }
  }
  return nearest;
}

void MangaWordLookupActivity::onExit() {
  LOG_INF("MWLA", "onExit heap: free=%u maxAlloc=%u", ESP.getFreeHeap(), ESP.getMaxAllocHeap());
  // Persist the current cursor position -- see EpubReaderWordLookupActivity::onExit().
  if (!scanCachePath.empty()) {
    scan.saveCache(scanCachePath, scanPage, scanPanel, static_cast<uint16_t>(cursorIndex));
  }
  // Return the dictionary cache memory (~30KB) to the pool -- see EpubReaderWordLookupActivity.
  DictIndex::releaseCaches();
  {
    RenderLock lock;
    sdFontSystem.releaseWordLookupFallback(renderer);
  }
  lookupCounter.flush(mining_.bookPath);
  Activity::onExit();
}

std::string MangaWordLookupActivity::miningSentence() const {
  if (cursorIndex < 0 || static_cast<size_t>(cursorIndex) >= scan.selectToAllIdx.size()) return {};
  const size_t start = scan.selectToAllIdx[static_cast<size_t>(cursorIndex)];
  const auto& glyphs = scan.allGlyphs;
  if (start >= glyphs.size()) return {};
  // One speech bubble is one paragraph of the OCR text: the sentence stays inside it.
  const uint32_t paragraph = glyphs[start].paragraphIndex;
  const size_t cap = sentencemining::MAX_SENTENCE_CODEPOINTS;
  size_t from = start;
  while (from > 0 && start - from < cap && glyphs[from - 1].paragraphIndex == paragraph) --from;
  std::string before;
  for (size_t i = from; i < start; ++i) WordSelectionScan::encodeUtf8(glyphs[i].codepoint, before);
  const size_t wordEnd = std::min(glyphs.size(), start + static_cast<size_t>(std::max(1, resultMatchLen)));
  std::string word;
  for (size_t i = start; i < wordEnd; ++i) WordSelectionScan::encodeUtf8(glyphs[i].codepoint, word);
  std::string after;
  for (size_t i = wordEnd; i < glyphs.size() && i - wordEnd < cap && glyphs[i].paragraphIndex == paragraph; ++i) {
    WordSelectionScan::encodeUtf8(glyphs[i].codepoint, after);
  }
  return sentencemining::sentenceHtml(before, word, after);
}

// The result as one panel entry, with the card a save from the panel writes.
bool MangaWordLookupActivity::resultEntries(std::vector<DictionaryDefinitionActivity::Entry>& out) {
  out.clear();
  if (!hasResult) return false;
  DictionaryDefinitionActivity::Entry entry;
  entry.headword = resultHeadword;
  entry.definition = std::move(resultDefinition);  // the panel shows it; a step looks the next word up anew
  entry.reading = resultReading;
  entry.grammar = resultGrammar;
  entry.definitionText = true;
  if (resultSource != nullptr) entry.kind = dictsource::kind(resultDict);
  const std::string_view label = dictionaryLabel() ? dictionaryLabel() : "";
  entry.dictName = std::string(label);
  auto& draft = entry.draft;
  draft.card.word = resultHeadword;
  draft.card.reading = DefinitionText::readingText(resultReading);
  if (furigana::matchesReading(resultFurigana, draft.card.reading)) draft.card.furigana = resultFurigana;
  draft.card.sentence = miningSentence();
  draft.card.book = mining_.bookTitle;
  draft.card.author = mining_.bookAuthor;
  draft.card.dictionary = std::string(label.substr(0, label.find(" | ")));
  // Filed under the comic's language. Folders converted before the tool recorded one are
  // Japanese manga, which is what they were made for.
  draft.language = sentencemining::languageForDictionary("", mining_.bookLanguage);
  if (draft.language.empty()) draft.language = sentencemining::JAPANESE;
  draft.bookPath = mining_.bookPath;
  out.reserve(1 + resultKanjiCount);
  out.push_back(std::move(entry));
  for (int i = 0; i < resultKanjiCount; i++) {
    DictionaryDefinitionActivity::Entry page;
    page.headword = resultKanji[i].character;
    page.definition = std::move(resultKanji[i].definition);
    DefinitionText::EntryMetadata metadata;
    DefinitionText::extractEntryMetadata(page.definition, page.headword, metadata);
    DefinitionText::formatEntryBody(page.definition, std::string(), metadata.grammar);
    page.reading = std::move(metadata.reading);
    page.definitionText = true;
    page.kind = dictsource::kind(DictIndex::DICT_KANJI);
    page.dictName = dictsource::name(DictIndex::DICT_KANJI);
    out.push_back(std::move(page));
  }
  resultKanjiCount = 0;  // moved into the panel, like the definition
  return true;
}

bool MangaWordLookupActivity::stepWord(void* ctx, const int direction,
                                       std::vector<DictionaryDefinitionActivity::Entry>& out) {
  auto* self = static_cast<MangaWordLookupActivity*>(ctx);
  const int from = self->cursorIndex;
  self->moveCursor(direction);
  // A word that could not be read (low memory) leaves the panel on the word it shows: so does
  // the cursor, or the next step would start from a word the reader never saw.
  if (!self->resultEntries(out)) {
    self->cursorIndex = from;
    return false;
  }
  return true;
}

// The page keeps being mapped while the panel is up, so the cursor can cycle and the scan cache
// gets written on exit.
bool MangaWordLookupActivity::scanTick(void* ctx) {
  auto* self = static_cast<MangaWordLookupActivity*>(ctx);
  if (!self->scan.isDone() && self->heapCare.stepScan(self->renderer, self->scan, 40, "MWLA"))
    DictIndex::logAndResetStats("progressive scan complete");
  return !self->scan.isDone();
}

// The entry opens in the shared definition panel; this activity keeps the page's word cursor
// behind it, which the panel steps through when it reads on past the entry.
void MangaWordLookupActivity::openPanel() {
  std::vector<DictionaryDefinitionActivity::Entry> entries;
  if (!resultEntries(entries)) return;
  auto panel = makeUniqueNoThrow<DictionaryDefinitionActivity>(renderer, mappedInput, std::move(entries));
  if (!panel) {
    LOG_ERR("MWLA", "OOM: definition panel");
    panelFailed = true;  // shown as low memory until Confirm retries
    requestUpdate();
    return;
  }
  panelOpen = true;
  panel->setHostTick({this, &MangaWordLookupActivity::scanTick});
  panel->setWordSteps({this, &MangaWordLookupActivity::stepWord});
  panel->setNestedLookup({nullptr, &japanese_nested::lookup});
  panel->setPageTurnReversed(pageTurnReversed);
  if (SETTINGS.vocabularyHistoryEnabled) panel->setVocabulary(vocabularyContext(mining_));
  // Back, a tap outside and the power click all return to the comic.
  startActivityForResult(std::move(panel), [this](const ActivityResult&) { finishCancelled(); });
}

void MangaWordLookupActivity::moveCursor(int delta) {
  // Moving past the last already-discovered word while the background scan is still running:
  // scan forward just enough to reveal the next one (see EpubReaderWordLookupActivity).
  if (delta > 0 && !scan.isDone() && cursorIndex + delta >= static_cast<int>(scan.selectableGlyphs.size())) {
    const size_t want = static_cast<size_t>(cursorIndex + delta) + 1;
    while (!scan.isDone() && scan.selectableGlyphs.size() < want) {
      heapCare.stepScan(renderer, scan, 50, "MWLA");
    }
  }
  if (scan.selectableGlyphs.empty()) return;
  const int maxIdx = static_cast<int>(scan.selectableGlyphs.size()) - 1;
  // scan.selectableGlyphs is already the pre-filtered list of positions buildSelectableGlyphs()
  // confirmed have a dictionary match -- every index in it is valid by construction. Same fix as
  // EpubReaderWordLookupActivity::moveCursor(): the previous retry-skip loop re-validated via a
  // fresh performLookup() and kept advancing past any position that didn't independently agree,
  // silently skipping entries ("every second entry is skipped" during navigation).
  int newIndex = cursorIndex + delta;
  if (scan.isDone()) {
    // Full text mapped -- cycle past the ends instead of dead-ending (see EPUB activity).
    if (newIndex < 0)
      newIndex = maxIdx;
    else if (newIndex > maxIdx)
      newIndex = 0;
  } else {
    if (newIndex < 0) newIndex = 0;
    if (newIndex > maxIdx) newIndex = maxIdx;
  }
  cursorIndex = newIndex;
  performLookup();
}

std::string MangaWordLookupActivity::buildLookupText(size_t startIdx) const {
  std::string text;
  if (startIdx >= scan.selectToAllIdx.size()) return text;

  const size_t allStart = scan.selectToAllIdx[startIdx];
  // One speech bubble is one paragraph: a lookup never runs into the next bubble.
  const uint32_t paraIdx = scan.allGlyphs[allStart].paragraphIndex;
  int charCount = 0;
  const int limit = scan.lookupCharLimit(startIdx);
  for (size_t i = allStart; i < scan.allGlyphs.size() && charCount < limit; i++) {
    if (scan.allGlyphs[i].paragraphIndex != paraIdx) break;
    WordSelectionScan::encodeUtf8(scan.allGlyphs[i].codepoint, text);
    charCount++;
  }
  return text;
}

void MangaWordLookupActivity::performLookup() {
  // Serialize against the render task, which reads the result strings concurrently -- see
  // EpubReaderWordLookupActivity::performLookup() for the confirmed tear/abort.
  RenderLock lock;
  japanese_lookup::HeapCare::releaseBeforeRead(renderer);
  // Render shows "Loading..." instead of "No match found" while this runs (fast navigation).
  lookupInFlight = true;
  DictIndex::consumeHeapLimited();  // drop any stale flag from an earlier lookup
  performLookupImpl();
  // A definition found and then dropped for want of heap is not an answer: see the book lookup.
  lowMemoryResult = false;
  if (japanese_lookup::HeapCare::entryDropped(hasResult, resultDefinition)) {
    japanese_lookup::HeapCare::releaseAfterDrop(renderer, "MWLA");
    performLookupImpl();
    lowMemoryResult = japanese_lookup::HeapCare::entryDropped(hasResult, resultDefinition);
    if (lowMemoryResult) {
      LOG_ERR("MWLA", "Definition still unloadable after reclaim (maxAlloc=%u)", ESP.getMaxAllocHeap());
      hasResult = false;  // shown as low memory, not as an empty entry
    }
  }
  if (hasResult) lookupCounter.count(resultHeadword);
  lookupInFlight = false;
}

void MangaWordLookupActivity::performLookupImpl() {
  // A tapped word shows both its vocab and grammar entries; stepping through the panel word by
  // word keeps one entry each.
  const bool tapLookup = targetGlyph >= 0;
  // The grammar entry shown after the main result: the word's own, or a longer pattern found
  // around the cursor, which wins.
  int bestGramLen = 0;
  std::string bestGramHw, bestGramDef;
  hasResult = false;
  resultHeadword.clear();
  resultSource = nullptr;
  resultDict = 0;
  resultDefinition.clear();
  resultReading.clear();
  resultFurigana.clear();
  resultGrammar.clear();
  resultDictionaryLabel.clear();
  resultKanjiCount = 0;
  resultMatchLen = 0;

  std::string text = buildLookupText(static_cast<size_t>(cursorIndex));
  if (text.empty()) return;

  // A number is selected together with its counter (360度, ３人) -- the scan's selectable entry
  // starts at the digits -- but the dictionary knows the counter, not "360度". Look up what
  // follows the digits and show the digits as a prefix, as the book panel does. Without this every
  // number-plus-counter word in manga answered "No match found".
  const std::string digitPrefix = japanese_lookup::splitDigitPrefix(text);

  WordLookupResult result;
  if (WordLookup::lookup(text, 0, result)) {
    WordSelectionScan::stripTrailingParticle(text, result);
    hasResult = true;
    resultHeadword = digitPrefix + result.entry.headword;
    resultDefinition = std::move(result.entry.definition);
    DefinitionText::EntryMetadata metadata;
    DefinitionText::extractEntryMetadata(resultDefinition, resultHeadword, metadata);
    resultReading = std::move(metadata.reading);
    resultFurigana = std::move(metadata.furigana);
    resultGrammar = std::move(metadata.grammar);
    resultDict = result.entry.sourceDict;
    resultSource = dictsource::name(resultDict);
    resultDictionaryLabel = std::move(metadata.source);

    resultMatchLen = japanese_lookup::charCount(text, result.matchLength);

    // A short hiragana match (こと, もの, よう): its grammar entry is the one meant.
    std::string gramHeadword, gramDefinition;
    if (japanese_lookup::shortHiraganaGrammar(text, result.matchLength, resultHeadword, gramHeadword, gramDefinition)) {
      if (tapLookup) {
        // Opened on a tapped word: show its grammar entry after the vocab one, not instead of it.
        bestGramLen = resultMatchLen;
        bestGramHw = std::move(gramHeadword);
        bestGramDef = std::move(gramDefinition);
      } else {
        // Stepping through every word of the panel: one entry per word keeps that quick.
        resultDefinition = std::move(gramDefinition);
        DefinitionText::EntryMetadata grammarMetadata;
        DefinitionText::extractEntryMetadata(resultDefinition, resultHeadword, grammarMetadata);
        resultReading = std::move(grammarMetadata.reading);
        resultFurigana = std::move(grammarMetadata.furigana);
        resultGrammar = std::move(grammarMetadata.grammar);
        resultDictionaryLabel = std::move(grammarMetadata.source);
        resultDict = DictIndex::DICT_GRAMMAR;
        resultSource = dictsource::name(resultDict);
      }
    }
  }

  // A grammar pattern around the cursor, inside this speech bubble. Stepping word by word, the
  // word's own grammar entry is left out (it replaced the vocab one above).
  if (cursorIndex < static_cast<int>(scan.selectToAllIdx.size())) {
    japanese_lookup::grammarAround(scan, scan.selectToAllIdx[cursorIndex], tapLookup ? nullptr : &resultHeadword,
                                   bestGramLen, bestGramHw, bestGramDef, "MWLA");
  }
  if (bestGramLen > 0) japanese_lookup::appendGrammar(resultDefinition, bestGramHw, bestGramDef, "MWLA");

  DefinitionText::formatEntryBody(resultDefinition,
                                  resultDict == DictIndex::DICT_GRAMMAR ? resultHeadword : std::string(), resultGrammar,
                                  resultDict == DictIndex::DICT_NAMES);
  if (hasResult) resultKanjiCount = kanjipages::collect(resultHeadword, resultKanji);
  requestUpdate();
}

void MangaWordLookupActivity::loop() {
  // Until a word is found: the page is still being mapped. Back leaves; Confirm or the side button
  // bound to Word Lookup looks the word up again (no match, or a lookup the heap refused).
  if (mappedInput.wasReleased(MappedInputManager::Button::Back) || ReaderUtils::wordLookupPowerClick(mappedInput)) {
    finishCancelled();
    return;
  }
  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm) || ReaderUtils::wordLookupSideToggle(mappedInput)) {
    panelFailed = false;
    performLookup();
    requestUpdate();
    return;
  }
  // Progressive background scan + one-time result persistence -- same structure as
  // EpubReaderWordLookupActivity::loop(), see there for the full rationale.
  if (!scan.isDone()) {
    const bool done = heapCare.stepScan(renderer, scan, 40, "MWLA");
    // Not after low memory: each retry releases all fonts. Confirm retries instead.
    if (!hasResult && !lowMemoryResult && !scan.selectableGlyphs.empty()) {
      performLookup();
      requestUpdate();
    }
    if (done) {
      DictIndex::logAndResetStats("progressive scan complete");
      requestUpdate();
    }
  }
  if (hasResult && !panelOpen && !panelFailed) openPanel();
}

// Shown only until the first word is found: the entry itself opens in the definition panel.
void MangaWordLookupActivity::render(RenderLock&&) {
  // A found word opens in the panel on the next tick; drawing this placeholder first flashed an
  // empty "No match found" panel for one refresh.
  if (hasResult && !panelFailed) return;
  const auto layout = DictionaryPanel::draw(renderer, "", nullptr, nullptr, nullptr, false, false);
  const bool stillWorking = lookupInFlight || !scan.isDone();
  UITheme::drawCenteredText(renderer, layout.body, UI_12_FONT_ID, layout.body.y + layout.body.height / 2,
                            stillWorking                     ? tr(STR_LOADING)
                            : panelFailed || lowMemoryResult ? tr(STR_LOW_MEMORY_RETRY)
                                                             : tr(STR_NO_MATCH),
                            true);
  const auto labels = mappedInput.mapLabels(tr(STR_BACK), stillWorking ? "" : tr(STR_SELECT), "", "");
  DictionaryPanel::clearButtonHints(renderer);
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  // FAST only: the framebuffer holds just the page's BW plane, so a full refresh would flash the
  // whole manga page; a FAST wave drives only the panel's pixels.
  renderer.displayBuffer(HalDisplay::FAST_REFRESH);
}
