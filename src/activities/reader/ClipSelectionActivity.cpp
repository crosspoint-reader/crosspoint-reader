#include "ClipSelectionActivity.h"

#include <Arduino.h>
#include <Epub/PageTextExtractor.h>
#include <Epub/blocks/VerticalTextBlock.h>
#include <FontCacheManager.h>
#include <GfxRenderer.h>
#include <HalMemory.h>
#include <I18n.h>
#include <Logging.h>
#include <Memory.h>
#include <Utf8.h>

#include <algorithm>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <numeric>

#include "ClippingStore.h"
#include "MappedInputManager.h"
#include "activities/ActivityResult.h"
#include "clippings/ClippingText.h"
#include "clippings/SelectionGeometry.h"
#include "components/UIScale.h"
#include "components/UITheme.h"
#include "util/GeminiConfig.h"
#include "util/WordSelectionInput.h"

using Input = WordSelectionInput;

namespace {

constexpr int TOUCH_DRAG_MOVEMENT_PX = 4;
constexpr unsigned long TOUCH_PAGE_ADVANCE_HOLD_MS = 1000;
constexpr int TOUCH_PAGE_END_DWELL_SLOP_PX = 8;
// What each BaseTheme selection action does, in its slot order (Define, Translate, Clip, Save).
constexpr ClippingResult::Action SELECTION_ACTIONS[BaseTheme::SELECTION_ACTION_COUNT] = {
    ClippingResult::Action::Lookup, ClippingResult::Action::Translate, ClippingResult::Action::Clip,
    ClippingResult::Action::Bookmark};
static_assert(SELECTION_ACTIONS[BaseTheme::SELECTION_ACTION_TRANSLATE] == ClippingResult::Action::Translate,
              "BaseTheme's Translate slot must match this table");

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
                                             const int marginTop, const int readerFontId, const int initialX,
                                             const int initialY)
    : Activity("ClipSelection", renderer, mappedInput),
      pages(std::move(pages)),
      marginLeft(marginLeft),
      marginTop(marginTop),
      initialX(initialX),
      initialY(initialY),
      fontId(readerFontId) {}

ClipSelectionActivity::ClipSelectionActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, VerticalPage page,
                                             const bool furigana, const int marginLeft, const int marginTop,
                                             const int readerFontId, const int initialX, const int initialY)
    : Activity("ClipSelection", renderer, mappedInput),
      marginLeft(marginLeft),
      marginTop(marginTop),
      initialX(initialX),
      initialY(initialY),
      ownedVerticalPage(std::move(page)),
      verticalPage(&ownedVerticalPage),
      furigana(furigana),
      fontId(readerFontId) {}

void ClipSelectionActivity::onEnter() {
  Activity::onEnter();
  actions_ = BaseTheme::selectionActions(gemini::hasKey());
  lineHeight = renderer.getLineHeight(fontId);
  if (!extractWords()) {
    // Out of memory, not "nothing here": say so instead of closing silently.
    ClippingResult unavailable;
    unavailable.action = ClippingResult::Action::Unavailable;
    setResult(std::move(unavailable));
    finish();
    return;
  }
  if (wordCount == 0) {
    LOG_ERR("CLIP", "No selectable words on current page");
    cancel();
    return;
  }
  uint16_t firstPageRows = 0;
  for (size_t i = 0; i < wordCount; ++i) {
    const WordBox& word = words[i];
    if (word.pageOffset != 0) break;
    firstPageRows = std::max<uint16_t>(firstPageRows, static_cast<uint16_t>(word.row + 1));
  }
  const int middle =
      closestInRow(firstPageRows / 2, vertical() ? renderer.getScreenHeight() / 2 : renderer.getScreenWidth() / 2);
  if (middle >= 0) selected = middle;
  if (initialX >= 0) {
    // The reader takes a press up to half a line from the text; start on the nearest word.
    int hit = wordAt(initialX, initialY);
    if (hit < 0) hit = dragWordAt(initialX, initialY);
    if (hit < 0) {
      cancel();
      return;
    }
    selected = rangeStart = hit;
    if (dragFromX >= 0) {
      // The drag a lookup panel handed over: same state as pressing one of this screen's handles,
      // and already moving -- the first paint is the drag style, so the first sample that arrives
      // takes the incremental path instead of paying a second full render to switch to it.
      dragOffsetX = words[hit].x + words[hit].width / 2 - dragFromX;
      dragOffsetY = words[hit].y + textOffset() + words[hit].height / 2 - dragFromY;
      touchDragSelecting = true;
      touchDragHasMoved = true;
      touchDragStartX = dragFromX;
      touchDragStartY = dragFromY;
      touchDragPageEndIndex = -1;
    } else {
      ignoreInitialTouch = true;
    }
  }
  requestUpdate();
}

