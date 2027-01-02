#include "ClipSelectionActivity.h"

#include <Arduino.h>
#include <BidiUtils.h>
#include <FontCacheManager.h>
#include <GfxRenderer.h>
#include <HalMemory.h>
#include <I18n.h>
#include <Logging.h>
#include <Memory.h>

#include <algorithm>
#include <climits>
#include <cstdlib>

#include "ClippingStore.h"
#include "CrossPointSettings.h"
#include "EpubReaderUtils.h"
#include "MappedInputManager.h"
#include "activities/ActivityResult.h"
#include "clippings/ClippingText.h"
#include "clippings/SelectionGeometry.h"
#include "components/UIScale.h"
#include "components/UITheme.h"
#include "util/DictionaryRegistry.h"
#include "util/WordSelectionInput.h"

using Input = WordSelectionInput;

namespace {

constexpr int TOUCH_DRAG_MOVEMENT_PX = 4;
constexpr unsigned long TOUCH_PAGE_ADVANCE_HOLD_MS = 1000;
constexpr int TOUCH_PAGE_END_DWELL_SLOP_PX = 8;
constexpr ClippingResult::Action SELECTION_ACTIONS[] = {ClippingResult::Action::Lookup, ClippingResult::Action::Clip,
                                                        ClippingResult::Action::Bookmark};

const char* cleanWordStart(const char* text) {
  if (!text) return "";
  if (clippingText::hasEmSpacePrefix(text)) text += 3;
  while (*text != '\0' && (*text == ' ' || *text == '\r' || *text == '\n' || *text == '\t' ||
                           (static_cast<uint8_t>(text[0]) == 0xC2 && static_cast<uint8_t>(text[1]) == 0xA0))) {
    text += static_cast<uint8_t>(text[0]) == 0xC2 ? 2 : 1;
  }
  return text;
}

}  // namespace

ClipSelectionActivity::ClipSelectionActivity(GfxRenderer& renderer, MappedInputManager& mappedInput,
                                             std::vector<std::unique_ptr<Page>> pages, const int marginLeft,
                                             const int marginTop, const int initialX, const int initialY,
                                             const Mode mode)
    : Activity("ClipSelection", renderer, mappedInput),
      pages(std::move(pages)),
      marginLeft(marginLeft),
      marginTop(marginTop),
      initialX(initialX),
      initialY(initialY),
      mode(mode) {}

ClipSelectionActivity::ClipSelectionActivity(GfxRenderer& renderer, MappedInputManager& mappedInput,
                                             std::span<const std::unique_ptr<Page>> borrowedPages, const int marginLeft,
                                             const int marginTop, const Selection selection, const int initialX,
                                             const int initialY)
    : Activity("ClipSelection", renderer, mappedInput),
      borrowedPages(borrowedPages),
      initialSelection(selection),
      marginLeft(marginLeft),
      marginTop(marginTop),
      initialX(initialX),
      initialY(initialY),
      mode(Mode::DefinitionLookup) {}

void ClipSelectionActivity::onEnter() {
  Activity::onEnter();
  std::string dictionaryPath;
  lookupAvailable =
      mode == Mode::DefinitionLookup || DictionaryRegistry::resolveBasePath(SETTINGS.dictionaryName, dictionaryPath);
  fontId = SETTINGS.getReaderFontId();
  lineHeight = renderer.getLineHeight(fontId);
  const bool extracted = extractWords();
  if (!extracted && mode == Mode::DefinitionLookup) {
    static constexpr StrId OPTIONS[] = {StrId::STR_BACK};
    actionPopup.show(StrId::STR_DICT_LOW_MEMORY, OPTIONS, 1, 0, [this](int) { cancel(); });
    requestUpdate();
    return;
  }
  if (!extracted || wordCount == 0) {
    if (wordCount == 0) LOG_ERR("CLIP", "No selectable words on current page");
    cancel();
    return;
  }
  uint16_t firstPageRows = 0;
  for (size_t i = 0; i < wordCount; ++i) {
    const WordBox& word = words[i];
    if (word.pageOffset != 0) break;
    firstPageRows = std::max<uint16_t>(firstPageRows, static_cast<uint16_t>(word.row + 1));
  }
  int initialFragmentCenter = renderer.getScreenWidth() / 2;
  const int middle = closestInRow(firstPageRows / 2, initialFragmentCenter, &initialFragmentCenter);
  if (middle >= 0) {
    selected = middle;
    activeFragmentCenterX = initialFragmentCenter;
    activeFragmentValid = true;
  }
  restoreInitialSelection();
  currentPageOffset = words[selected].pageOffset;
  if (initialX >= 0) {
    const int hit = wordAt(initialX, initialY);
    if (hit < 0) {
      cancel();
      return;
    }
    selected = rangeStart = hit;
    rememberFragmentAtX(hit, initialX);
    ignoreInitialTouch = true;
  }
  requestUpdate();
}

