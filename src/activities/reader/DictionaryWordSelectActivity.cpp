#include "DictionaryWordSelectActivity.h"

#include <FontCacheManager.h>
#include <GfxRenderer.h>
#include <Memory.h>
#include <Utf8.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <algorithm>
#include <cctype>
#include <climits>
#include <cstdint>
#include <cstdlib>

#include "BookStats.h"
#include "CrossPointSettings.h"
#include "DictionaryDefinitionActivity.h"
#include "HapticFeedback.h"
#include "ReaderUtils.h"
#include "WordSelectionScan.h"
#include "components/UITheme.h"

namespace {

constexpr unsigned long POPUP_DURATION_MS = 1500;

// A token is selectable when it has an ASCII alphanumeric or a non-ASCII
// codepoint outside U+2000-U+206F (dashes, bullets and other General
// Punctuation that appear as standalone tokens are not words).
bool isSelectableToken(const char* text) {
  for (const uint8_t* p = reinterpret_cast<const uint8_t*>(text); *p != 0; p++) {
    if (*p < 0x80) {
      if (std::isalnum(*p)) return true;
    } else if (*p == 0xE2 && (p[1] == 0x80 || p[1] == 0x81)) {
      if (p[2] == 0) break;  // truncated sequence: skipping would step past the NUL
      p += 2;                // skip the 3-byte General Punctuation codepoint
    } else {
      return true;
    }
  }
  return false;
}

void indexBuildYield(void*) { vTaskDelay(1); }

// Separates the words of a selection: ASCII spaces and punctuation other than the apostrophe and
// hyphen inside words (don't, don’t, well-known), and the typographic quotes, dashes and ellipsis.
bool separatesWords(const uint32_t cp) {
  if (cp < 0x80)
    return cp != '\'' && cp != '-' && (std::isspace(static_cast<int>(cp)) || std::ispunct(static_cast<int>(cp)));
  // U+2019 is also the typographic apostrophe (don’t); a quote left at a word's edge is stripped
  // by the dictionary's own word cleanup.
  return cp == 0xA0 || cp == 0xAB || cp == 0xBB || cp == 0x2013 || cp == 0x2014 || cp == 0x2018 ||
         (cp >= 0x201A && cp <= 0x201F) || cp == 0x2026;
}

}  // namespace

void DictionaryWordSelectActivity::onEnter() {
  Activity::onEnter();
  lineHeight = renderer.getLineHeight(fontId);
  if (!lookupText.empty()) {
    // The screen still holds the selection bar and handles; the definition opens over the page.
    {
      RenderLock lock(*this);
      renderer.clearScreen();
      auto scope = renderer.getFontCacheManager()->createPrewarmScope();
      page->render(renderer, fontId, marginLeft, marginTop);
      scope.endScanAndPrewarm();
      page->render(renderer, fontId, marginLeft, marginTop);
    }
    performLookup();
    return;
  }
  // No null check: a failed allocation just disables the differential
  // fast path (drawHighlightWithSnapshot skips the read), keeping the
  // full-repaint path as the fallback.
  snapshot = makeUniqueNoThrow<uint8_t[]>(SNAPSHOT_CAPACITY);
  extractWords();
  // Start on the middle row's word nearest mid-screen instead of top-left:
  // any word on the page is then at most half a page of moves away.
  if (!words.empty()) {
    const int initial = closestInRow(rowCount / 2, renderer.getScreenWidth() / 2);
    if (initial >= 0) selected = initial;
  }
  // Opened by a long press on a word: start there and show the definition
  // straight away. A miss (the press landed between words) falls through to
  // ordinary selection rather than closing, so the gesture is never a dead end.
  if (!words.empty() && lookupAtX >= 0 && lookupAtY >= 0) {
    const int hit = wordAt(lookupAtX, lookupAtY);
    if (hit >= 0) {
      selected = hit;
      {
        // The definition opens over the reader's page without this screen ever rendering, so mark
        // the word on that page here: it then reads as selected beside the handles.
        RenderLock lock(*this);
        const WordBox& word = words[selected];
        renderer.getFontCacheManager()->prewarmCache(
            word.fontId, word.text, static_cast<uint8_t>(1u << (static_cast<uint8_t>(word.style) & 0x03)));
        drawHighlightWithSnapshot();
      }
      requestUpdate();
      performLookup();
      return;
    }
    // Missed: from here this is ordinary selection, which the reader is now driving themselves.
    // Start it on the word nearest the press, so they see where it landed. Forgetting the press
    // keeps the close behaviour ordinary too -- otherwise a definition they opened by hand would
    // still return to the page instead of back to the words.
    int distance = 0;
    if (const int nearest = nearestWord(lookupAtX, lookupAtY, distance); nearest >= 0) selected = nearest;
    lookupAtX = -1;
    lookupAtY = -1;
  }
  requestUpdate();
}