bool ClipSelectionActivity::extractWords() {
  if (vertical()) return extractVerticalCells();
  wordCount = 0;
  // Room for every word of the first page, so a dense page can be selected to its end.
  size_t firstPageWords = 0;
  if (!pages.empty()) {
    for (const auto& element : pages[0]->elements) {
      if (element->getTag() != TAG_PageLine) continue;
      const auto& block = static_cast<const PageLine&>(*element).getBlock();
      if (block && block->valid()) firstPageWords += block->wordCount();
    }
  }
  const size_t capacity = std::min<size_t>(UINT16_MAX, std::max<size_t>(MAX_SELECTABLE_WORDS, firstPageWords + 10));
  words = makeUniqueNoThrow<WordBox[]>(capacity);
  if (!words) {
    LOG_ERR("CLIP", "OOM: selection words (%u bytes)", static_cast<unsigned>(capacity * sizeof(WordBox)));
    return false;
  }
  rowCount = 0;
  const bool needsFontPrewarm = renderer.isSdCardFont(fontId);
  bool paragraphStartPending = false;

  for (size_t pageOffset = 0; pageOffset < pages.size(); ++pageOffset) {
    uint16_t pageWordIndex = 0;
    for (const auto& element : pages[pageOffset]->elements) {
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
      const size_t remaining = capacity - lineStart;
      size_t rtlWordCount = 0;
      const int rubyShift =
          block->getRubyShift(renderer.getFontAscenderSize(fontId), ruby::horizontalScale(renderer, fontId));
      for (uint16_t i = 0; i < block->wordCount(); ++i) {
        if (block->wordStartsParagraph(i)) paragraphStartPending = true;
        const char* text = block->wordText(i);
        if (!clippingText::hasVisibleText(text)) continue;

        const auto style = static_cast<EpdFontFamily::Style>(block->wordStyle(i) & ~EpdFontFamily::UNDERLINE);
        const ClippingWordFont wordFont = clippingWordFont(*block, i, fontId);
        int width = clippingWordWidth(renderer, wordFont, block->laidOutWord(i), style);
        if (width <= 0) continue;
        if (i + 1 < block->wordCount() && block->wordXpos(i + 1) > block->wordXpos(i)) {
          width = std::min(width, static_cast<int>(block->wordXpos(i + 1) - block->wordXpos(i)));
        }

        if (!isRtl && wordCount == capacity) break;

        WordBox& word = isRtl ? words[lineStart + (rtlWordCount < remaining ? rtlWordCount : rtlWordCount % remaining)]
                              : words[wordCount++];
        word.x = static_cast<int16_t>(marginLeft + line.xPos + block->wordXpos(i));
        word.y = static_cast<int16_t>(marginTop + line.yPos + rubyShift);
        word.width = static_cast<int16_t>(width);
        word.height = static_cast<int16_t>(lineHeight);
        word.row = rowCount;
        word.pageOffset = static_cast<uint8_t>(pageOffset);
        word.pageWordIndex = pageWordIndex++;
        word.startOffset = block->wordSourceRange(i).start;
        word.endOffset = block->wordSourceRange(i).end;
        word.text = text;
        word.style = style;
        word.font = wordFont;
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
        // The capacity holds the whole first page, so this only limits how far a selection reaches.
        LOG_DBG("CLIP", "Selection can reach %u words, to page +%u", static_cast<unsigned>(capacity),
                static_cast<unsigned>(pageOffset));
        break;
      }
    }
    if (wordCount == capacity) break;
  }

  // Tight line spacing packs rows closer than a line height. The selection is XOR-inverted, so a
  // box reaching into the next row would flip the overlap twice and leave a white seam.
  for (size_t i = 0, next = 0; i < wordCount; ++i) {
    if (next <= i) {
      next = i + 1;
      while (next < wordCount && words[next].row == words[i].row) ++next;
    }
    if (next < wordCount && words[next].pageOffset == words[i].pageOffset) {
      const int pitch = words[next].y - words[i].y;
      if (pitch > 0 && pitch < words[i].height) words[i].height = static_cast<int16_t>(pitch);
    }
  }
  return true;
}

// Bulk-loads the page's glyphs the way the reader does before it draws (prewarmVerticalPageGlyphs);
// otherwise every glyph of the page resolves one at a time through the SD miss path. Runs before
// anything measures text in this font, and again before a redraw. It claims page slots, so it
// needs heap room.
void ClipSelectionActivity::prewarmVerticalPage() {
  auto* fcm = renderer.getFontCacheManager();
  if (!fcm || ESP.getMaxAllocHeap() < 12 * 1024) return;
  fcm->clearCache();
  uint8_t styleMask = std::accumulate(
      verticalPage->glyphs.begin(), verticalPage->glyphs.end(), uint8_t{0},
      [](const uint8_t m, const VerticalGlyph& g) { return static_cast<uint8_t>(m | (1u << (g.style & 0x03))); });
  if (styleMask == 0) styleMask = 1 << EpdFontFamily::REGULAR;
  const std::string pageText = PageTextExtractor::fromVerticalPage(*verticalPage);
  fcm->prewarmCache(fontId, pageText.c_str(), styleMask, /*accumulate=*/false);
}

size_t ClipSelectionActivity::verticalCellBytes() { return MAX_SELECTABLE_CELLS * (sizeof(WordBox) + 5); }