bool ClipSelectionActivity::extractWords() {
  wordCount = 0;
  size_t capacity = 0;
  if (mode == Mode::DefinitionLookup) {
    for (size_t i = 0; i < pageCount(); ++i) {
      for (const auto& element : pageAt(i).elements) {
        if (element->getTag() == TAG_PageLine) {
          const auto* block = static_cast<const PageLine&>(*element).getBlock();
          if (block && block->valid()) capacity += block->wordCount();
        }
      }
    }
    const size_t bytes = capacity * sizeof(WordBox);
    const auto heap = HalMemory::getDefaultHeap();
    if (capacity > UINT16_MAX || heap.largestBlockBytes < bytes || heap.freeBytes < bytes + 8192) {
      LOG_ERR("DICT", "Low heap for selection (%u bytes)", static_cast<unsigned>(bytes));
      return false;
    }
  } else if (pageCount() > 0) {
    size_t firstPageWords = 0;
    for (const auto& element : pageAt(0).elements) {
      if (element->getTag() == TAG_PageLine) {
        const auto* block = static_cast<const PageLine&>(*element).getBlock();
        if (block && block->valid()) firstPageWords += block->wordCount();
      }
    }
    capacity = std::min<size_t>(UINT16_MAX, std::max<size_t>(MAX_SELECTABLE_WORDS, firstPageWords + 10));
  }
  words = makeUniqueNoThrow<WordBox[]>(capacity);
  if (!words) {
    LOG_ERR("CLIP", "OOM: selection words (%u bytes)", static_cast<unsigned>(capacity * sizeof(WordBox)));
    return false;
  }
  rowCount = 0;
  const bool needsFontPrewarm = renderer.isSdCardFont(fontId);
  bool paragraphStartPending = false;

  for (size_t pageOffset = 0; pageOffset < pageCount(); ++pageOffset) {
    uint16_t pageWordIndex = 0;
    for (const auto& element : pageAt(pageOffset).elements) {
      if (element->getTag() != TAG_PageLine) continue;
      const auto& line = static_cast<const PageLine&>(*element);
      const auto& block = line.getBlock();
      if (!block || !block->valid()) continue;

      if (needsFontPrewarm && block->wordCount() != 0) {
        uint8_t styleMask = 0;
        for (uint16_t i = 0; i < block->wordCount(); ++i) {
          styleMask |= static_cast<uint8_t>(1U << (static_cast<uint8_t>(block->wordStyle(i)) & 0x03));
        }
        // Borrow the line's packed words to prepare advances before measuring, without copying or truncating text.
        const char* text = block->wordText(0);
        const uint16_t lastWord = block->wordCount() - 1;
        const size_t textLength = block->wordText(lastWord) + block->wordTextLen(lastWord) + 1 - text;
        renderer.ensureSdCardFontReady(fontId, &text, &textLength, 1, false, false, styleMask);
      }

      const size_t lineStart = wordCount;
      const bool isRtl = block->getBlockStyle().isRtl;
      const int8_t characterSpacing = block->getBlockStyle().characterSpacing;
      const size_t remaining = capacity - lineStart;
      size_t rtlWordCount = 0;
      const int lineFont = TextBlock::renderFontId(renderer, block->blockFontId(fontId), fontId);
      const int rubyShift = block->getRubyShift(renderer.getFontAscenderSize(lineFont));
      for (uint16_t i = 0; i < block->wordCount(); ++i) {
        if (block->wordStartsParagraph(i)) paragraphStartPending = true;
        const char* text = block->wordText(i);
        if (!clippingText::hasVisibleText(text)) continue;

        const auto style = static_cast<EpdFontFamily::Style>(block->wordStyle(i) & ~EpdFontFamily::UNDERLINE);
        const int wordFont = TextBlock::renderFontId(renderer, block->wordFontId(i, fontId), fontId);
        const uint16_t rowStep = block->getSelectionRowStep();
        const auto laidOut = block->laidOutWord(i);
        const auto baseDir = static_cast<BidiUtils::BidiBaseDir>(BidiUtils::detectParagraphLevel(text, isRtl ? 1 : 0));
        int width = rowStep ? renderer.getTextAdvanceX(wordFont, laidOut, style, characterSpacing, baseDir,
                                                       GfxRenderer::TextMeasureMode::Rendered)
                            : renderer.getTextAdvanceX(wordFont, laidOut, style, characterSpacing);
        if (width <= 0) continue;
        if (i + 1 < block->wordCount() && block->wordXpos(i + 1) > block->wordXpos(i)) {
          width = std::min(width, static_cast<int>(block->wordXpos(i + 1) - block->wordXpos(i)));
        }

        if (!isRtl && wordCount == capacity) break;

        WordBox& word = isRtl ? words[lineStart + (rtlWordCount < remaining ? rtlWordCount : rtlWordCount % remaining)]
                              : words[wordCount++];
        word.lineX = static_cast<int16_t>(marginLeft + line.xPos);
        word.x = static_cast<int16_t>(word.lineX + block->wordXpos(i));
        word.y = static_cast<int16_t>(marginTop + line.yPos + rubyShift + block->wordYOffset(renderer, fontId, i));
        word.width = static_cast<int16_t>(width);
        // Paragraph direction does not override a Latin word's own direction.
        const bool wordRtl = BidiUtils::detectParagraphLevel(text, isRtl ? 1 : 0) == 1;
        word.logicalStartX = word.x + (wordRtl ? word.width : 0);
        word.logicalEndX = word.x + (wordRtl ? 0 : word.width);
        word.height = static_cast<int16_t>(rowStep ? std::min<int>(renderer.getLineHeight(wordFont), rowStep)
                                                   : renderer.getLineHeight(wordFont));
        word.row = rowCount;
        word.pageOffset = static_cast<uint8_t>(pageOffset);
        word.pageWordIndex = pageWordIndex++;
        word.startOffset = block->wordSourceRange(i).start;
        word.endOffset = block->wordSourceRange(i).end;
        word.text = text;
        word.sourceBlock = block;
        word.sourceWord = i;
        if (hasVisualFragments(word)) {
          for (const auto& fragment : *block->getVisualFragments()) {
            if (fragment.wordIndex != i) continue;
            word.x = static_cast<int16_t>(word.lineX + fragment.x);
            word.width = fragment.width;
            word.logicalStartX = static_cast<int16_t>(word.lineX + fragment.logicalStartX);
            word.logicalEndX = static_cast<int16_t>(word.lineX + fragment.logicalEndX);
            break;
          }
        }
        word.paragraphStart = false;
        word.isRtl = isRtl;
        word.discretionaryHyphen = block->wordHasDiscretionaryHyphen(i);
        if (isRtl) ++rtlWordCount;
      }
      if (isRtl) {
        const size_t stored = std::min(remaining, rtlWordCount);
        wordCount = lineStart + stored;
        if (rtlWordCount > remaining) {
          std::rotate(words.get() + lineStart, words.get() + lineStart + rtlWordCount % remaining,
                      words.get() + wordCount);
        }
        std::reverse(words.get() + lineStart, words.get() + wordCount);
      }
      if (wordCount > lineStart && paragraphStartPending) {
        // Whitespace-only tokens are skipped; keep their boundary on the first selectable logical word.
        const auto first =
            std::min_element(words.get() + lineStart, words.get() + wordCount,
                             [](const WordBox& a, const WordBox& b) { return a.startOffset < b.startOffset; });
        first->paragraphStart = true;
        paragraphStartPending = false;
      }
      if (wordCount != lineStart) ++rowCount;
      if (wordCount == capacity) {
        if (mode != Mode::DefinitionLookup) {
          LOG_ERR("CLIP", "Selectable word cap hit (%u); multi-page selection was truncated",
                  static_cast<unsigned>(capacity));
        }
        break;
      }
    }
    if (wordCount == capacity) break;
  }

  return true;
}