void DictionaryWordSelectActivity::extractWords() {
  words.clear();
  dropCapWord_ = -1;
  words.reserve(128);
  rowCount = 0;

  // Single walk: collect the selectable words while accumulating their text
  // and styles (~2KB transient string, freed on return). Widths are measured
  // afterwards: merging the page's codepoints into the SD font's persistent
  // advance table first keeps getTextAdvanceX on the in-RAM path instead of
  // loading glyphs from SD one overflow slot at a time.
  std::string pageText;
  pageText.reserve(2048);
  uint8_t styleMask = 0;
  int16_t pendingHyphen = -1;  // line-final word ending in '-', awaiting its remainder

  for (const auto& element : page->elements) {
    // Layout hyphenation only ever continues onto the IMMEDIATELY following text line, so
    // anything else in between (an image, a line with no usable block) disarms the join.
    if (element->getTag() != TAG_PageLine) {
      pendingHyphen = -1;
      continue;
    }
    const auto* line = static_cast<const PageLine*>(element.get());
    const auto* block = line->getBlock();
    if (!block || !block->valid()) {
      // Reset the pending hyphen too: a skipped line must not let a hyphenated word join across
      // the gap it leaves.
      pendingHyphen = -1;
      continue;
    }

    bool rowHasWords = false;
    const int lineFontId = block->getBlockStyle().resolveFontId(fontId);
    const size_t lineFirstWord = words.size();
    const bool lineHasDropCap = dropCapWord_ < 0 && block->getDropCap().present();
    const uint16_t lastWordIndex = block->wordCount() > 0 ? static_cast<uint16_t>(block->wordCount() - 1) : 0;
    const int ascender = renderer.getFontAscenderSize(lineFontId);
    const int rubyShift = block->getRubyShift(ascender, ruby::horizontalScale(renderer, lineFontId));
    for (uint16_t i = 0; i < block->wordCount(); i++) {
      const char* text = block->wordText(i);
      if (!isSelectableToken(text)) continue;

      WordBox box;
      box.x = static_cast<int16_t>(line->xPos + block->wordXpos(i) + marginLeft);
      box.y = static_cast<int16_t>(line->yPos + marginTop + rubyShift);
      box.style = block->wordStyle(i);
      box.width = 0;  // measured below, once the advance table is ready
      box.row = rowCount;
      box.text = text;
      // An inline font-size (a <span> inside the block) overrides the block's font for this
      // word alone, exactly as TextBlock::render resolves it. 0 = no override.
      const int32_t wordFont = block->wordFont(i);
      box.fontId = wordFont != 0 ? static_cast<int>(wordFont) : lineFontId;
      // Link a hyphenated pair as it is discovered: the prefix was remembered when its line ended,
      // and this is the first selectable word of the next line -- the remainder.
      if (pendingHyphen >= 0) {
        words[static_cast<size_t>(pendingHyphen)].joinNext = static_cast<int16_t>(words.size());
        box.joinPrev = pendingHyphen;
        pendingHyphen = -1;
      }
      words.push_back(box);
      // A trailing hyphen on the LINE'S last word is layout hyphenation, not the author's text.
      // Remember it so the next line's first word can be joined to it.
      if (i == lastWordIndex) {
        const size_t len = strlen(text);
        if (len > 1 && text[len - 1] == '-') pendingHyphen = static_cast<int16_t>(words.size() - 1);
      }
      rowHasWords = true;

      pageText.append(text);
      pageText.push_back(' ');
      styleMask |= static_cast<uint8_t>(1u << (static_cast<uint8_t>(box.style) & 0x03));
    }
    // Only when the line put a word down: its first word is the one missing the letter.
    if (lineHasDropCap && words.size() > lineFirstWord) {
      dropCapWord_ = static_cast<int16_t>(lineFirstWord);
      dropCapCp_ = block->getDropCap().cp;
      dropCapPrefixCp_ = block->getDropCap().prefixCp;
    }
    if (rowHasWords) {
      rowCount++;
    } else {
      // A line with nothing selectable on it: same rule, the pending prefix cannot reach past it.
      pendingHyphen = -1;
    }
  }

  if (styleMask == 0) styleMask = 0x01;  // REGULAR
  renderer.ensureSdCardFontReady(fontId, pageText.c_str(), styleMask);
  for (auto& word : words) {
    word.width = static_cast<int16_t>(renderer.getTextAdvanceX(word.fontId, word.text, word.style));
  }
}

// Either half of a hyphenated pair looks up the whole word: "any-" joins the remainder that
// follows it, "one" joins the prefix before it. The hyphen itself is dropped -- layout put it
// there, the author did not. Words that are not part of a split are returned untouched, with no
// allocation.
const char* DictionaryWordSelectActivity::lookupTextFor(const size_t index, std::string& scratch) const {
  const WordBox& box = words[index];
  const WordBox* prefix = nullptr;
  const WordBox* remainder = nullptr;
  if (box.joinNext >= 0 && static_cast<size_t>(box.joinNext) < words.size()) {
    prefix = &box;
    remainder = &words[static_cast<size_t>(box.joinNext)];
  } else if (box.joinPrev >= 0 && static_cast<size_t>(box.joinPrev) < words.size()) {
    prefix = &words[static_cast<size_t>(box.joinPrev)];
    remainder = &box;
  } else {
    return box.text;
  }
  scratch.assign(prefix->text);
  if (!scratch.empty() && scratch.back() == '-') scratch.pop_back();
  scratch.append(remainder->text);
  return scratch.c_str();
}

