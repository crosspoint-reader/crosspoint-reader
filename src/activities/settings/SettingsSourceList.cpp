#include "SettingsSourceList.h"

#include <utility>

namespace fui = freeink::ui;

bool SettingsSourceList::handleCustomInput() {
  if (optionPopup.handleInput(mappedInput, [this] { requestUpdate(); })) return true;
  constexpr unsigned long SOURCE_HOLD_MS = 1000;
  const int index = nav.selected;
  if (index < 0 || index >= listCount()) return false;
  const auto row = sourceRow(index);
  if (!row.item || !mappedInput.wasLongPressed(MappedInputManager::Button::Confirm, SOURCE_HOLD_MS)) return false;
  openSourcePicker(index, row);
  return true;
}

#if FREEINK_CAP_TOUCH
void SettingsSourceList::onRowAction(const fui::ActionEvent& event) {
  // A concurrent render can replace the SDK event while rowTapPart waits for the display.
  const auto tap = event;
  const auto row = sourceRow(tap.value);
  if (row.item) {
    switch (rowTapPart(*row.item, VALUE_INSET)) {
      case RowTap::Stale:
        app.clearTapFlash();
        return;
      case RowTap::Value:
        openSourcePicker(tap.value, row);
        return;
      case RowTap::Label:
        break;
    }
  }
  UiListActivity::onRowAction(tap);
}
#endif

void SettingsSourceList::openSourcePicker(int index, SourceRow row) {
  app.clearTapFlash();
  mappedInput.resetHomeButtonInput();
  RenderLock lock;
  nav.selected = index;
  static constexpr StrId sources[] = {StrId::STR_SCOPE_DEVICE, StrId::STR_SCOPE_PROFILE};
  optionPopup.show(row.title, sources, 2, row.useDevice ? 0 : 1, [this, select = row.select](int choice) {
    RenderLock lock;
    const bool device = sources[choice] == StrId::STR_SCOPE_DEVICE;
    if (select(device)) return;

    const char* ok[] = {tr(STR_OK_BUTTON)};
    optionPopup.showMessage(tr(STR_READER_PROFILE), tr(STR_PROFILE_SOURCE_FAILED), ok, 1, 0, nullptr);
    redrawPopupBackground = true;
  });
  requestUpdate();
}

void SettingsSourceList::render(RenderLock&& lock) {
  // The control center can cover the settings list while the picker stays open.
  const auto visit = activityManager.visit();
  const bool redraw = std::exchange(redrawPopupBackground, false) || lastRenderVisit != visit;
  lastRenderVisit = visit;
  if (redraw && optionPopup.isActive()) {
    renderer.clearScreen();
    drawChrome();
    renderUi();
  }
  if (optionPopup.processRender(renderer, mappedInput)) return;
  UiListActivity::render(std::move(lock));
}