bool ClipSelectionActivity::hasVisualFragments(const WordBox& word) const {
  if (!word.sourceBlock) return false;
  const auto* fragments = word.sourceBlock->getVisualFragments();
  return fragments && std::any_of(fragments->begin(), fragments->end(),
                                  [&](const TextBlock::VisualFragment& f) { return f.wordIndex == word.sourceWord; });
}

void ClipSelectionActivity::restoreInitialSelection() {
  if (!initialSelection.valid) return;
  activeFragmentValid = false;
  for (size_t i = 0; i < wordCount; ++i) {
    const auto& word = words[i];
    // The definition viewer restores the whole range and original cursor
    // edge. The EPUB reader restores only the cursor.
    if (mode == Mode::DefinitionLookup && word.pageOffset == initialSelection.firstPage &&
        word.pageWordIndex == initialSelection.firstWord) {
      if (initialSelection.cursorAtStart)
        selected = static_cast<int>(i);
      else
        rangeStart = static_cast<int>(i);
    }
    if (word.pageOffset == initialSelection.lastPage && word.pageWordIndex == initialSelection.lastWord) {
      if (mode == Mode::DefinitionLookup && initialSelection.cursorAtStart)
        rangeStart = static_cast<int>(i);
      else
        selected = static_cast<int>(i);
    }
  }
  restoreFragmentIndex(initialSelection.fragmentIndex);
}

void ClipSelectionActivity::rememberFragmentAtX(const int index, const int x) {
  activeFragmentValid = false;
  if (index < 0 || index >= static_cast<int>(wordCount) || !hasVisualFragments(words[index])) return;
  int bestDistance = INT_MAX;
  int count = 0;
  forEachVisualSpan(words[index], [&](const int sx, const int width) {
    if (width <= 0) return;
    ++count;
    const int distance = x < sx ? sx - x : std::max(0, x - (sx + width - 1));
    if (distance < bestDistance) {
      bestDistance = distance;
      activeFragmentCenterX = sx + width / 2;
    }
  });
  activeFragmentValid = count > 1;
}

void ClipSelectionActivity::restoreFragmentIndex(const uint16_t index) {
  activeFragmentValid = false;
  if (index == UINT16_MAX || !hasVisualFragments(words[selected])) return;
  uint16_t ordinal = 0;
  int count = 0;
  forEachVisualSpan(words[selected], [&](const int sx, const int width) {
    if (ordinal++ == index && width > 0) {
      activeFragmentCenterX = sx + width / 2;
      activeFragmentValid = true;
    }
    if (width > 0) ++count;
  });
  if (count < 2) activeFragmentValid = false;
}

uint16_t ClipSelectionActivity::activeFragmentIndex() const {
  if (!activeFragmentValid || !hasVisualFragments(words[selected])) return UINT16_MAX;
  uint16_t ordinal = 0;
  uint16_t best = UINT16_MAX;
  int count = 0;
  int bestDistance = INT_MAX;
  forEachVisualSpan(words[selected], [&](const int sx, const int width) {
    if (width > 0) {
      ++count;
      const int distance = std::abs(activeFragmentCenterX - (sx + width / 2));
      if (distance < bestDistance) {
        bestDistance = distance;
        best = ordinal;
      }
    }
    ++ordinal;
  });
  return count > 1 ? best : UINT16_MAX;
}

int ClipSelectionActivity::closestInRow(const uint16_t row, const int centerX, int* fragmentCenter) const {
  int best = -1;
  int bestDistance = INT_MAX;
  for (int i = 0; i < static_cast<int>(wordCount); ++i) {
    if (words[i].row != row) continue;
    forEachVisualSpan(words[i], [&](const int sx, const int width) {
      if (width <= 0) return;
      const int distance = std::abs(sx + width / 2 - centerX);
      if (distance < bestDistance) {
        bestDistance = distance;
        best = i;
        if (fragmentCenter) *fragmentCenter = sx + width / 2;
      }
    });
  }
  return best;
}

int ClipSelectionActivity::wordAt(const int x, int y) const {
  y -= textOffset();
  constexpr int SLOP = 4;
  int nearest = -1;
  int nearestDistance = SLOP + 1;
  for (int i = 0; i < static_cast<int>(wordCount); ++i) {
    const WordBox& word = words[i];
    if (word.pageOffset != currentPageOffset) continue;
    const int verticalSlop = word.sourceBlock && word.sourceBlock->getSelectionRowStep() ? 0 : SLOP;
    if (y < word.y - verticalSlop || y >= word.y + word.height + verticalSlop) continue;
    forEachVisualSpan(word, [&](const int sx, const int width) {
      if (width <= 0) return;
      const int distance = x < sx ? sx - x : std::max(0, x - (sx + width - 1));
      if (distance < nearestDistance) {
        nearest = i;
        nearestDistance = distance;
      }
    });
    if (nearestDistance == 0) break;
  }
  return nearest;
}

