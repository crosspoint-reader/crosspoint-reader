#include "TimezonePickerActivity.h"

#include <GfxRenderer.h>
#include <I18n.h>

#include "CrossPointSettings.h"
#include "MappedInputManager.h"
#include "util/Timezones.h"

namespace fui = freeink::ui;

TimezonePickerActivity::TimezonePickerActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
    : UiListActivity("TimezonePicker", renderer, mappedInput) {}

void TimezonePickerActivity::onEnter() {
  UiListActivity::onEnter();
  const size_t count = timezones::count();
  offsetLabels_.resize(count);
  rowItems_.resize(count);
  for (size_t i = 0; i < count; i++) {
    char offset[12];
    timezones::formatOffset(static_cast<uint8_t>(i), offset, sizeof(offset));
    offsetLabels_[i] = offset;
    rowItems_[i].label = timezones::table()[i].name;
    rowItems_[i].value = offsetLabels_[i].c_str();
    rowItems_[i].actionValue = static_cast<int16_t>(i);
  }
  // Open on the active zone rather than the top of a ~50-row list.
  nav.reset(timezones::activeIndex());
}

int TimezonePickerActivity::listCount() const { return static_cast<int>(timezones::count()); }

const char* TimezonePickerActivity::headerTitle() const { return tr(STR_TIMEZONE); }

void TimezonePickerActivity::activateIndex(const int index) {
  if (index < 0 || index >= listCount()) return;
  SETTINGS.clockTimezone = static_cast<uint8_t>(index);
  SETTINGS.saveToFile();
  timezones::applyToClock();
  finish();
}

void TimezonePickerActivity::buildScreen(UiScreen& screen) {
  screen.setContentMarginFromScreen(fullWidthContentMargin());

  fui::ListProps props = makeListProps();
  props.items = rowItems_.data();
  props.count = static_cast<uint16_t>(rowItems_.size());
  props.action = ACTION_ROW;
  props.valueInset = 8;
  props.labelText = screen.theme().smallText;
  props.labelText.maxLines = 1;
  syncListViewport(screen, props);
  screen.list(props);
}
