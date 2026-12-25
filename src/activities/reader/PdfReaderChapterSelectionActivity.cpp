#include "PdfReaderChapterSelectionActivity.h"

#if CROSSPOINT_BOOK_MODULES

#include <I18n.h>

#include "MappedInputManager.h"
#include "components/UITheme.h"

void PdfReaderChapterSelectionActivity::onEnter() {
  UiListActivity::onEnter();
  const auto& chapters = pdf->getChapters();
  rows.reserve(chapters.size());
  for (const auto& chapter : chapters) {
    if (chapter.page <= currentPage) nav.selected = static_cast<int>(rows.size());
    freeink::ui::ListItem item;
    item.label = chapter.title.c_str();
    item.actionValue = static_cast<int16_t>(rows.size());
    rows.push_back(item);
  }
}

const char* PdfReaderChapterSelectionActivity::headerTitle() const { return tr(STR_SELECT_CHAPTER); }

void PdfReaderChapterSelectionActivity::activateIndex(const int index) {
  if (index < 0 || index >= listCount()) return;
  app.clearTapFlash();
  setResult(PageResult{pdf->getChapters()[index].page});
  finish();
}

bool PdfReaderChapterSelectionActivity::handleButtons() {
  // Both act on release, so that the reader below does not see the same press.
  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    ActivityResult result;
    result.isCancelled = true;
    setResult(std::move(result));
    finish();
    return true;
  }
  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    activateIndex(nav.selected);
    return true;
  }
  return false;
}

void PdfReaderChapterSelectionActivity::buildScreen(UiScreen& screen) {
  screen.setContentMarginFromScreen(safeAreaContentMargin(renderer));
  freeink::ui::ListProps props = makeListProps();
  props.items = rows.data();
  props.count = static_cast<uint16_t>(rows.size());
  props.action = ACTION_ROW;
  syncListViewport(screen, props);
  screen.list(props);
}

#endif