const DictionaryWordSelectActivity::WordBox* DictionaryWordSelectActivity::joinedPartner(const size_t index) const {
  const WordBox& box = words[index];
  const int16_t other = box.joinNext >= 0 ? box.joinNext : box.joinPrev;
  if (other < 0 || static_cast<size_t>(other) >= words.size()) return nullptr;
  return &words[static_cast<size_t>(other)];
}

int DictionaryWordSelectActivity::wordHeight(const WordBox& word) const {
  return word.fontId == fontId ? lineHeight : renderer.getLineHeight(word.fontId);
}

// Index of the word the touch is meant for. A fingertip is not a stylus: a touch between two lines
// or just off a short word takes the nearest word within about a line, as the vertical lookup
// does. -1 when no word is that close (a margin, a blank stretch of page).
int DictionaryWordSelectActivity::wordAt(const int x, const int y) const {
  int distance = 0;
  const int nearest = nearestWord(x, y, distance);
  return nearest >= 0 && distance <= wordHeight(words[nearest]) ? nearest : -1;
}

// The word whose box is closest to the point, as the gap to its nearest edge (0 inside).
// Chebyshev, so "within a line" means the same across a line as along it. -1 without words.
int DictionaryWordSelectActivity::nearestWord(const int x, const int y, int& outDistance) const {
  int best = -1;
  int bestDistance = INT_MAX;
  for (int i = 0; i < static_cast<int>(words.size()); i++) {
    const WordBox& word = words[i];
    const int right = word.x + word.width;
    const int bottom = word.y + wordHeight(word);
    const int dx = x < word.x ? word.x - x : (x >= right ? x - right + 1 : 0);
    const int dy = y < word.y ? word.y - y : (y >= bottom ? y - bottom + 1 : 0);
    const int distance = std::max(dx, dy);
    if (distance < bestDistance) {
      bestDistance = distance;
      best = i;
    }
  }
  outDistance = bestDistance;
  return best;
}

// Index of the word in `row` whose horizontal center is closest to centerX;
// -1 when the row has no words.
int DictionaryWordSelectActivity::closestInRow(const uint16_t row, const int centerX) const {
  int best = -1;
  int bestDistance = INT_MAX;
  for (int i = 0; i < static_cast<int>(words.size()); i++) {
    if (words[i].row != row) continue;
    const int distance = std::abs(words[i].x + words[i].width / 2 - centerX);
    if (distance < bestDistance) {
      bestDistance = distance;
      best = i;
    }
  }
  return best;
}

void DictionaryWordSelectActivity::moveVertical(const int direction) {
  const WordBox& current = words[selected];
  const int targetRow = static_cast<int>(current.row) + direction;
  if (targetRow < 0 || targetRow >= static_cast<int>(rowCount)) return;

  const int best = closestInRow(static_cast<uint16_t>(targetRow), current.x + current.width / 2);
  if (best >= 0 && best != selected) {
    selected = best;
    requestUpdate();
  }
}

std::string DictionaryWordSelectActivity::miningSentence(const std::string_view surface) const {
  if (words.empty() || selected < 0 || static_cast<size_t>(selected) >= words.size()) return {};
  // A hyphen-split word ("any-" / "one") is one word on the card: its other half is neither
  // before nor after it.
  const auto sel = static_cast<size_t>(selected);
  const WordBox& box = words[sel];
  const size_t first = box.joinPrev >= 0 ? static_cast<size_t>(box.joinPrev) : sel;
  const size_t last = box.joinNext >= 0 ? static_cast<size_t>(box.joinNext) : sel;
  // Words on either side, one sentence's reach at most; sentenceHtml() cuts at the ends it finds.
  constexpr size_t REACH = 80;
  // A sentence never crosses a paragraph break. The page does not mark those, but it spaces them:
  // a heading ("Chapter I", "ZWEI"), a caption or an image sits after a gap wider than the line
  // advance, and a heading ends without punctuation, so it would otherwise be read as the start
  // of the paragraph under it. The advance is the tightest one between two lines on this page.
  int minAdvance = 0;
  for (size_t i = 1; i < words.size(); ++i) {
    if (words[i].row == words[i - 1].row) continue;
    const int advance = words[i].y - words[i - 1].y;
    if (advance > 0 && (minAdvance == 0 || advance < minAdvance)) minAdvance = advance;
  }
  const auto breaksBetween = [&](const size_t a, const size_t b) {
    if (minAdvance == 0 || words[a].row == words[b].row) return false;
    return words[b].y - words[a].y > minAdvance * 13 / 10;
  };
  // A drop cap's letter belongs in front of the first word of its line ("I" + "T" = "IT").
  const auto appendWord = [this](std::string& out, const size_t index) {
    if (static_cast<int>(index) == dropCapWord_) {
      if (dropCapPrefixCp_ != 0) WordSelectionScan::encodeUtf8(dropCapPrefixCp_, out);
      WordSelectionScan::encodeUtf8(dropCapCp_, out);
    }
    out += words[index].text;
  };

  size_t from = first;
  while (from > 0 && first - from < REACH && !breaksBetween(from - 1, from)) --from;
  std::string before;
  for (size_t i = from; i < first; ++i) {
    appendWord(before, i);
    before += ' ';
  }
  std::string after;
  size_t i = last + 1;
  bool segmentEnded = false;
  for (; i < words.size() && i <= last + REACH; ++i) {
    if (breaksBetween(i - 1, i)) {
      segmentEnded = true;
      break;
    }
    after += ' ';
    appendWord(after, i);
  }
  // Ran off the bottom of the page mid-sentence: finish it from the next page's text.
  if (!segmentEnded && i >= words.size() && !sentencemining::hasSentenceEnd(after) && !mining_.nextPageText.empty()) {
    after += ' ';
    after += mining_.nextPageText;
  }
  return sentencemining::sentenceHtml(before, surface, after);
}