bool ClipSelectionActivity::extractVerticalCells() {
  wordCount = 0;
  rowCount = 0;
  // The boxes are the largest block this screen needs; claim them before the font prewarm
  // scatters its caches across the heap.
  words = makeUniqueNoThrow<WordBox[]>(MAX_SELECTABLE_CELLS);
  // Five bytes per cell is the most a single codepoint and its NUL can take.
  verticalTextPool = makeUniqueNoThrow<char[]>(MAX_SELECTABLE_CELLS * 5);
  if (!words || !verticalTextPool) {
    LOG_ERR("CLIP", "OOM: vertical selection cells (%u bytes)", static_cast<unsigned>(verticalCellBytes()));
    return false;
  }
  prewarmVerticalPage();
  struct Ctx {
    ClipSelectionActivity* self;
    size_t poolUsed = 0;
  } ctx{this};
  forEachVerticalClipCell(
      renderer, *verticalPage, fontId, marginLeft, marginTop, &ctx,
      [](void* raw, const VerticalClipCell& cell) {
        auto& ctx = *static_cast<Ctx*>(raw);
        auto& self = *ctx.self;
        if (self.wordCount == MAX_SELECTABLE_CELLS) {
          LOG_ERR("CLIP", "Selectable cell cap hit (%u); page truncated", static_cast<unsigned>(MAX_SELECTABLE_CELLS));
          return false;
        }
        const VerticalGlyph& g = self.verticalPage->glyphs[cell.glyphIndex];
        WordBox& word = self.words[self.wordCount];
        word.x = cell.x;
        word.y = cell.y;
        word.width = cell.width;
        word.height = cell.height;
        word.row = cell.column;
        word.pageOffset = 0;
        word.pageWordIndex = static_cast<uint16_t>(self.wordCount);
        word.startOffset = cell.startOffset;
        word.endOffset = cell.endOffset;
        if (g.renderKind == VerticalGlyph::RotatedRun || g.renderKind == VerticalGlyph::UprightRun) {
          word.text = self.verticalPage->glyphText(g);  // the page's text pool outlives this activity
        } else {
          char* out = self.verticalTextPool.get() + ctx.poolUsed;
          const int len = utf8EncodeCodepoint(g.codepoint, out);
          out[len] = '\0';
          ctx.poolUsed += static_cast<size_t>(len) + 1;
          word.text = out;
        }
        word.style = static_cast<EpdFontFamily::Style>(g.style);
        word.font = {self.fontId, TextBlock::WORD_SCALE_ONE, 0};
        word.paragraphStart = cell.paragraphStart;
        word.isRtl = false;
        word.discretionaryHyphen = false;
        self.wordCount++;
        self.rowCount = std::max<uint16_t>(self.rowCount, static_cast<uint16_t>(cell.column + 1));
        return true;
      },
      cellPx);
  return true;
}

int ClipSelectionActivity::closestInRow(const uint16_t row, const int center) const {
  int best = -1;
  int bestDistance = INT_MAX;
  for (int i = 0; i < static_cast<int>(wordCount); ++i) {
    if (words[i].row != row) continue;
    const int distance = vertical() ? std::abs(words[i].y + words[i].height / 2 - center)
                                    : std::abs(words[i].x + words[i].width / 2 - center);
    if (distance < bestDistance) {
      bestDistance = distance;
      best = i;
    }
  }
  return best;
}

int ClipSelectionActivity::wordAt(const int x, int y) const {
  y -= textOffset();
  constexpr int SLOP = 4;
  for (int i = 0; i < static_cast<int>(wordCount); ++i) {
    const WordBox& word = words[i];
    if (word.pageOffset != currentPageOffset) continue;
    if (x >= word.x - SLOP && x < word.x + word.width + SLOP && y >= word.y - SLOP && y < word.y + word.height + SLOP) {
      return i;
    }
  }
  return -1;
}

int ClipSelectionActivity::dragWordAt(const int x, int y) const {
  y -= textOffset();
  int best = -1;
  Rect nearest{};
  for (int i = 0; i < static_cast<int>(wordCount); ++i) {
    const WordBox& word = words[i];
    if (word.pageOffset != currentPageOffset) continue;
    // nearerWord ranks by row distance first; a vertical page's rows are columns, so transpose.
    const Rect candidate =
        vertical() ? Rect{word.y, word.x, word.height, word.width} : Rect{word.x, word.y, word.width, word.height};
    if (best < 0 || (vertical() ? selectionGeometry::nearerWord(candidate, nearest, y, x)
                                : selectionGeometry::nearerWord(candidate, nearest, x, y))) {
      nearest = candidate;
      best = i;
    }
  }
  return best;
}