int ClipSelectionActivity::dragWordAt(const int x, int y) const {
  y -= textOffset();
  int best = -1;
  Rect nearest{};
  for (int i = 0; i < static_cast<int>(wordCount); ++i) {
    const WordBox& word = words[i];
    if (word.pageOffset != currentPageOffset) continue;
    forEachVisualSpan(word, [&](const int sx, const int width) {
      const Rect candidate{sx, word.y, width, word.height};
      if (best < 0 || selectionGeometry::nearerWord(candidate, nearest, x, y)) {
        nearest = candidate;
        best = i;
      }
    });
  }
  return best;
}

bool ClipSelectionActivity::selectionContains(const int x, const int y) const {
  const int offset = textOffset();
  const WordBox* previous = nullptr;
  for (int i = std::min(rangeStart, selected); i <= std::max(rangeStart, selected); ++i) {
    const WordBox& word = words[i];
    if (word.pageOffset != currentPageOffset) continue;
    bool contains = false;
    forEachVisualSpan(word, [&](const int sx, const int width) {
      if (selectionGeometry::contains(Rect{sx, word.y + offset, width, word.height}, x, y)) contains = true;
    });
    if (contains) return true;
    if (previous && previous->row == word.row && !hasVisualFragments(word) && !hasVisualFragments(*previous)) {
      const int left = std::min(static_cast<int>(word.x), static_cast<int>(previous->x));
      const int right = std::max(word.x + word.width, previous->x + previous->width);
      if (selectionGeometry::contains(Rect{left, word.y + offset, right - left, word.height}, x, y)) return true;
    }
    previous = &word;
  }
  return false;
}

int ClipSelectionActivity::nextPageStartIndexForTouchDrag() const {
  if (!touchDragHasMoved || rangeStart < 0 || selected < rangeStart) return -1;

  const uint8_t currentPage = words[selected].pageOffset;
  for (int i = selected + 1; i < static_cast<int>(wordCount); ++i) {
    if (words[i].pageOffset > currentPage) return i;
  }
  return -1;
}

bool ClipSelectionActivity::isWithinCurrentPageEndDwellSlop(const int x, const int y) const {
  if (selected < 0 || selected >= static_cast<int>(wordCount)) return false;
  const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, true, false);
  if (selectionGeometry::atBottomEdge(safe, lineHeight, x, y)) return true;
  if (selected + 1 < static_cast<int>(wordCount) && words[selected + 1].pageOffset == currentPageOffset) return false;
  const WordBox& word = words[selected];
  const int wordY = word.y + textOffset();
  if (word.pageOffset != currentPageOffset || y < wordY - TOUCH_PAGE_END_DWELL_SLOP_PX ||
      y >= wordY + word.height + TOUCH_PAGE_END_DWELL_SLOP_PX)
    return false;
  bool nearWord = false;
  forEachVisualSpan(word, [&](const int sx, const int width) {
    if (x >= sx - TOUCH_PAGE_END_DWELL_SLOP_PX && x < sx + width + TOUCH_PAGE_END_DWELL_SLOP_PX) nearWord = true;
  });
  return nearWord;
}

void ClipSelectionActivity::moveVertical(const int direction) {
  const int targetRow = static_cast<int>(words[selected].row) + direction;
  if (targetRow < 0 || targetRow >= rowCount) return;
  const int referenceX = activeFragmentValid ? activeFragmentCenterX : words[selected].x + words[selected].width / 2;
  int nextCenterX = referenceX;
  const int next = closestInRow(static_cast<uint16_t>(targetRow), referenceX, &nextCenterX);
  if (next >= 0 && next != selected) {
    selectIndex(next);
    activeFragmentCenterX = nextCenterX;
    activeFragmentValid = true;
  }
}

void ClipSelectionActivity::selectIndex(const int index) {
  if (index < 0 || index >= static_cast<int>(wordCount) || index == selected) return;
  selected = index;
  activeFragmentValid = false;
  currentPageOffset = words[selected].pageOffset;
  requestUpdate();
}

void ClipSelectionActivity::moveToPage(const int pageOffset) {
  if (pageOffset < 0 || pageOffset >= static_cast<int>(pageCount()) || pageOffset == currentPageOffset) return;
  for (int i = 0; i < static_cast<int>(wordCount); ++i) {
    if (words[i].pageOffset == pageOffset) {
      selectIndex(i);
      return;
    }
  }
}

bool ClipSelectionActivity::buildSelectedText(const int first, const int last, std::string& text) const {
  text.clear();
  text.reserve(CLIPPING_TEXT_MAX);
  const size_t count = last - first + 1;
  auto order = makeUniqueNoThrow<uint16_t[]>(count);
  if (!order) {
    LOG_ERR("CLIP", "OOM: selection export order");
    return false;
  }
  bool allSourcesKnown = true;
  for (size_t i = 0; i < count; ++i) {
    order[i] = static_cast<uint16_t>(first + i);
    allSourcesKnown &= words[order[i]].startOffset != UINT32_MAX && words[order[i]].endOffset != UINT32_MAX;
  }
  // Keep navigation in visual order and export in logical source order.
  if (allSourcesKnown) {
    std::sort(order.get(), order.get() + count, [this](const uint16_t a, const uint16_t b) {
      if (words[a].startOffset == words[b].startOffset) return a < b;
      return words[a].startOffset < words[b].startOffset;
    });
  }
  for (size_t i = 0; i < count; ++i) {
    const WordBox& current = words[order[i]];
    const char* word = cleanWordStart(current.text);
    char separator = '\0';
    if (i > 0) {
      const WordBox& previous = words[order[i - 1]];
      const bool sourceKnown = previous.endOffset != UINT32_MAX && current.startOffset != UINT32_MAX;
      const bool separated = sourceKnown ? current.startOffset > previous.endOffset
                                         : current.row != previous.row || current.x > previous.x + previous.width + 2;
      if (current.paragraphStart) {
        separator = '\n';
      } else if (separated) {
        separator = ' ';
      }
    }
    if (!clippingText::append(text, word, separator, CLIPPING_TEXT_MAX, current.discretionaryHyphen)) {
      return false;
    }
  }
  return true;
}