void DictionaryWordSelectActivity::markSelectionForLookup() {
  if (!lookupText.empty() || selected < 0 || static_cast<size_t>(selected) >= words.size()) return;
  if (selected == snapshotIdx) return;  // the framebuffer already shows this highlight
  // A tap selects and looks up within one touch, before the render task draws the new highlight.
  // The definition opens over the framebuffer, so it must show this word, not the last drawn one.
  RenderLock lock(*this);
  if (snapshotIdx >= 0) {
    renderer.writeFramebufferRegion(snapshotX, snapshotY, snapshotW, snapshotH, snapshot.get());
  } else {
    renderer.clearScreen();
    auto scope = renderer.getFontCacheManager()->createPrewarmScope();
    page->render(renderer, fontId, marginLeft, marginTop);
    scope.endScanAndPrewarm();
    page->render(renderer, fontId, marginLeft, marginTop);
  }
  const WordBox& word = words[selected];
  renderer.getFontCacheManager()->prewarmCache(word.fontId, word.text,
                                               static_cast<uint8_t>(1u << (static_cast<uint8_t>(word.style) & 0x03)));
  drawHighlightWithSnapshot();
  drawHints();
}

void DictionaryWordSelectActivity::performLookup() {
  markSelectionForLookup();
  for (size_t d = 0; d < dictCount; d++) {
    auto& slot = dicts[d];
    if (slot.openAttempted) continue;
    slot.openAttempted = true;
    slot.openOk = slot.dict.open(slot.folder.c_str(), language.c_str());
    // needsIndex() opens and validates the .qidx sidecar, so ask it once per
    // open rather than once per word: the answer only changes when we build
    // the sidecar ourselves, which is handled below.
    slot.needsIndex = slot.openOk && slot.dict.needsIndex();
  }
  // No busy popup: the lookup is fast enough that one only flashes, and the definition panel
  // draws over the page without clearing it, so a popup painted here would survive underneath
  // as debris. Failures still get their own popup below.
  {
    RenderLock lock;
    if (auto* fcm = renderer.getFontCacheManager()) fcm->releaseAllFontMemory();
  }
  LOG_DBG("DICT", "Lookup maxAlloc after font release: %u", ESP.getMaxAllocHeap());

  // Every dictionary is asked; each that has the word adds an entry, in dictionary order. The
  // failure reported when none does is the first dictionary's that could not answer.
  std::string joined;
  const char* word = !lookupText.empty() ? lookupText.c_str() : lookupTextFor(static_cast<size_t>(selected), joined);
  // A touch selection of several words: the other words follow as further entries, looked up
  // one per tick by the definition view while it is already showing (nextSelectionWord).
  const bool selection = !lookupText.empty() && mappedInput.hasTouch();
  std::vector<DictionaryDefinitionActivity::Entry> entries;
  entries.reserve(dictCount * (selection ? 1 + MAX_SELECTION_WORDS : 1));
  LookupStatus status;
  selectionHeldBytes = 0;
  // A selection is not on the page's word list: its card sentence is the selection itself.
  const std::string sentence = lookupText.empty() ? miningSentence(word)
                               : selection        ? sentencemining::sentenceHtml("", lookupText, "")
                                                  : std::string();
  lookUpInto(word, sentence, {}, entries, SIZE_MAX, status);
  selectionStatus = status;
  selectionWordPos = 0;
  selectionWordsDone = 0;
  selectionByteLimit = std::max(selectionHeldBytes, MAX_SELECTION_BYTES);
  const bool moreWords = selection && hasSeveralWords();

  if (!entries.empty() || moreWords) {
    popup = Popup::None;
    if (!entries.empty()) BookStats::addCounts(mining_.bookPath.c_str(), 1, 0);
    auto definitionView = makeUniqueNoThrow<DictionaryDefinitionActivity>(renderer, mappedInput, std::move(entries));
    if (!definitionView) {
      LOG_ERR("DICT", "OOM: definition view");
      return;
    }
    definitionView->setPageTurnReversed(pageTurnReversed);
    if (SETTINGS.vocabularyHistoryEnabled) definitionView->setVocabulary(vocabularyContext(mining_));
    definitionView->setNestedLookup({this, &DictionaryWordSelectActivity::nestedLookup});
    if (moreWords) {
      definitionView->setMoreEntries(
          {this, &DictionaryWordSelectActivity::nextSelectionWord, &DictionaryWordSelectActivity::selectionFailure});
    }
    // A lookup of selected text (lookupText) never extracts the page's words, so it has no box.
    if (mappedInput.hasTouch() && selected >= 0 && static_cast<size_t>(selected) < words.size()) {
      const WordBox& box = words[selected];
      const Rect wordRect{box.x, box.y, box.width, wordHeight(box)};
      LookupClipHandles handles;
      handles.set(wordRect, wordRect, /*isVertical=*/false);
      definitionView->setClipHandles(handles);
    }
    // The panel covers the page, so the saved highlight region no longer matches the framebuffer.
    snapshotIdx = -1;
    startActivityForResult(std::move(definitionView), [this](const ActivityResult& result) {
      // A drag on the word's handles: the reader opens clip selection on it.
      if (std::holds_alternative<ClipStartResult>(result.data)) {
        ActivityResult forward;
        forward.data = result.data;
        setResult(std::move(forward));
        finish();
        return;
      }
      // The definition view cancels when its power click or a tap outside it asked to leave
      // the dictionary entirely, rather than step back to this selection.
      if (result.isCancelled) {
        finish();
        return;
      }
      // A long press opened the definition directly, so closing it returns to the
      // page. Word selection was never a step the reader asked for, and stopping
      // here would strand them in a screen they did not open.
      if ((lookupAtX >= 0 && lookupAtY >= 0) || !lookupText.empty()) {
        finish();
        return;
      }
      requestUpdate();
    });
    return;
  }
  popupMsg = failureMessage(status);
  popup = popupMsg == StrId::STR_DICT_NOT_FOUND ? Popup::NotFound : Popup::Error;
  popupTime = millis();
  requestUpdate();
}

