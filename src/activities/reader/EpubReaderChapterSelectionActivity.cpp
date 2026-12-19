#include "EpubReaderChapterSelectionActivity.h"

#include <FontCacheManager.h>
#include <GfxRenderer.h>
#include <I18n.h>
#include <Logging.h>
#include <Memory.h>

#include <string>

#include "MappedInputManager.h"
#include "components/UIScale.h"
#include "components/UITheme.h"

namespace fui = freeink::ui;

namespace {
constexpr unsigned long TOGGLE_OUTLINE_MS = 700;
}  // namespace

EpubReaderChapterSelectionActivity::EpubReaderChapterSelectionActivity(GfxRenderer& renderer,
                                                                       MappedInputManager& mappedInput,
                                                                       const std::shared_ptr<Epub>& epub,
                                                                       const int currentTocIndex)
    : UiListActivity("EpubReaderChapterSelection", renderer, mappedInput),
      epub(epub),
      currentTocIndex(currentTocIndex) {}

void EpubReaderChapterSelectionActivity::onEnter() {
  UiListActivity::onEnter();

  // The reader underneath pins its page-render glyph arenas while this
  // overlay is up. clearCache() is heap-adaptive: below the retention floor
  // it frees them (the next page render's PrewarmScope rebuilds them at
  // normal page-turn cost), giving this list room to keep every row's
  // fallback glyphs resident — otherwise each repaint re-reads the visible
  // rows' glyphs from SD.
  if (auto* fcm = renderer.getFontCacheManager()) {
    fcm->clearCache();
  }

  if (!epub) {
    return;
  }

  // Start with the current chapter at the top of the viewport; the first
  // screen build pulls the viewport to it (ListNav follow-on-build) and
  // materializes the row window there (refreshTocWindow in buildScreen).
  nav.selected = currentTocIndex;

  // A nested TOC opens collapsed, on the entry that holds the current chapter.
  RenderLock lock(*this);
  if (buildOutline()) {
    outlineActive = true;
    windowStart = -1;
    nav.requestSelection(outlineRowFor(currentTocIndex));
  }
}

void EpubReaderChapterSelectionActivity::onExit() {
  outlineActive = false;
  outlineRows.reset();
  outlineCount = 0;
  outlineScanned = false;
  UiListActivity::onExit();
}

// Collects the TOC indexes at the shallowest level. Returns false for a flat
// TOC, a failed allocation or a failed read. The caller holds the RenderLock:
// the render task reads the outline state.
bool EpubReaderChapterSelectionActivity::buildOutline() {
  if (outlineScanned) return outlineCount > 0;
  outlineScanned = true;

  const unsigned long startMs = millis();
  const int total = epub->getTocItemsCount();
  auto rows = makeUniqueNoThrow<uint16_t[]>(static_cast<size_t>(total));
  if (!rows) {
    LOG_ERR("TOC", "OOM: outline rows (%u bytes)", static_cast<unsigned>(total * sizeof(uint16_t)));
    return false;
  }

  struct Scan {
    uint16_t* rows;
    int count;
    uint8_t minLevel;
  } scan{rows.get(), 0, UINT8_MAX};
  const bool scanned = epub->forEachTocLevel(
      [](void* ctx, const int index, const uint8_t level) {
        auto* s = static_cast<Scan*>(ctx);
        if (level < s->minLevel) {
          s->minLevel = level;
          s->count = 0;
        }
        if (level == s->minLevel) s->rows[s->count++] = static_cast<uint16_t>(index);
      },
      &scan);
  const int count = scan.count;
  LOG_DBG("TOC", "Outline scan: %d of %d entries in %lu ms", count, total, millis() - startMs);
  if (!scanned) return false;
  if (count == total) return false;

  outlineRows = std::move(rows);
  outlineCount = count;
  return true;
}

// Outline row whose TOC range contains tocIndex.
int EpubReaderChapterSelectionActivity::outlineRowFor(const int tocIndex) const {
  int row = 0;
  while (row + 1 < outlineCount && outlineRows[row + 1] <= tocIndex) row++;
  return row;
}

void EpubReaderChapterSelectionActivity::enterOutline() {
  int row = 0;
  {
    RenderLock lock(*this);
    if (!buildOutline()) return;
    row = outlineRowFor(nav.selected);
    outlineActive = true;
    windowStart = -1;
    // Row indexes in the published touch table belong to the full list.
    closeRouting();
    nav.requestSelection(row);
  }
  requestUpdate();
}

void EpubReaderChapterSelectionActivity::leaveOutline(const int row) {
  if (row < 0 || row >= outlineCount) return;
  int tocIndex = outlineRows[row];
  // Expanding the entry that holds the current chapter lands on that chapter.
  if (currentTocIndex >= 0 && outlineRowFor(currentTocIndex) == row) tocIndex = currentTocIndex;
  {
    RenderLock lock(*this);
    outlineActive = false;
    windowStart = -1;
    // Start with the expanded entry at the top so its nested entries fill the
    // screen; the list still scrolls to a selection further down. top is
    // render-owned; the lock makes this write safe.
    nav.top = outlineRows[row];
    // Row indexes in the published touch table belong to the outline.
    closeRouting();
    nav.requestSelection(tocIndex);
  }
  requestUpdate();
}