bool ClipSelectionActivity::selectionContains(const int x, const int y) const {
  const int offset = textOffset();
  const WordBox* previous = nullptr;
  for (int i = std::min(rangeStart, selected); i <= std::max(rangeStart, selected); ++i) {
    const WordBox& word = words[i];
    if (word.pageOffset != currentPageOffset) continue;
    if (vertical()) {
      int top = word.y;
      int bottom = word.y + word.height;
      if (previous && previous->row == word.row) {
        top = std::min(top, static_cast<int>(previous->y));
        bottom = std::max(bottom, previous->y + previous->height);
      }
      if (selectionGeometry::contains(Rect{word.x, top + offset, word.width, bottom - top}, x, y)) return true;
      previous = &word;
      continue;
    }
    int left = word.x;
    int right = word.x + word.width;
    if (previous && previous->row == word.row) {
      left = std::min(left, static_cast<int>(previous->x));
      right = std::max(right, previous->x + previous->width);
    }
    if (selectionGeometry::contains(Rect{left, word.y + offset, right - left, word.height}, x, y)) return true;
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
  return word.pageOffset == currentPageOffset && x >= word.x - TOUCH_PAGE_END_DWELL_SLOP_PX &&
         x < word.x + word.width + TOUCH_PAGE_END_DWELL_SLOP_PX && y >= wordY - TOUCH_PAGE_END_DWELL_SLOP_PX &&
         y < wordY + word.height + TOUCH_PAGE_END_DWELL_SLOP_PX;
}

void ClipSelectionActivity::moveVertical(const int direction) {
  const int targetRow = static_cast<int>(words[selected].row) + direction;
  if (targetRow < 0 || targetRow >= rowCount) return;
  const WordBox& cursor = words[selected];
  const int next = closestInRow(static_cast<uint16_t>(targetRow),
                                vertical() ? cursor.y + cursor.height / 2 : cursor.x + cursor.width / 2);
  if (next >= 0 && next != selected) {
    selectIndex(next);
  }
}

void ClipSelectionActivity::selectIndex(const int index) {
  if (index < 0 || index >= static_cast<int>(wordCount) || index == selected) return;
  selected = index;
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
  if (words[first].pageOffset == 0) {
    result.firstWordX = static_cast<int16_t>(words[first].x + words[first].width / 2);
    result.firstWordY = static_cast<int16_t>(words[first].y + textOffset() + words[first].height / 2);
  }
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

  RenderLock lock(RenderLock::Try{});
  if (!lock.held()) return;
  size_t processed = 0;
  while (processed < pendingButtonCount) {
    if (handleButtons(pendingButtons[processed++])) break;
  }
  std::move(pendingButtons.begin() + processed, pendingButtons.begin() + pendingButtonCount, pendingButtons.begin());
  pendingButtonCount -= processed;
}

void ClipSelectionActivity::loop() {
  if (wordCount == 0) return;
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
      const int action =
          selectionGeometry::actionAt(actionRect(), BaseTheme::selectionActionWidths(renderer, actions_),
                                      actions_.count, BaseTheme::SELECTION_ACTION_SLOT_GAP_PX, touchX, touchY);
      if (action >= 0) {
        confirmSelection(SELECTION_ACTIONS[actions_.kinds[action]]);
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

      const int hit = dragWordAt(touchX + dragOffsetX, touchY + dragOffsetY);
      if (hit >= 0) {
        selectIndex(hit);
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
      for (int endpoint = 0; endpoint < 2; ++endpoint) {
        const int index = endpoint == 0 ? first : last;
        if (words[index].pageOffset != currentPageOffset) continue;
        const Rect handle = handleRect(index, endpoint == 0);
        if (touchX < handle.x || touchX >= handle.x + handle.width || touchY < handle.y ||
            touchY >= handle.y + handle.height)
          continue;
        selected = index;
        rangeStart = endpoint == 0 ? last : first;
        dragOffsetX = words[index].x + words[index].width / 2 - touchX;
        dragOffsetY = words[index].y + textOffset() + words[index].height / 2 - touchY;
        touchDragSelecting = true;
        touchDragHasMoved = false;
        touchDragStartX = touchX;
        touchDragStartY = touchY;
        touchDragPageEndIndex = -1;
        return;
      }
      // After the handles: one under the action bar must still be draggable.
      if (selectionGeometry::actionAt(actionRect(), BaseTheme::selectionActionWidths(renderer, actions_),
                                      actions_.count, BaseTheme::SELECTION_ACTION_SLOT_GAP_PX, touchX, touchY) >= 0)
        return;
      return;
    }
    const int hit = wordAt(touchX, touchY);
    if (hit >= 0) {
      selected = rangeStart = hit;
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
    if (rangeStart >= 0) {
      rangeStart = -1;
      requestUpdate();
    } else {
      cancel();
    }
    return true;
  }

  if (buttons & Input::INPUT_CONFIRM) {
    confirmSelection();
    return true;
  }

  // Stepping follows the text and the other pair changes row: along the line with Left/Right and
  // between lines with Up/Down, or, on a vertical page, down the column with Up/Down and between
  // columns with Left/Right (Left runs forward, with the text).
  const bool stepBack = vertical() ? (buttons & Input::INPUT_UP) : (buttons & Input::INPUT_LEFT);
  const bool stepForward = vertical() ? (buttons & Input::INPUT_DOWN) : (buttons & Input::INPUT_RIGHT);
  const bool rowBack = vertical() ? (buttons & Input::INPUT_RIGHT) : (buttons & Input::INPUT_UP);
  const bool rowForward = vertical() ? (buttons & Input::INPUT_LEFT) : (buttons & Input::INPUT_DOWN);
  const int next = selectionGeometry::horizontalIndex(selected, static_cast<int>(wordCount), stepBack, stepForward,
                                                      words[selected].isRtl);
  if (next != selected) {
    selectIndex(next);
  } else if (rowBack) {
    moveVertical(-1);
  } else if (rowForward) {
    moveVertical(1);
  }
  return false;
}

Rect ClipSelectionActivity::handleRect(const int index, const bool start) const {
  const WordBox& word = words[index];
  return selectionGeometry::handle(Rect{word.x, word.y + textOffset(), word.width, word.height}, start, vertical(),
                                   word.isRtl, UITheme::getInstance().getScreenSafeArea(renderer, true, false),
                                   BaseTheme::selectionHandleSize());
}

int ClipSelectionActivity::selectionTop() const {
  const int first = std::min(rangeStart, selected);
  const int last = std::max(rangeStart, selected);
  int top = renderer.getScreenHeight();
  for (int i = first; i <= last; ++i) {
    if (words[i].pageOffset == currentPageOffset) top = std::min(top, static_cast<int>(words[i].y));
  }
  // On a vertical page the start handle sits above the first cell; the bar goes above the handle.
  if (vertical()) top -= BaseTheme::selectionHandleSize();
  return top;
}

int ClipSelectionActivity::selectionBottom() const {
  const int first = std::min(rangeStart, selected);
  const int last = std::max(rangeStart, selected);
  int bottom = 0;
  for (int i = first; i <= last; ++i) {
    if (words[i].pageOffset == currentPageOffset) bottom = std::max(bottom, words[i].y + words[i].height);
  }
  // Handles hang below the last word (below the last cell on a vertical page).
  return bottom + BaseTheme::selectionHandleSize();
}

// The selected word the bar points at: the first on this page, or the last when the bar is below.
int ClipSelectionActivity::actionAnchor() const {
  int first = std::min(rangeStart, selected);
  int last = std::max(rangeStart, selected);
  if (actionsAbove()) {
    while (first < last && words[first].pageOffset != currentPageOffset) ++first;
    return first;
  }
  while (last > first && words[last].pageOffset != currentPageOffset) --last;
  return last;
}

// The area the action bar may use, and the bar's size.
void ClipSelectionActivity::actionArea(Rect& safe, int& width, int& height) const {
  safe = UITheme::getInstance().getScreenSafeArea(renderer, true, false);
  const auto& metrics = UITheme::getInstance().getMetrics();
  int top, right, bottom, left;
  renderer.getOrientedViewableTRBL(&top, &right, &bottom, &left);
  // On a line page the bar spans no wider than the text column, so its sides line up with the text.
  const int textInset = vertical() ? 0 : std::max(0, marginLeft - left);
  const int rightEdge = std::min(safe.x + safe.width, renderer.getScreenWidth() - right - textInset);
  const int bottomEdge = std::min(safe.y + safe.height, renderer.getScreenHeight() - bottom);
  safe.x = std::max(safe.x, left + textInset);
  safe.y = std::max(safe.y, top) + std::max(metrics.topPadding, metrics.verticalSpacing);
  safe.width = rightEdge - safe.x;
  safe.height = bottomEdge - safe.y;
  width = std::min(safe.width, selectionGeometry::actionsWidth(BaseTheme::selectionActionWidths(renderer, actions_),
                                                               actions_.count, BaseTheme::SELECTION_ACTION_SLOT_GAP_PX,
                                                               BaseTheme::SELECTION_ACTION_EDGE_PX));
  height = BaseTheme::SELECTION_ACTION_ICON_PX + BaseTheme::SELECTION_ACTION_GAP_PX +
           renderer.getLineHeight(BaseTheme::SELECTION_ACTION_FONT_ID) + 2 * BaseTheme::SELECTION_ACTION_VPAD_PX;
}

bool ClipSelectionActivity::actionsAbove() const {
  Rect safe;
  int width = 0;
  int height = 0;
  actionArea(safe, width, height);
  return selectionGeometry::actionsFitAbove(safe, selectionTop(), height, ACTION_GAP);
}

Rect ClipSelectionActivity::actionRect() const {
  Rect safe;
  int width = 0;
  int height = 0;
  actionArea(safe, width, height);
  const int anchor = actionAnchor();
  // The card hangs left-aligned with the word it points at, but never so far right that the
  // pointer, which must clear the rounded corner, could not sit exactly on the word's centre.
  const int wordX = words[anchor].x + textXOffset();
  const int apexInset = BaseTheme::SELECTION_ACTION_RADIUS_PX + BaseTheme::SELECTION_ACTION_TAIL_PX;
  const int barX = std::min(wordX - BaseTheme::SELECTION_ACTION_EDGE_PX, wordX + words[anchor].width / 2 - apexInset);
  return selectionGeometry::actions(safe, selectionTop(), selectionBottom(), height, ACTION_GAP, width, barX);
}

int ClipSelectionActivity::textOffset() const {
  // A vertical page is full-bleed and drawn by the reader at its own origin; every cell is on screen.
  if (vertical()) return 0;
  if (!mappedInput.hasTouch() && wordCount) {
    const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, true, false);
    const WordBox& cursor = words[selected];
    return selectionGeometry::keepVisible(cursor.y, cursor.height, safe.y, safe.height);
  }
  return 0;
}

int ClipSelectionActivity::textXOffset() const {
  if (vertical() || mappedInput.hasTouch() || !wordCount) return 0;
  const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, true, false);
  const WordBox& cursor = words[selected];
  return selectionGeometry::keepVisible(cursor.x, cursor.width, safe.x, safe.width);
}