void DictionaryWordSelectActivity::loop() {
  if (popup == Popup::NotFound || popup == Popup::Error) {
    if (millis() - popupTime >= POPUP_DURATION_MS) {
      popup = Popup::None;
      requestUpdate();
    }
    return;
  }

  // The power click looks the highlighted word up rather than leaving, matching the vertical
  // panel: while a word is selected the button means "show me this", and it only closes the
  // dictionary from the definition itself. Two clicks still leave without the hand moving.
  if (ReaderUtils::wordLookupPowerClick(mappedInput)) {
    if (!words.empty()) {
      performLookup();
      return;
    }
    finish();
    return;
  }
  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    finish();
    return;
  }
  // The reader can enter this activity while Confirm is still held after a long press. Ignore
  // that stale release until a fresh press has happened here.
  if (mappedInput.wasPressed(MappedInputManager::Button::Confirm)) confirmPressSeen = true;
  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm) && confirmPressSeen && !words.empty()) {
    performLookup();
    return;
  }

  if (words.empty()) return;

  // A press on one of the highlighted word's handles: the reader opens clip selection on it.
  if (ClipStartResult clip; pageHandles.pressed(renderer, mappedInput, clip, /*panelShown=*/false)) {
    ActivityResult result;
    result.data = clip;
    setResult(std::move(result));
    finish();
    return;
  }
  // Touch: a touch-down moves the highlight to the touched word (differential
  // repaint), a tap on a word selects and looks it up in one go.
  int tx = 0;
  int ty = 0;
  if (mappedInput.wasScreenTouchDown(tx, ty)) {
    const int hit = wordAt(tx, ty);
    if (hit >= 0 && hit != selected) {
      selected = hit;
      requestUpdate();
    }
    return;
  }
  if (mappedInput.wasScreenTapped(tx, ty)) {
    const int hit = wordAt(tx, ty);
    if (hit >= 0) {
      haptic_feedback::touchAction();
      selected = hit;
      performLookup();
    }
    return;
  }

  // Remapped page bindings (side actions, power-as-page) step the word, as in the Japanese panel.
  const auto panelStep = ReaderUtils::lookupPanelStep(mappedInput);
  if (panelStep != ReaderUtils::PanelStep::None) {
    stepWord(panelStep == ReaderUtils::PanelStep::Next ? 1 : -1);
    return;
  }
  // Every pair reads the same way, so one pair alone (Picco, touch off) reaches every word: a
  // press steps to the next word, onto the next line at the end of one; a hold jumps a line.
  int delta = 0;
  switch (ReaderUtils::lookupPressAny(mappedInput, delta)) {
    case ReaderUtils::LookupPress::Press:
      stepWord(delta);
      break;
    case ReaderUtils::LookupPress::Hold:
      moveVertical(delta);
      break;
    case ReaderUtils::LookupPress::None:
      break;
  }
}

