#include "XtcReaderMenuActivity.h"

#if XTC_ZOOM_SUPPORTED
#include <GfxRenderer.h>
#include <I18n.h>

#include <utility>

#include "CrossPointSettings.h"
#include "MappedInputManager.h"
#include "activities/RenderLock.h"
#include "components/UITheme.h"

namespace fui = freeink::ui;

XtcReaderMenuActivity::XtcReaderMenuActivity(GfxRenderer& renderer, MappedInputManager& mappedInput,
                                             const bool hasChapters)
    : UiListActivity("XtcReaderMenu", renderer, mappedInput) {
  buildRows(hasChapters);

  for (size_t i = 0; i < rowCount; ++i) {
    switch (rows[i]) {
      case Row::Chapters:
        rowItems[i].label = I18N.get(StrId::STR_SELECT_CHAPTER);
        break;
      case Row::Zoom:
        rowItems[i].label = I18N.get(StrId::STR_XTC_ZOOM);
        break;
      case Row::Rotation:
        rowItems[i].label = I18N.get(StrId::STR_XTC_ROTATION);
        break;
      case Row::LongConfirmAction:
        rowItems[i].label = I18N.get(StrId::STR_XTC_LONG_CONFIRM_ACTION);
        rowItems[i].value =
            I18N.get(SETTINGS.xtcLongConfirmAction == 1 ? StrId::STR_XTC_ROTATION : StrId::STR_XTC_ZOOM);
        break;
    }
    rowItems[i].actionValue = static_cast<int16_t>(i);
  }
}

void XtcReaderMenuActivity::buildRows(const bool hasChapters) {
  rowCount = 0;
  if (hasChapters) {
    rows[rowCount++] = Row::Chapters;
  }
  rows[rowCount++] = Row::Zoom;
  rows[rowCount++] = Row::Rotation;
  rows[rowCount++] = Row::LongConfirmAction;
}

void XtcReaderMenuActivity::closeCancelled() {
  ActivityResult result;
  result.isCancelled = true;
  result.data = MenuResult{-1, 0, 0};
  setResult(std::move(result));
  finish();
}

bool XtcReaderMenuActivity::handleHomeGesture() {
  closeCancelled();
  return true;
}

void XtcReaderMenuActivity::activateIndex(const int index) {
  if (index < 0 || index >= static_cast<int>(rowCount)) {
    return;
  }

  const Row row = rows[static_cast<size_t>(index)];
  if (row == Row::LongConfirmAction) {
    {
      RenderLock lock(*this);
      SETTINGS.xtcLongConfirmAction = SETTINGS.xtcLongConfirmAction == 0 ? 1 : 0;
    }
    const bool saved = SETTINGS.saveToFile();
    {
      RenderLock lock(*this);
      showSaveError = !saved;
    }
    requestUpdate();
    return;
  }

  app.clearTapFlash();
  Action action = Action::Chapters;
  switch (row) {
    case Row::Chapters:
      action = Action::Chapters;
      break;
    case Row::Zoom:
      action = Action::Zoom;
      break;
    case Row::Rotation:
      action = Action::Rotation;
      break;
    case Row::LongConfirmAction:
      return;
  }

  ActivityResult result;
  result.data = MenuResult{static_cast<int>(action), 0, 0};
  setResult(std::move(result));
  finish();
}

bool XtcReaderMenuActivity::handleButtons() {
  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    closeCancelled();
    return true;
  }

  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    activateIndex(nav.selected);
    return true;
  }

  return false;
}

void XtcReaderMenuActivity::buildScreen(UiScreen& screen) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, true, false);
  screen.setContentMarginFromScreen(fui::Insets{
      static_cast<int16_t>(safe.y + metrics.topPadding + metrics.headerHeight),
      static_cast<int16_t>(renderer.getScreenWidth() - (safe.x + safe.width)),
      static_cast<int16_t>(renderer.getScreenHeight() - (safe.y + safe.height)), static_cast<int16_t>(safe.x)});
  screen.spacer(static_cast<int16_t>(metrics.verticalSpacing));

  for (size_t i = 0; i < rowCount; ++i) {
    if (rows[i] == Row::LongConfirmAction) {
      rowItems[i].value = I18N.get(SETTINGS.xtcLongConfirmAction == 1 ? StrId::STR_XTC_ROTATION : StrId::STR_XTC_ZOOM);
    }
  }

  fui::ListProps props;
  props.items = rowItems.data();
  props.count = static_cast<uint16_t>(rowCount);
  props.action = ACTION_ROW;
  props.inputMask = fui::InputTouch;
  syncListViewport(screen, props);
  screen.list(props);
}

void XtcReaderMenuActivity::drawChrome() {
  GUI.drawHeader(renderer, UITheme::getInstance().getHeaderRect(renderer, true, false),
                 I18N.get(StrId::STR_XTC_READER_MENU));
}

void XtcReaderMenuActivity::drawFooter() {
  UiListActivity::drawFooter();
  if (showSaveError) {
    GUI.drawPopup(renderer, tr(STR_XTC_SETTING_SAVE_FAILED));
  }
}
#endif