// The selection is drawn by inverting word boxes, plus the gap between two selected words on one
// horizontal row. Inverting twice restores the page, so a cursor move flips only the boxes that
// changed and never redraws glyphs.
void ClipSelectionActivity::flipWord(const int index, const int offsetX, const int offset, const Rect& safe) const {
  if (index < 0 || index >= static_cast<int>(wordCount)) return;
  const WordBox& word = words[index];
  if (word.pageOffset != currentPageOffset) return;
  if (rangeRepaintedByReader()) {
    markDirty(word);
    return;
  }
  if (vertical()) {
    invertWord(word, offsetX, offset);
    return;
  }
  invertClipped(word.x + offsetX, word.y + offset, word.width, word.height, safe);
}

void ClipSelectionActivity::invertGapAfter(const int index, const int offsetX, const int offset,
                                           const Rect& safe) const {
  const WordBox& a = words[index];
  const WordBox& b = words[index + 1];
  if (vertical() || a.row != b.row || a.pageOffset != b.pageOffset || a.pageOffset != currentPageOffset) return;
  const int leftRight = std::min(a.x + a.width, b.x + b.width);
  const int rightLeft = std::max(a.x, b.x);
  if (leftRight < rightLeft) invertClipped(leftRight + offsetX, a.y + offset, rightLeft - leftRight, a.height, safe);
}