void DictionaryWordSelectActivity::stepWord(const int delta) {
  const int target = selected + delta;
  if (target < 0 || target >= static_cast<int>(words.size())) return;
  selected = target;
  requestUpdate();
}

// Saves the pixels under words[selected]'s highlight box, then draws the
// highlight over them. Returns false when the pixels could not be saved
// (no buffer / oversize box) — the highlight is drawn regardless, but the
// next cursor move must do a full repaint.
bool DictionaryWordSelectActivity::drawHighlightWithSnapshot() {
  const WordBox& word = words[selected];
  // A hyphenated word is highlighted in both halves, so the reader sees the whole word they are
  // looking up rather than the fragment on this line. The second box sits on another line, which
  // one saved region cannot restore -- so the snapshot fast path is skipped and the next cursor
  // move repaints fully. That costs a refresh only on the rare split word.
  const WordBox* partner = joinedPartner(static_cast<size_t>(selected));
  int hx = word.x - 2;
  int hy = word.y - 2;
  int hw = word.width + 4;
  int hh = wordHeight(word) + 4;
  // Clamp to the panel so save, draw and restore all use the same box.
  if (hx < 0) {
    hw += hx;
    hx = 0;
  }
  if (hy < 0) {
    hh += hy;
    hy = 0;
  }

  // The black box stays the word's own; the saved region below may grow past it.
  const int boxX = hx;
  const int boxY = hy;
  const int boxW = hw;
  const int boxH = hh;

  bool saved = false;
  // The handles sit outside the word's box; the saved region covers them too, so a move of the
  // highlight restores the page under the old handles along with the old highlight.
  refreshPageHandles();
  if (pageHandles.valid()) {
    int right = hx + hw;
    int bottom = hy + hh;
    for (const bool start : {true, false}) {
      const Rect h = pageHandles.handle(renderer, start);
      hx = std::max(0, std::min(hx, h.x));
      hy = std::max(0, std::min(hy, h.y));
      right = std::min(renderer.getScreenWidth(), std::max(right, h.x + h.width));
      bottom = std::min(renderer.getScreenHeight(), std::max(bottom, h.y + h.height));
    }
    hw = right - hx;
    hh = bottom - hy;
  }
  if (!partner && snapshot && hw > 0 && hh > 0) {
    saved = renderer.readFramebufferRegion(hx, hy, hw, hh, snapshot.get(), SNAPSHOT_CAPACITY) > 0;
  }
  snapshotX = static_cast<int16_t>(hx);
  snapshotY = static_cast<int16_t>(hy);
  snapshotW = static_cast<int16_t>(hw);
  snapshotH = static_cast<int16_t>(hh);
  snapshotIdx = saved ? selected : -1;

  renderer.fillRect(boxX, boxY, boxW, boxH, true);
  // word.fontId, NOT the reader's font: the box was measured with the font the page laid this
  // word out in, so drawing it in a different size spills white glyphs past the black panel and
  // over the neighbouring words (the page's own ink is only erased inside the box).
  renderer.drawText(word.fontId, word.x, word.y, word.text, false, word.style);
  if (partner) {
    int px = partner->x - 2;
    int py = partner->y - 2;
    int pw = partner->width + 4;
    int ph = wordHeight(*partner) + 4;
    if (px < 0) {
      pw += px;
      px = 0;
    }
    if (py < 0) {
      ph += py;
      py = 0;
    }
    if (pw > 0 && ph > 0) {
      renderer.fillRect(px, py, pw, ph, true);
      renderer.drawText(partner->fontId, partner->x, partner->y, partner->text, false, partner->style);
    }
  }
  pageHandles.draw(renderer);
  return saved;
}

void DictionaryWordSelectActivity::refreshPageHandles() {
  if (!mappedInput.hasTouch() || words.empty() || selected < 0 || selected >= static_cast<int>(words.size())) {
    pageHandles = LookupClipHandles{};
    return;
  }
  const WordBox& box = words[selected];
  const Rect rect{box.x, box.y, box.width, wordHeight(box)};
  pageHandles.set(rect, rect, /*isVertical=*/false);
}

// Front-button bar (Back/Confirm/Left/Right). Drawn last on every repaint
// path, including the differential highlight-only path, so it always ends
// up as the top layer even when a highlighted word's box falls under a
// hint's screen area. No side-button hints: the full-bleed reader page has no
// spare gutter for them, so a hint box there would hide text.
void DictionaryWordSelectActivity::drawHints() const {
  // No selectable word on this page: Confirm and navigation are all no-ops
  // (guarded by words.empty() in loop()/performLookup), so only Back does
  // anything and only Back is hinted.
  if (words.empty()) {
    const auto labels = mappedInput.mapLabels(tr(STR_BACK), "", "", "");
    GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
    return;
  }
  const auto labels = mappedInput.mapDirectionalLabels(tr(STR_BACK), tr(STR_LOOKUP), tr(STR_DIR_LEFT),
                                                       tr(STR_DIR_RIGHT), tr(STR_DIR_UP), tr(STR_DIR_DOWN));
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
}