void ClipSelectionActivity::confirmSelection(const ClippingResult::Action action) {
  if (rangeStart < 0) {
    rangeStart = selected;
    requestUpdate();
    return;
  }

  const int first = std::min(rangeStart, selected);
  const int last = std::max(rangeStart, selected);
  ClippingResult result;
  result.action = action;
  const auto heap = HalMemory::getDefaultHeap();
  // reserve() aborts on OOM; leave room for the sort order and error popup too.
  const size_t requiredHeap = CLIPPING_TEXT_MAX + 1 + (last - first + 1) * sizeof(uint16_t) + 1024;
  const bool lowMemory = heap.largestBlockBytes < CLIPPING_TEXT_MAX + 1 || heap.freeBytes < requiredHeap;
  if (lowMemory || !buildSelectedText(first, last, result.text)) {
    static constexpr StrId OPTIONS[] = {StrId::STR_BACK};
    actionPopup.show(lowMemory ? StrId::STR_MEMORY_ERROR : StrId::STR_CLIPPING_TOO_LONG, OPTIONS, 1, 0, [](int) {});
    requestUpdate();
    return;
  }
  result.startPageOffset = words[first].pageOffset;
  result.endPageOffset = words[last].pageOffset;
  result.startWordIndex = words[first].pageWordIndex;
  result.endWordIndex = words[last].pageWordIndex;
  result.wordCount = static_cast<uint16_t>(last - first + 1);
  result.cursorAtStart = selected < rangeStart;
  result.fragmentIndex = activeFragmentIndex();
  result.startOffset = UINT32_MAX;
  result.endOffset = 0;
  for (int i = first; i <= last; ++i) {
    if (words[i].startOffset == UINT32_MAX || words[i].endOffset == UINT32_MAX) {
      result.startOffset = result.endOffset = UINT32_MAX;
      break;
    }
    result.startOffset = std::min(result.startOffset, words[i].startOffset);
    result.endOffset = std::max(result.endOffset, words[i].endOffset);
  }
  setResult(std::move(result));
  finish();
}

void ClipSelectionActivity::cancel() {
  ActivityResult result;
  result.isCancelled = true;
  setResult(std::move(result));
  finish();
}

bool ClipSelectionActivity::handleHomeGesture() {
  cancel();
  return true;
}

void ClipSelectionActivity::loopButtons() {
  const uint8_t buttons = selectionInput.pollButtons(mappedInput, millis());
  if (buttons) {
    if (pendingButtonCount < pendingButtons.size()) {
      pendingButtons[pendingButtonCount++] = buttons;
    } else {
      LOG_ERR("CLIP", "Selection button queue full");
    }
  }

  RenderLock lock(RenderLock::Mode::Try);
  if (!lock.ownsLock()) return;
  size_t processed = 0;
  while (processed < pendingButtonCount) {
    if (handleButtons(pendingButtons[processed++])) break;
  }
  std::move(pendingButtons.begin() + processed, pendingButtons.begin() + pendingButtonCount, pendingButtons.begin());
  pendingButtonCount -= processed;
}

void ClipSelectionActivity::loop() {
  if (wordCount == 0 && !actionPopup.isActive()) {
    cancel();
    return;
  }
  if (!mappedInput.hasTouch()) {
    loopButtons();
    return;
  }

  RenderLock lock;
  if (actionPopup.handleInput(mappedInput, [this] { requestUpdate(); })) return;

  int touchX = 0;
  int touchY = 0;
  if (ignoreInitialTouch) {
    if (!mappedInput.isScreenTouchHeld(touchX, touchY)) ignoreInitialTouch = false;
    return;
  }
  if (!touchDragSelecting && mappedInput.wasScreenTapped(touchX, touchY)) {
    if (rangeStart >= 0) {
      const int action = actionAt(touchX, touchY);
      if (action >= 0) {
        confirmSelection(SELECTION_ACTIONS[firstAction() + action]);
        return;
      }
      const int first = std::min(rangeStart, selected);
      const int last = std::max(rangeStart, selected);
      const bool onStart = words[first].pageOffset == currentPageOffset &&
                           selectionGeometry::contains(handleRect(first, true), touchX, touchY);
      const bool onEnd = words[last].pageOffset == currentPageOffset &&
                         selectionGeometry::contains(handleRect(last, false), touchX, touchY);
      if (!onStart && !onEnd && !selectionContains(touchX, touchY)) cancel();
    } else {
      const int hit = wordAt(touchX, touchY);
      if (hit < 0) {
        cancel();
      } else {
        selected = rangeStart = hit;
        rememberFragmentAtX(hit, touchX);
        requestUpdate();
      }
    }
    return;
  }
  if (touchDragSelecting) {
    if (mappedInput.isScreenTouchHeld(touchX, touchY)) {
      const int deltaX = touchX - touchDragStartX;
      const int deltaY = touchY - touchDragStartY;
      touchDragHasMoved = touchDragHasMoved || deltaX >= TOUCH_DRAG_MOVEMENT_PX || deltaX <= -TOUCH_DRAG_MOVEMENT_PX ||
                          deltaY >= TOUCH_DRAG_MOVEMENT_PX || deltaY <= -TOUCH_DRAG_MOVEMENT_PX;

      const int dragX = touchX + dragOffsetX;
      const int hit = dragWordAt(dragX, touchY + dragOffsetY);
      if (hit >= 0) {
        selectIndex(hit);
        rememberFragmentAtX(hit, dragX);
      }

      // Hold at the bottom edge or on the final word to extend onto the next page.
      const int nextPageStart = nextPageStartIndexForTouchDrag();
      if (nextPageStart >= 0 && (isWithinCurrentPageEndDwellSlop(touchX, touchY) ||
                                 isWithinCurrentPageEndDwellSlop(touchX + dragOffsetX, touchY + dragOffsetY))) {
        const unsigned long now = millis();
        if (touchDragPageEndIndex != nextPageStart) {
          touchDragPageEndIndex = nextPageStart;
          touchDragPageEndHeldSince = now;
        } else if (now - touchDragPageEndHeldSince >= TOUCH_PAGE_ADVANCE_HOLD_MS) {
          touchDragPageEndIndex = -1;
          selectIndex(nextPageStart);
          dragOffsetX = dragOffsetY = 0;
        }
      } else {
        touchDragPageEndIndex = -1;
      }
      return;
    }
    touchDragSelecting = false;
    touchDragHasMoved = false;
    touchDragPageEndIndex = -1;
    requestUpdate();
    return;
  } else if (mappedInput.wasScreenTouchPressed(touchX, touchY)) {
    if (rangeStart >= 0) {
      const int first = std::min(rangeStart, selected);
      const int last = std::max(rangeStart, selected);
      const int endpoint = handleEndpointAt(touchX, touchY, first, last);
      if (endpoint < 0) return;
      const int index = endpoint == 0 ? first : last;
      selected = index;
      rangeStart = endpoint == 0 ? last : first;
      const int fragmentCenter = endpointFragmentCenter(words[index], endpoint == 0);
      rememberFragmentAtX(index, fragmentCenter);
      dragOffsetX = fragmentCenter - touchX;
      dragOffsetY = words[index].y + textOffset() + words[index].height / 2 - touchY;
      touchDragSelecting = true;
      touchDragHasMoved = false;
      touchDragStartX = touchX;
      touchDragStartY = touchY;
      touchDragPageEndIndex = -1;
      return;
    }
    const int hit = wordAt(touchX, touchY);
    if (hit >= 0) {
      selected = rangeStart = hit;
      rememberFragmentAtX(hit, touchX);
      dragOffsetX = 0;
      dragOffsetY = 0;
      touchDragSelecting = true;
      touchDragHasMoved = false;
      touchDragStartX = touchX;
      touchDragStartY = touchY;
      touchDragPageEndIndex = -1;
      requestUpdate();
    }
    return;
  }

  const uint8_t buttons = Input::buttonEdges(mappedInput);
  if (buttons & (Input::INPUT_BACK | Input::INPUT_CONFIRM)) {
    handleButtons(buttons);
    return;
  }

  const auto swipe = mappedInput.wasSwipe();
  if (swipe == MappedInputManager::SwipeDir::Left || swipe == MappedInputManager::SwipeDir::Up) {
    moveToPage(static_cast<int>(currentPageOffset) + 1);
    return;
  }
  if (swipe == MappedInputManager::SwipeDir::Right || swipe == MappedInputManager::SwipeDir::Down) {
    moveToPage(static_cast<int>(currentPageOffset) - 1);
    return;
  }

  handleButtons(buttons);
}