// The horizontal page is clipped to the safe area, so a word scrolled under the hint bar or above
// the top margin keeps no black box there. Every path clips the same way, so flips still cancel.
void ClipSelectionActivity::invertClipped(const int x, const int y, const int width, const int height,
                                          const Rect& safe) const {
  const int left = std::max(x, safe.x);
  const int top = std::max(y, safe.y);
  const int right = std::min(x + width, safe.x + safe.width);
  const int bottom = std::min(y + height, safe.y + safe.height);
  if (left < right && top < bottom) renderer.invertRect(left, top, right - left, bottom - top);
}

// Flips what differs between the old and new range. An empty old range (oldFirst > oldLast)
// draws the new range from scratch.
void ClipSelectionActivity::invertSelectionChange(const int oldFirst, const int oldLast, const int newFirst,
                                                  const int newLast, const int offsetX, const int offset) const {
  const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, true, false);
  const int from = std::min(oldFirst, newFirst);
  const int to = std::max(oldLast, newLast);
  for (int i = from; i <= to; ++i) {
    const bool wasSelected = i >= oldFirst && i <= oldLast;
    const bool isSelected = i >= newFirst && i <= newLast;
    if (wasSelected != isSelected) flipWord(i, offsetX, offset, safe);
    if (i < to) {
      const bool gapWasSelected = i >= oldFirst && i + 1 <= oldLast;
      const bool gapIsSelected = i >= newFirst && i + 1 <= newLast;
      if (gapWasSelected != gapIsSelected) invertGapAfter(i, offsetX, offset, safe);
    }
  }
}

bool ClipSelectionActivity::renderIncremental() {
  if (actionPopup.isActive()) return false;
  // Touch takes the incremental path only mid-drag; the drag's first and last frames (the style
  // switch to and from inverted cells, handles and bar) are full renders.
  if (mappedInput.hasTouch() && (!dragging() || dragging() != lastRenderedDragging)) return false;
  if (lastRenderedPageOffset < 0 || lastRenderedPageOffset != currentPageOffset) return false;
  const int offset = textOffset();
  const int offsetX = textXOffset();
  if (offset != lastRenderedTextOffset || offsetX != lastRenderedTextXOffset) return false;
  if (lastRenderedSelected < 0 || lastRenderedSelected >= static_cast<int>(wordCount)) return false;
  if (selected < 0 || selected >= static_cast<int>(wordCount)) return false;

  // Case 1: Moving cursor before range selection starts (rangeStart < 0)
  if (rangeStart < 0 && lastRenderedRangeStart < 0) {
    if (selected == lastRenderedSelected) return true;

    invertSelectionChange(lastRenderedSelected, lastRenderedSelected, selected, selected, offsetX, offset);

    const auto labels = mappedInput.mapLabels(tr(STR_BACK), tr(STR_SELECT), tr(STR_DIR_LEFT), tr(STR_DIR_RIGHT));
    if (!vertical()) GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
    pushRefresh(HalDisplay::FAST_REFRESH);

    lastRenderedSelected = selected;
    return true;
  }

  // Case 2: Transition from rangeStart < 0 to rangeStart >= 0 (user just confirmed rangeStart)
  if (rangeStart >= 0 && lastRenderedRangeStart < 0 && rangeStart == selected && selected == lastRenderedSelected) {
    // On a vertical page the inverted cursor cell becomes the first cell of the reader's gray range.
    if (rangeRepaintedByReader()) {
      markDirty(words[selected]);
      flushDirtyCells();
    }
    const auto labels = mappedInput.mapLabels(tr(STR_BACK), tr(STR_DONE), tr(STR_DIR_LEFT), tr(STR_DIR_RIGHT));
    if (!vertical()) GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
    pushRefresh(HalDisplay::FAST_REFRESH);

    lastRenderedRangeStart = rangeStart;
    return true;
  }

  // Case 3: Moving cursor to choose end word (rangeStart >= 0, expanding or shrinking selection)
  if (rangeStart >= 0 && lastRenderedRangeStart == rangeStart) {
    if (selected == lastRenderedSelected) return true;

    const int firstOld = std::min(rangeStart, lastRenderedSelected);
    const int lastOld = std::max(rangeStart, lastRenderedSelected);
    const int firstNew = std::min(rangeStart, selected);
    const int lastNew = std::max(rangeStart, selected);

    if (words[firstOld].pageOffset != currentPageOffset || words[lastOld].pageOffset != currentPageOffset ||
        words[firstNew].pageOffset != currentPageOffset || words[lastNew].pageOffset != currentPageOffset) {
      return false;
    }

    if (vertical() && dragging()) {
      invertColumnSpans(firstOld, lastOld, offsetX, offset);
      invertColumnSpans(firstNew, lastNew, offsetX, offset);
      pushRefresh(HalDisplay::FAST_REFRESH);
      lastRenderedSelected = selected;
      return true;
    }

    invertSelectionChange(firstOld, lastOld, firstNew, lastNew, offsetX, offset);
    flushDirtyCells();

    const auto labels = mappedInput.mapLabels(tr(STR_BACK), tr(STR_DONE), tr(STR_DIR_LEFT), tr(STR_DIR_RIGHT));
    if (!vertical()) GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
    pushRefresh(HalDisplay::FAST_REFRESH);

    lastRenderedSelected = selected;
    return true;
  }

  return false;
}

