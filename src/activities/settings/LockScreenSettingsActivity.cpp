#include "LockScreenSettingsActivity.h"

#include <GfxRenderer.h>
#include <I18n.h>
#include <Utf8.h>

#include <algorithm>
#include <cstring>
#include <memory>

#include "CrossPointSettings.h"
#include "MappedInputManager.h"
#include "activities/util/KeyboardEntryActivity.h"
#include "activities/util/PinEntryActivity.h"
#include "components/UITheme.h"

namespace fui = freeink::ui;

namespace {
constexpr StrId kRowNames[LockScreenSettingsActivity::ROW_COUNT] = {
    StrId::STR_LOCK_SCREEN, StrId::STR_PIN, StrId::STR_LOCK_MESSAGE_LINE1, StrId::STR_LOCK_MESSAGE_LINE2};
}  // namespace

LockScreenSettingsActivity::LockScreenSettingsActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
    : UiListActivity("LockScreenSettings", renderer, mappedInput) {
  for (int i = 0; i < ROW_COUNT; i++) {
    rowItems_[i].label = I18N.get(kRowNames[i]);
    rowItems_[i].actionValue = static_cast<int16_t>(i);
  }
}

const char* LockScreenSettingsActivity::headerTitle() const { return tr(STR_LOCK_SCREEN); }

void LockScreenSettingsActivity::activateIndex(const int index) {
  app.clearTapFlash();
  switch (index) {
    case ROW_ENABLED:
      if (SETTINGS.lockEnabled) {
        SETTINGS.lockEnabled = 0;
        SETTINGS.saveToFile();
        requestUpdate();
      } else if (SETTINGS.lockPin[0] == '\0') {
        promptNewPin(/*enableAfter=*/true);
      } else {
        SETTINGS.lockEnabled = 1;
        SETTINGS.saveToFile();
        requestUpdate();
      }
      break;
    case ROW_PIN:
      promptNewPin(/*enableAfter=*/false);
      break;
    case ROW_LINE1:
      promptMessageLine(SETTINGS.lockMessageLine1, sizeof(SETTINGS.lockMessageLine1), tr(STR_LOCK_MESSAGE_LINE1));
      break;
    case ROW_LINE2:
      promptMessageLine(SETTINGS.lockMessageLine2, sizeof(SETTINGS.lockMessageLine2), tr(STR_LOCK_MESSAGE_LINE2));
      break;
    default:
      break;
  }
}

void LockScreenSettingsActivity::promptNewPin(const bool enableAfter) {
  pendingNewPin.clear();
  startActivityForResult(std::make_unique<PinEntryActivity>(renderer, mappedInput, tr(STR_ENTER_NEW_PIN)),
                         [this, enableAfter](const ActivityResult& result) {
                           if (result.isCancelled) return;
                           const auto& pin = std::get<KeyboardResult>(result.data).text;
                           if (!SETTINGS.isValidLockPin(pin.c_str())) return;
                           pendingNewPin = pin;
                           promptConfirmPin(enableAfter);
                         });
}

void LockScreenSettingsActivity::promptConfirmPin(const bool enableAfter) {
  startActivityForResult(std::make_unique<PinEntryActivity>(renderer, mappedInput, tr(STR_CONFIRM_PIN)),
                         [this, enableAfter](const ActivityResult& result) {
                           if (result.isCancelled) return;
                           const auto& pin = std::get<KeyboardResult>(result.data).text;
                           if (pin != pendingNewPin) {
                             // Mismatch: start over, titled so the user sees why.
                             startActivityForResult(
                                 std::make_unique<PinEntryActivity>(renderer, mappedInput, tr(STR_PIN_MISMATCH)),
                                 [this, enableAfter](const ActivityResult& retry) {
                                   if (retry.isCancelled) return;
                                   pendingNewPin = std::get<KeyboardResult>(retry.data).text;
                                   promptConfirmPin(enableAfter);
                                 });
                             return;
                           }
                           strncpy(SETTINGS.lockPin, pendingNewPin.c_str(), sizeof(SETTINGS.lockPin) - 1);
                           SETTINGS.lockPin[sizeof(SETTINGS.lockPin) - 1] = '\0';
                           if (enableAfter) SETTINGS.lockEnabled = 1;
                           SETTINGS.saveToFile();
                           pendingNewPin.clear();
                         });
}

void LockScreenSettingsActivity::promptMessageLine(char* dest, const size_t destSize, const char* title) {
  startActivityForResult(
      std::make_unique<KeyboardEntryActivity>(renderer, mappedInput, title, dest, destSize - 1, InputType::Text),
      [dest, destSize](const ActivityResult& result) {
        if (result.isCancelled) return;
        const auto& text = std::get<KeyboardResult>(result.data).text;
        // Byte-limited copy that never splits a UTF-8 sequence (Thai is 3 bytes per character).
        const int len = utf8SafeTruncateBuffer(text.c_str(), static_cast<int>(std::min(text.size(), destSize - 1)));
        memcpy(dest, text.c_str(), static_cast<size_t>(len));
        dest[len] = '\0';
        SETTINGS.saveToFile();
      });
}

void LockScreenSettingsActivity::buildScreen(UiScreen& screen) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  screen.setContentMarginFromScreen(fui::Insets{static_cast<int16_t>(metrics.topPadding + metrics.headerHeight), 0,
                                                static_cast<int16_t>(metrics.buttonHintsHeight), 0});
  screen.spacer(static_cast<int16_t>(metrics.verticalSpacing));

  rowValues_[ROW_ENABLED].clear();
  rowValues_[ROW_PIN] = SETTINGS.lockPin[0] != '\0' ? "****" : tr(STR_NOT_SET);
  rowValues_[ROW_LINE1] = SETTINGS.lockMessageLine1[0] != '\0' ? SETTINGS.lockMessageLine1 : tr(STR_NOT_SET);
  rowValues_[ROW_LINE2] = SETTINGS.lockMessageLine2[0] != '\0' ? SETTINGS.lockMessageLine2 : tr(STR_NOT_SET);
  for (int i = 0; i < ROW_COUNT; i++) {
    rowItems_[i].value = rowValues_[i].empty() ? nullptr : rowValues_[i].c_str();
  }
  GUI.setCheckboxRow(rowItems_[ROW_ENABLED], SETTINGS.lockEnabled != 0);

  fui::ListProps props;
  props.items = rowItems_;
  props.count = static_cast<uint16_t>(ROW_COUNT);
  props.action = ACTION_ROW;
  props.inputMask = fui::InputTouch;  // physical buttons stay in loop()
  props.valueInset = 8;
  props.labelText = screen.theme().smallText;
  props.labelText.maxLines = 2;
  syncListViewport(screen, props);
  screen.list(props);
}