bool ClipSelectionActivity::handleButtons(const uint8_t buttons) {
  if (actionPopup.handleButtons(buttons & Input::INPUT_PREVIOUS, buttons & Input::INPUT_NEXT,
                                buttons & Input::INPUT_CONFIRM, buttons & Input::INPUT_BACK,
                                [this] { requestUpdate(); }))
    return true;

  if (buttons & Input::INPUT_BACK) {
    if (rangeStart >= 0 && mode != Mode::DefinitionLookup) {
      rangeStart = -1;
      requestUpdate();
    } else {
      cancel();
    }
    return true;
  }

  if (buttons & Input::INPUT_CONFIRM) {
    confirmSelection(isLookup() ? ClippingResult::Action::Lookup : ClippingResult::Action::Clip);
    return true;
  }

  const int next =
      selectionGeometry::horizontalIndex(selected, static_cast<int>(wordCount), buttons & Input::INPUT_LEFT,
                                         buttons & Input::INPUT_RIGHT, words[selected].isRtl);
  if (next != selected) {
    selectIndex(next);
  } else if (buttons & Input::INPUT_UP) {
    moveVertical(-1);
  } else if (buttons & Input::INPUT_DOWN) {
    moveVertical(1);
  }
  return false;
}

int ClipSelectionActivity::endpointFragmentCenter(const WordBox& word, const bool start) const {
  const int endpoint = start ? word.logicalStartX : word.logicalEndX;
  int center = word.x + word.width / 2;
  int bestDistance = INT_MAX;
  forEachVisualSpan(word, [&](const int sx, const int width) {
    if (width <= 0) return;
    const int distance = endpoint < sx ? sx - endpoint : std::max(0, endpoint - (sx + width));
    if (distance < bestDistance) {
      bestDistance = distance;
      center = sx + width / 2;
    }
  });
  return center;
}

Rect ClipSelectionActivity::handleRect(const int index, const bool start) const {
  const WordBox& word = words[index];
  const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, true, false);
  const int size = std::max(24, UITheme::getInstance().getMetrics().verticalSpacing * 2);
  // Handle direction follows this word's mapped logical edges, not the
  // paragraph direction used for horizontal navigation.
  const bool left = start != (word.logicalStartX > word.logicalEndX);
  const int edge = start ? word.logicalStartX : word.logicalEndX;
  return Rect{std::clamp(edge - (left ? size : 0), safe.x, safe.x + safe.width - size),
              std::clamp(word.y + textOffset() + word.height, safe.y, safe.y + safe.height - size), size, size};
}

int ClipSelectionActivity::handleEndpointAt(const int x, const int y, const int first, const int last) const {
  int best = -1;
  int bestDistance = INT_MAX;
  for (int endpoint = 0; endpoint < 2; ++endpoint) {
    const int index = endpoint == 0 ? first : last;
    if (words[index].pageOffset != currentPageOffset) continue;
    if (!selectionGeometry::contains(handleRect(index, endpoint == 0), x, y)) continue;
    const int edge = endpoint == 0 ? words[index].logicalStartX : words[index].logicalEndX;
    const int distance = std::abs(x - edge);
    if (distance < bestDistance) {
      bestDistance = distance;
      best = endpoint;
    }
  }
  return best;
}