// Materialize the ListItem/label window starting at `start` (clamped). TOC
// entries are SD LUT reads (getTocItem), so this runs only when the viewport
// leaves the current window. Finishes with a batch prewarm of the window's
// CJK fallback glyphs -- one bounded SD pass per list page; repaints inside
// the window stay RAM-only.
void EpubReaderChapterSelectionActivity::refreshTocWindow(const int start) {
  const int total = listCount();
  int clamped = start;
  if (clamped > total - TOC_WINDOW) clamped = total - TOC_WINDOW;
  if (clamped < 0) clamped = 0;
  if (clamped == windowStart) return;

  windowCount = total - clamped < TOC_WINDOW ? total - clamped : TOC_WINDOW;
  for (int i = 0; i < windowCount; i++) {
    const auto tocItem = epub->getTocItem(tocIndexForRow(clamped + i));
    std::string indent(!outlineActive && tocItem.level > 0 ? (tocItem.level - 1) * 2 : 0, ' ');
    windowLabels[i] = indent + tocItem.title;
    fui::ListItem item;
    item.label = windowLabels[i].c_str();
    item.actionValue = static_cast<int16_t>(clamped + i);
    windowItems[i] = item;
  }
  windowStart = clamped;

  struct PrewarmCtx {
    const std::string* labels;
    int count;
  } prewarmCtx{windowLabels, windowCount};
  renderer.prewarmFallbackText(
      uiScaleSpec().bodyFontId,
      [](const void* ctx, uint32_t i) -> const char* {
        const auto* c = static_cast<const PrewarmCtx*>(ctx);
        return i < static_cast<uint32_t>(c->count) ? c->labels[i].c_str() : nullptr;
      },
      &prewarmCtx, static_cast<uint32_t>(windowCount));
}

void EpubReaderChapterSelectionActivity::activateIndex(const int index) {
  if (index < 0 || index >= listCount()) {
    return;
  }
  // A lingering flash would gray an unrelated element on the next render,
  // whether the row leaves this screen or expands the outline.
  app.clearTapFlash();
  const int tocIndex = tocIndexForRow(index);
  if (outlineActive) {
    // An entry with nested entries opens the full list there instead of the chapter.
    const int nextTocIndex = index + 1 < outlineCount ? outlineRows[index + 1] : epub->getTocItemsCount();
    if (nextTocIndex > tocIndex + 1) {
      leaveOutline(index);
      return;
    }
  }
  nav.selected = index;
  const auto tocItem = epub->getTocItem(tocIndex);
  if (tocItem.spineIndex == -1) {
    ActivityResult result;
    result.isCancelled = true;
    setResult(std::move(result));
    finish();
  } else {
    setResult(ChapterResult{tocItem.spineIndex, tocItem.anchor});
    finish();
  }
}

bool EpubReaderChapterSelectionActivity::handleButtons() {
  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    ActivityResult result;
    result.isCancelled = true;
    setResult(std::move(result));
    finish();
    return true;
  }

  if (!epub) {
    return true;
  }

  // Only a nested TOC has an outline; elsewhere a long hold still activates on release.
  if (outlineCount > 0 && mappedInput.wasLongPressed(MappedInputManager::Button::Confirm, TOGGLE_OUTLINE_MS)) {
    if (outlineActive) {
      leaveOutline(nav.selected);
    } else {
      enterOutline();
    }
    return true;
  }

  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    activateIndex(nav.selected);
    return true;
  }

  return false;
}

void EpubReaderChapterSelectionActivity::buildScreen(UiScreen& screen) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, true, false);
  // Content: the safe area minus the header band drawChrome paints the title in.
  screen.setContentMarginFromScreen(fui::Insets{
      static_cast<int16_t>(safe.y + metrics.topPadding + metrics.headerHeight),
      static_cast<int16_t>(renderer.getScreenWidth() - (safe.x + safe.width)),
      static_cast<int16_t>(renderer.getScreenHeight() - (safe.y + safe.height)), static_cast<int16_t>(safe.x)});
  screen.spacer(static_cast<int16_t>(metrics.verticalSpacing));

  if (!epub) {
    return;
  }
  if (listCount() == 0) {
    screen.centeredText(tr(STR_NO_CHAPTERS), screen.theme().bodyText);
    return;
  }

  fui::ListProps props;
  props.count = static_cast<uint16_t>(listCount());
  props.action = ACTION_ROW;
  props.inputMask = fui::InputTouch;  // physical buttons stay in loop()
  syncListViewport(screen, props);
  // Materialize the row window for the final viewport (syncListViewport just
  // applied follow/clamping to nav.top) and hand list() the window with its
  // absolute base index.
  refreshTocWindow(nav.top);
  props.items = windowItems;
  props.itemsWindowFirst = static_cast<uint16_t>(windowStart);
  screen.list(props);
}

void EpubReaderChapterSelectionActivity::drawChrome() {
  GUI.drawHeader(renderer, UITheme::getInstance().getHeaderRect(renderer, true, false), tr(STR_SELECT_CHAPTER));
}