void ClipSelectionActivity::pushRefresh(const HalDisplay::RefreshMode mode) {
  if (mode == HalDisplay::FAST_REFRESH && mappedInput.hasTouch() && renderer.supportsAsyncRefresh()) {
    renderer.displayBufferAsync(mode);
    refreshPending = true;
    return;
  }
  renderer.displayBuffer(mode);
}

void ClipSelectionActivity::settleRefresh() {
  if (!refreshPending) return;
  refreshPending = false;
  renderer.cleanupGrayscaleWithFrameBuffer();  // waits, then reseeds the diff baseline
}

void ClipSelectionActivity::onExit() {
  settleRefresh();
  Activity::onExit();
}

void ClipSelectionActivity::drawSelection() const {
  const int offset = textOffset();
  const int offsetX = textXOffset();
  const int first = rangeStart < 0 ? selected : std::min(rangeStart, selected);
  const int last = rangeStart < 0 ? selected : std::max(rangeStart, selected);
  if (vertical() && dragging() && rangeStart >= 0) {
    invertColumnSpans(first, last, offsetX, offset);
    return;
  }
  // A vertical range is already on the page (publishLiveSelection); only the lone cursor is inverted.
  if (!vertical() || rangeStart < 0 || !liveSelection || dragging()) {
    invertSelectionChange(0, -1, first, last, offsetX, offset);
  }
  // Handles and the action bar wait for the finger to lift: while it drags they would only chase
  // the range around the page, one full refresh per hop.
  if (rangeStart >= 0 && mappedInput.hasTouch() && !(touchDragSelecting && touchDragHasMoved)) {
    if (words[first].pageOffset == currentPageOffset)
      GUI.drawSelectionHandle(renderer, handleRect(first, true),
                              selectionGeometry::handleCorner(true, vertical(), words[first].isRtl));
    if (words[last].pageOffset == currentPageOffset)
      GUI.drawSelectionHandle(renderer, handleRect(last, false),
                              selectionGeometry::handleCorner(false, vertical(), words[last].isRtl));
    if (!touchDragSelecting) {
      const int anchor = actionAnchor();
      GUI.drawSelectionActions(renderer, actionRect(), actions_, words[anchor].x + offsetX + words[anchor].width / 2,
                               !actionsAbove());
    }
  }
}

void ClipSelectionActivity::invertColumnSpans(const int first, const int last, const int offsetX,
                                              const int offset) const {
  int i = first;
  while (i <= last) {
    const WordBox& head = words[i];
    if (head.pageOffset != currentPageOffset) {
      ++i;
      continue;
    }
    int x = head.x;
    int width = head.width;
    int top = head.y;
    int bottom = head.y + head.height;
    int j = i + 1;
    while (j <= last && words[j].pageOffset == currentPageOffset && words[j].row == head.row) {
      x = std::min<int>(x, words[j].x);
      width = std::max<int>(width, words[j].width);
      top = std::min<int>(top, words[j].y);
      bottom = std::max<int>(bottom, words[j].y + words[j].height);
      ++j;
    }
    renderer.invertRect(x + offsetX, top + offset, width, bottom - top);
    i = j;
  }
}

void ClipSelectionActivity::invertWord(const WordBox& word, const int offsetX, const int offset) const {
  renderer.invertRect(word.x + offsetX, word.y + offset, word.width, word.height);
}

void ClipSelectionActivity::markDirty(const WordBox& word) const {
  const int right = word.x + word.width;
  const int bottom = word.y + word.height;
  if (dirtyRight <= dirtyLeft) {
    dirtyLeft = word.x;
    dirtyTop = word.y;
    dirtyRight = right;
    dirtyBottom = bottom;
    return;
  }
  dirtyLeft = std::min(dirtyLeft, static_cast<int>(word.x));
  dirtyTop = std::min(dirtyTop, static_cast<int>(word.y));
  dirtyRight = std::max(dirtyRight, right);
  dirtyBottom = std::max(dirtyBottom, bottom);
}