int ClipSelectionActivity::selectionTop() const {
  const int first = std::min(rangeStart, selected);
  const int last = std::max(rangeStart, selected);
  int top = renderer.getScreenHeight();
  for (int i = first; i <= last; ++i) {
    if (words[i].pageOffset == currentPageOffset) top = std::min(top, static_cast<int>(words[i].y));
  }
  return top;
}

int ClipSelectionActivity::selectionBottom() const {
  const int first = std::min(rangeStart, selected);
  const int last = std::max(rangeStart, selected);
  int bottom = 0;
  for (int i = first; i <= last; ++i) {
    if (words[i].pageOffset == currentPageOffset)
      bottom = std::max(bottom, static_cast<int>(words[i].y + words[i].height));
  }
  return bottom;
}

int ClipSelectionActivity::actionAt(const int x, const int y) const {
  return selectionGeometry::actionAt(actionRect(), UITheme::getInstance().getMetrics().menuSpacing, x, y,
                                     actionCount());
}

Rect ClipSelectionActivity::actionRect() const {
  Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, true, false);
  const auto& metrics = UITheme::getInstance().getMetrics();
  int top, right, bottom, left;
  renderer.getOrientedViewableTRBL(&top, &right, &bottom, &left);
  const int rightEdge = std::min(safe.x + safe.width, renderer.getScreenWidth() - right);
  const int bottomEdge = std::min(safe.y + safe.height, renderer.getScreenHeight() - bottom);
  safe.x = std::max(safe.x, left);
  safe.y = std::max(safe.y, top) + std::max(metrics.topPadding, metrics.verticalSpacing);
  safe.width = rightEdge - safe.x;
  safe.height = bottomEdge - safe.y;
  const int font = uiScaleSpec().smallFontId;
  const int labelWidth =
      std::max({renderer.getTextWidth(font, tr(STR_LOOKUP)), renderer.getTextWidth(font, tr(STR_CLIP)),
                renderer.getTextWidth(font, tr(STR_BOOKMARK_OPTION))});
  const int padding = metrics.menuSpacing;
  const int count = actionCount();
  const int width = std::min(safe.width, count * (labelWidth + padding * 2) + padding * (count + 1));
  const int lines = labelWidth > (width - padding * (count + 1)) / count ? 2 : 1;
  const int height = std::max(36, renderer.getLineHeight(font) * lines + padding * 2);
  int first = std::min(rangeStart, selected);
  const int last = std::max(rangeStart, selected);
  while (first < last && words[first].pageOffset < currentPageOffset) ++first;
  const int wordHeight = words[first].height > 0 ? words[first].height : lineHeight;
  const int handleSize = std::max(24, metrics.verticalSpacing * 2);
  return selectionGeometry::actions(safe, selectionTop(), height + padding * 2, metrics.verticalSpacing, width,
                                    words[first].x - padding, selectionBottom(), wordHeight, handleSize,
                                    words[first].y);
}

int ClipSelectionActivity::textOffset() const {
  if (!mappedInput.hasTouch() && wordCount) {
    const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, true, false);
    const WordBox& cursor = words[selected];
    return selectionGeometry::keepVisible(cursor.y, cursor.height, safe.y, safe.height);
  }
  return 0;
}

int ClipSelectionActivity::textXOffset() const {
  if (mappedInput.hasTouch() || !wordCount) return 0;
  const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, true, false);
  const WordBox& cursor = words[selected];
  return selectionGeometry::keepVisible(cursor.x, cursor.width, safe.x, safe.width);
}

void ClipSelectionActivity::ditherGapBetween(const WordBox& a, const WordBox& b, const int offsetX,
                                             const int offset) const {
  if (a.row != b.row || a.pageOffset != b.pageOffset || hasVisualFragments(a) || hasVisualFragments(b)) return;
  const int leftRight = std::min(a.x + a.width, b.x + b.width);
  const int rightLeft = std::max(a.x, b.x);
  if (leftRight < rightLeft) {
    renderer.fillRectDither(leftRight + offsetX, a.y + offset, rightLeft - leftRight, a.height, Color::LightGray,
                            GfxRenderer::DitherMode::PreserveInk);
  }
}