void DictionaryWordSelectActivity::render(RenderLock&&) {
  // Differential fast path: only the highlight moved and the framebuffer
  // still holds a clean page (no popup or sub-activity since the last full
  // repaint). Restore the pixels under the old highlight, draw the new one,
  // and push — skipping the two-pass page render entirely.
  if (popup == Popup::None && snapshotIdx >= 0 && !words.empty() && selected != snapshotIdx) {
    renderer.writeFramebufferRegion(snapshotX, snapshotY, snapshotW, snapshotH, snapshot.get());
    // The full path's PrewarmScope cleared the glyph cache on exit; batch-load
    // just the highlighted word's glyphs before drawing them white-on-black.
    renderer.getFontCacheManager()->prewarmCache(
        words[selected].fontId, words[selected].text,
        static_cast<uint8_t>(1u << (static_cast<uint8_t>(words[selected].style) & 0x03)));
    if (drawHighlightWithSnapshot()) {
      drawHints();
      renderer.displayBuffer(HalDisplay::FAST_REFRESH);
      return;
    }
    // Snapshot failed (oversize box) — fall through to a full repaint.
  }

  renderer.clearScreen();

  // Same prewarm-scan-then-render pass the reader uses, so SD-card fonts hit
  // the in-RAM glyph cache during the real draw.
  auto* fcm = renderer.getFontCacheManager();
  auto scope = fcm->createPrewarmScope();
  page->render(renderer, fontId, marginLeft, marginTop);
  scope.endScanAndPrewarm();
  page->render(renderer, fontId, marginLeft, marginTop);

  if (!words.empty()) {
    drawHighlightWithSnapshot();
  }

  drawHints();

  if (popup != Popup::None) {
    // The popup overdraws the page, so the snapshot no longer matches the
    // framebuffer — force the next render onto the full-repaint path.
    snapshotIdx = -1;
    // drawPopup overlays the framebuffer and refreshes the display itself.
    // I18N.get directly: tr() only accepts literal key names.
    GUI.drawPopup(renderer, I18N.get(popupMsg));
    return;
  }
  renderer.displayBuffer(HalDisplay::FAST_REFRESH);
}

// Every dictionary's entry for `text`, appended to `out`. A headword the same dictionary already
// gave (in `shown` or `out`) is not repeated, and an entry that would take the definition text
// held past `byteLimit` is left out.
void DictionaryWordSelectActivity::lookUpInto(const char* text, const std::string& sentence,
                                              const std::vector<DictionaryDefinitionActivity::Entry>& shown,
                                              std::vector<DictionaryDefinitionActivity::Entry>& out,
                                              const size_t byteLimit, LookupStatus& status) {
  const auto repeated = [](const std::vector<DictionaryDefinitionActivity::Entry>& list,
                           const DictionaryDefinitionActivity::Entry& entry) {
    for (const auto& found : list) {
      if (found.dictSlot == entry.dictSlot && found.headword == entry.headword) return true;
    }
    return false;
  };
  for (size_t d = 0; d < dictCount; d++) {
    auto& slot = dicts[d];
    if (!slot.openOk) continue;
    if (slot.needsIndex) {
      Dictionary::IndexResult built = Dictionary::IndexResult::Ok;
      slot.needsIndex = !slot.dict.buildIndex(&indexBuildYield, nullptr, &built);
      if (slot.needsIndex) {  // a failed build retries on the next word
        if (!status.ok && status.indexResult == Dictionary::IndexResult::Ok) status.indexResult = built;
        continue;
      }
    }
    status.ok = true;
    DictionaryDefinitionActivity::Entry entry;
    Dictionary::LookupResult lookupResult = Dictionary::LookupResult::NotFound;
    if (!slot.dict.lookup(text, entry.definition, entry.headword, &lookupResult)) {
      if (status.result == Dictionary::LookupResult::NotFound) status.result = lookupResult;
      continue;
    }
    // The first match, then the other headwords a .syn entry points at, each as its own entry.
    const uint8_t synonymMatches = slot.dict.moreSynonymMatches();
    for (uint8_t m = 0;; m++) {
      entry.dictSlot = static_cast<uint8_t>(d);
      if (!repeated(shown, entry) && !repeated(out, entry) &&
          selectionHeldBytes + entry.definition.size() <= byteLimit) {
        selectionHeldBytes += entry.definition.size();
        entry.dictName = slot.dict.getBookName();
        entry.html = slot.dict.definitionsAreHtml();
        auto& draft = entry.draft;
        draft.card.word = entry.headword;
        draft.card.sentence = sentence;
        draft.card.book = mining_.bookTitle;
        draft.card.author = mining_.bookAuthor;
        draft.card.dictionary = entry.dictName;
        draft.language = sentencemining::languageForDictionary(slot.folder, language);
        draft.bookPath = mining_.bookPath;
        out.push_back(std::move(entry));
      }
      if (m >= synonymMatches) break;
      entry = DictionaryDefinitionActivity::Entry{};
      if (!slot.dict.readSynonymMatch(m, entry.definition, entry.headword)) break;
    }
  }
}