// One reader repaint clipped to the changed cells: the gray under them and their glyphs come out
// exactly as a full repaint draws them, without redrawing the rest of the page.
void ClipSelectionActivity::flushDirtyCells() {
  if (dirtyRight <= dirtyLeft || dirtyBottom <= dirtyTop) return;
  const unsigned long started = millis();
  publishLiveSelection();
  const auto clip = renderer.getClipRect();
  renderer.setClipRect(dirtyLeft, dirtyTop, dirtyRight - dirtyLeft, dirtyBottom - dirtyTop);
  renderer.fillRect(dirtyLeft, dirtyTop, dirtyRight - dirtyLeft, dirtyBottom - dirtyTop, false);
  repaintPage(repaintCtx);
  renderer.setClipRect(clip[0], clip[1], clip[2], clip[3]);
  LOG_DBG("CLIP", "Cell repaint %dx%d in %lums", dirtyRight - dirtyLeft, dirtyBottom - dirtyTop, millis() - started);
  dirtyLeft = dirtyTop = dirtyRight = dirtyBottom = 0;
}

void ClipSelectionActivity::publishLiveSelection() const {
  if (!vertical() || !liveSelection) return;
  if (rangeStart < 0 || dragging()) {
    liveSelection(liveSelectionCtx, UINT32_MAX, 0);
    return;
  }
  const int first = std::min(rangeStart, selected);
  const int last = std::max(rangeStart, selected);
  liveSelection(liveSelectionCtx, words[first].startOffset, words[last].endOffset);
}

void ClipSelectionActivity::drawPage(const int offsetX, const int offsetY) {
  if (vertical()) {
    if (repaintPage && repaintPage(repaintCtx)) return;
    prewarmVerticalPage();
    VerticalTextBlock block(*verticalPage);
    if (furigana) {
      block.render(renderer, fontId, fontId, marginLeft + offsetX, marginTop + offsetY, true);
    } else {
      block.render(renderer, fontId, marginLeft + offsetX, marginTop + offsetY, true);
    }
    return;
  }
  auto* fcm = renderer.getFontCacheManager();
  auto scope = fcm->createPrewarmScope();
  pages[currentPageOffset]->render(renderer, fontId, marginLeft + offsetX, marginTop + offsetY);
  scope.endScanAndPrewarm();
  pages[currentPageOffset]->render(renderer, fontId, marginLeft + offsetX, marginTop + offsetY);
}

bool ClipSelectionActivity::restoreCleanPage(const int offsetX, const int offset) {
  if (!cleanPage || rangeRepaintedByReader() || cleanPageOffset != currentPageOffset || cleanTextOffset != offset ||
      cleanTextXOffset != offsetX) {
    return false;
  }
  memcpy(renderer.getFrameBuffer(), cleanPage.get(), renderer.getBufferSize());
  return true;
}

void ClipSelectionActivity::storeCleanPage(const int offsetX, const int offset) {
  if (cleanPageUnavailable || rangeRepaintedByReader()) return;
  if (!cleanPage) {
    cleanPage = HalMemory::allocatePsram(renderer.getBufferSize());
    if (!cleanPage) {
      cleanPageUnavailable = true;  // no PSRAM, or none to spare: redraw as before
      return;
    }
  }
  memcpy(cleanPage.get(), renderer.getFrameBuffer(), renderer.getBufferSize());
  cleanPageOffset = currentPageOffset;
  cleanTextOffset = offset;
  cleanTextXOffset = offsetX;
}

void ClipSelectionActivity::render(RenderLock&&) {
  settleRefresh();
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
  // The vertical renderer places glyphs through its own cell geometry and is drawn unclipped,
  // as the reader draws it; the horizontal page is clipped to the safe area as before.
  if (!vertical()) renderer.setClipRect(safe.x, safe.y, safe.width, safe.height);
  publishLiveSelection();
  const unsigned long started = millis();
  const bool restored = restoreCleanPage(offsetX, offset);
  if (!restored) {
    drawPage(offsetX, offset);
    storeCleanPage(offsetX, offset);
  }
  LOG_DBG("CLIP", "Page %s in %lums", restored ? "restored" : "drawn", millis() - started);
  if (wordCount != 0) drawSelection();
  renderer.setClipRect(clip[0], clip[1], clip[2], clip[3]);

  const auto labels = mappedInput.mapLabels(tr(STR_BACK), rangeStart < 0 ? tr(STR_SELECT) : tr(STR_DONE),
                                            tr(STR_DIR_LEFT), tr(STR_DIR_RIGHT));
  // No hint bar on a vertical page: the text is full-bleed and a label bar would cover the last
  // cells of every column (the word-lookup panel makes the same call).
  if (!vertical()) GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  pushRefresh(HalDisplay::FAST_REFRESH);

  lastRenderedPageOffset = currentPageOffset;
  lastRenderedTextOffset = offset;
  lastRenderedTextXOffset = offsetX;
  lastRenderedRangeStart = rangeStart;
  lastRenderedSelected = selected;
  lastRenderedDragging = dragging();
}
