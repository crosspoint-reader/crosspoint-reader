#include "PageChapterSelectionActivity.h"

#include <I18n.h>

#include "MappedInputManager.h"
#include "components/UITheme.h"

void PageChapterSelectionActivity::onEnter() {
  UiListActivity::onEnter();
  rows.reserve(chapters.size());
  for (const auto& chapter : chapters) {
    freeink::ui::ListItem item;
    item.label = *chapter.title ? chapter.title : tr(STR_UNNAMED);
    item.actionValue = static_cast<int16_t>(rows.size());
    rows.push_back(item);
  }
  nav.selected = current;
}

void PageChapterSelectionActivity::activateIndex(const int index) {
  if (index < 0 || index >= listCount()) return;
  // The row leaves this screen; a lingering flash would gray an unrelated element on the next render.
  app.clearTapFlash();
  setResult(PageResult{chapters[index].page});
  finish();
}

bool PageChapterSelectionActivity::handleButtons() {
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

void PageChapterSelectionActivity::buildScreen(UiScreen& screen) {
  screen.setContentMarginFromScreen(safeAreaContentMargin(renderer));
  freeink::ui::ListProps props = makeListProps();
  props.items = rows.data();
  props.count = static_cast<uint16_t>(rows.size());
  props.action = ACTION_ROW;
  syncListViewport(screen, props);
  screen.list(props);
}

void PageChapterSelectionActivity::drawChrome() {
  GUI.drawHeader(renderer, UITheme::getInstance().getHeaderRect(renderer, true, false), tr(STR_SELECT_CHAPTER));
}