bool ClipSelectionActivity::renderIncremental() {
  if (actionPopup.isActive() || mappedInput.hasTouch()) return false;
  if (lastRenderedPageOffset < 0 || lastRenderedPageOffset != currentPageOffset) return false;
  const int offset = textOffset();
  const int offsetX = textXOffset();
  if (offset != lastRenderedTextOffset || offsetX != lastRenderedTextXOffset) return false;
  if (lastRenderedSelected < 0 || lastRenderedSelected >= static_cast<int>(wordCount)) return false;
  if (selected < 0 || selected >= static_cast<int>(wordCount)) return false;
  const bool startingRange = lastRenderedRangeStart < 0 && rangeStart == selected && selected == lastRenderedSelected;
  if (rangeStart != lastRenderedRangeStart && !startingRange) return false;
  if (selected == lastRenderedSelected && rangeStart == lastRenderedRangeStart) return true;

  const int firstOld =
      lastRenderedRangeStart < 0 ? lastRenderedSelected : std::min(lastRenderedRangeStart, lastRenderedSelected);
  const int lastOld =
      lastRenderedRangeStart < 0 ? lastRenderedSelected : std::max(lastRenderedRangeStart, lastRenderedSelected);
  const int firstNew = rangeStart < 0 ? selected : std::min(rangeStart, selected);
  const int lastNew = rangeStart < 0 ? selected : std::max(rangeStart, selected);
  if (words[firstOld].pageOffset != currentPageOffset || words[lastOld].pageOffset != currentPageOffset ||
      words[firstNew].pageOffset != currentPageOffset || words[lastNew].pageOffset != currentPageOffset)
    return false;

  const auto& page = pageAt(currentPageOffset);
  // Cached images bypass the logical clip; their polarity restoration needs a full repaint.
  if (selected != lastRenderedSelected && page.hasImages()) return false;
  int left = INT_MAX, top = INT_MAX, right = INT_MIN, bottom = INT_MIN;
  if (selected != lastRenderedSelected) {
    for (int i = 0; i < static_cast<int>(wordCount); ++i) {
      const auto& word = words[i];
      if (word.pageOffset != currentPageOffset) continue;
      const bool wasSelected = i >= firstOld && i <= lastOld;
      const bool isSelected = i >= firstNew && i <= lastNew;
      if (i != selected && i != lastRenderedSelected && wasSelected == isSelected) continue;
      // Include the adjacent gaps; shrinking a range must remove their highlight too.
      for (int j = std::max(0, i - 1); j <= std::min(static_cast<int>(wordCount) - 1, i + 1); ++j) {
        const auto& neighbor = words[j];
        if (neighbor.pageOffset != currentPageOffset || neighbor.row != word.row) continue;
        forEachVisualSpan(neighbor, [&](const int sx, const int width) {
          left = std::min(left, sx + offsetX);
          right = std::max(right, sx + offsetX + width);
        });
        top = std::min(top, neighbor.y + offset);
        bottom = std::max(bottom, neighbor.y + offset + neighbor.height);
      }
    }
  }
  const auto clip = renderer.getClipRect();
  const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, true, false);
  left = std::max({left, clip[0], safe.x});
  top = std::max({top, clip[1], safe.y});
  right = std::min({right, clip[0] + clip[2], safe.x + safe.width});
  bottom = std::min({bottom, clip[1] + clip[3], safe.y + safe.height});
  if (left < right && top < bottom) {
    renderer.setClipRect(left, top, right - left, bottom - top);
    auto scope = renderer.getFontCacheManager()->createPrewarmScope();
    page.render(renderer, fontId, marginLeft + offsetX, marginTop + offset);
    scope.endScanAndPrewarm();
    renderer.fillRect(left, top, right - left, bottom - top, false);
    EpubReaderUtils::renderPage(renderer, page, fontId, marginLeft + offsetX, marginTop + offset);
    drawSelection();
    renderer.setClipRect(clip[0], clip[1], clip[2], clip[3]);
  }
  const auto labels = mappedInput.mapLabels(
      tr(STR_BACK), rangeStart < 0 ? tr(STR_SELECT) : (isLookup() ? tr(STR_LOOKUP) : tr(STR_DONE)), tr(STR_DIR_LEFT),
      tr(STR_DIR_RIGHT));
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  renderer.displayBuffer(HalDisplay::FAST_REFRESH);
  lastRenderedSelected = selected;
  lastRenderedRangeStart = rangeStart;
  return true;
}

void ClipSelectionActivity::drawSelection() const {
  const int offset = textOffset();
  const int offsetX = textXOffset();
  const int first = rangeStart < 0 ? selected : std::min(rangeStart, selected);
  const int last = rangeStart < 0 ? selected : std::max(rangeStart, selected);
  const WordBox* previous = nullptr;
  for (int i = first; i <= last; ++i) {
    const WordBox& word = words[i];
    if (word.pageOffset != currentPageOffset) continue;
    if (previous) ditherGapBetween(*previous, word, offsetX, offset);
    forEachVisualSpan(word, [&](const int sx, const int width) {
      renderer.fillRectDither(sx + offsetX, word.y + offset, width, word.height, Color::LightGray,
                              GfxRenderer::DitherMode::PreserveInk);
    });
    previous = &word;
  }
  if (rangeStart >= 0 && mappedInput.hasTouch()) {
    if (words[first].pageOffset == currentPageOffset)
      GUI.drawSelectionHandle(renderer, handleRect(first, true),
                              words[first].logicalStartX <= words[first].logicalEndX);
    if (words[last].pageOffset == currentPageOffset)
      GUI.drawSelectionHandle(renderer, handleRect(last, false), words[last].logicalStartX > words[last].logicalEndX);
    if (!touchDragSelecting) GUI.drawSelectionActions(renderer, actionRect(), actionCount(), firstAction());
  } else {
    const WordBox& cursor = words[selected];
    forEachVisualSpan(cursor, [&](const int sx, const int width) {
      renderer.drawRect(sx + offsetX, cursor.y + offset, width, cursor.height, true);
    });
  }
}

void ClipSelectionActivity::render(RenderLock&&) {
  if (actionPopup.processRender(renderer, mappedInput)) {
    lastRenderedPageOffset = -1;
    return;
  }

  if (renderIncremental()) {
    return;
  }

  const int offset = textOffset();
  const int offsetX = textXOffset();
  renderer.clearScreen();
  const auto clip = renderer.getClipRect();
  const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, true, false);
  renderer.setClipRect(safe.x, safe.y, safe.width, safe.height);
  auto* fcm = renderer.getFontCacheManager();
  auto scope = fcm->createPrewarmScope();
  pageAt(currentPageOffset).render(renderer, fontId, marginLeft + offsetX, marginTop + offset);
  scope.endScanAndPrewarm();
  EpubReaderUtils::renderPage(renderer, pageAt(currentPageOffset), fontId, marginLeft + offsetX, marginTop + offset);
  if (wordCount != 0) drawSelection();
  renderer.setClipRect(clip[0], clip[1], clip[2], clip[3]);

  const auto labels = mappedInput.mapLabels(
      tr(STR_BACK), rangeStart < 0 ? tr(STR_SELECT) : (isLookup() ? tr(STR_LOOKUP) : tr(STR_DONE)), tr(STR_DIR_LEFT),
      tr(STR_DIR_RIGHT));
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  renderer.displayBuffer();

  lastRenderedPageOffset = currentPageOffset;
  lastRenderedTextOffset = offset;
  lastRenderedTextXOffset = offsetX;
  lastRenderedRangeStart = rangeStart;
  lastRenderedSelected = selected;
}