// The selection's next word from selectionWordPos on: separators skipped, then everything up to
// the next one. False at the end of the text.
bool DictionaryWordSelectActivity::nextSelectionWordText(std::string& word, size_t& start) {
  start = selectionWordPos;
  size_t end = selectionWordPos;
  while (selectionWordPos < lookupText.size()) {
    const auto* at = reinterpret_cast<const unsigned char*>(lookupText.c_str() + selectionWordPos);
    const auto* next = at;
    const uint32_t cp = utf8NextCodepoint(&next);
    if (cp == 0 || next == at) {
      selectionWordPos = lookupText.size();
      break;
    }
    const bool separator = separatesWords(cp);
    if (separator && end > start) break;
    selectionWordPos += static_cast<size_t>(next - at);
    if (separator) start = selectionWordPos;
    end = selectionWordPos;
  }
  if (end == start) return false;
  word.assign(lookupText, start, end - start);
  return true;
}

// Whether the selection holds more than the one word already looked up as the whole text.
bool DictionaryWordSelectActivity::hasSeveralWords() {
  std::string word;
  size_t start = 0;
  const bool first = nextSelectionWordText(word, start);
  const bool several = first && nextSelectionWordText(word, start);
  selectionWordPos = 0;
  return several;
}

bool DictionaryWordSelectActivity::nextSelectionWord(void* ctx,
                                                     const std::vector<DictionaryDefinitionActivity::Entry>& shown,
                                                     std::vector<DictionaryDefinitionActivity::Entry>& fresh) {
  auto* self = static_cast<DictionaryWordSelectActivity*>(ctx);
  std::string word;
  size_t start = 0;
  if (self->selectionWordsDone >= MAX_SELECTION_WORDS || self->selectionHeldBytes >= self->selectionByteLimit ||
      !self->nextSelectionWordText(word, start)) {
    return false;
  }
  self->selectionWordsDone++;
  const std::string& text = self->lookupText;
  const std::string sentence =
      sentencemining::sentenceHtml(text.substr(0, start), word, text.substr(start + word.size()));
  LookupStatus status;
  self->lookUpInto(word.c_str(), sentence, shown, fresh, self->selectionByteLimit, status);
  // The first failure that is not a plain miss is kept, for the view to name if nothing is found.
  auto& kept = self->selectionStatus;
  if (!status.ok && kept.ok) kept = status;
  if (status.ok && kept.ok && kept.result == Dictionary::LookupResult::NotFound) kept.result = status.result;
  return true;
}

bool DictionaryWordSelectActivity::nestedLookup(void* ctx, const char* word,
                                                std::vector<DictionaryDefinitionActivity::Entry>& out, StrId& failure) {
  auto* self = static_cast<DictionaryWordSelectActivity*>(ctx);
  // The selection walk counts its own bytes in selectionHeldBytes; a nested word must not use them up.
  const size_t heldBefore = self->selectionHeldBytes;
  self->selectionHeldBytes = 0;
  out.reserve(self->dictCount);
  LookupStatus status;
  self->lookUpInto(word, std::string(), {}, out, MAX_SELECTION_BYTES, status);
  self->selectionHeldBytes = heldBefore;
  // Not minable: a card needs the book's sentence, and this word has none.
  for (auto& entry : out) entry.draft = {};
  if (out.empty()) failure = failureMessage(status);
  return !out.empty();
}

StrId DictionaryWordSelectActivity::selectionFailure(void* ctx) {
  return failureMessage(static_cast<DictionaryWordSelectActivity*>(ctx)->selectionStatus);
}

// What a lookup that found nothing should say: a genuine miss is "Not found"; a word that WAS
// found but couldn't be read is a real error -- decompression, a low-memory allocation, or a
// generic read error.
StrId DictionaryWordSelectActivity::failureMessage(const LookupStatus& status) {
  if (!status.ok) {
    // An index build allocates a scan buffer, so it fails the same way lookups
    // do on a fragmented heap -- name that rather than a generic error.
    switch (status.indexResult) {
      case Dictionary::IndexResult::LowMemory:
        return StrId::STR_DICT_LOW_MEMORY;
      case Dictionary::IndexResult::ReadError:
        return StrId::STR_DICT_READ_FAILED;
      case Dictionary::IndexResult::Ok:
      default:
        return StrId::STR_DICT_ERROR;  // dict.open() failed, not the index
    }
  }
  switch (status.result) {
    case Dictionary::LookupResult::Decompress:
      return StrId::STR_DICT_DECOMPRESS_ERROR;
    case Dictionary::LookupResult::LowMemory:
      return StrId::STR_DICT_LOW_MEMORY;
    case Dictionary::LookupResult::ReadError:
      return StrId::STR_DICT_READ_FAILED;
    case Dictionary::LookupResult::NotFound:
    default:
      return StrId::STR_DICT_NOT_FOUND;
  }
}
