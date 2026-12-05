#include "LockScreenActivity.h"

#include <GfxRenderer.h>
#include <I18n.h>

#include "CrossPointSettings.h"
#include "MappedInputManager.h"
#include "activities/util/PinEntryActivity.h"
#include "components/UITheme.h"
#include "fontIds.h"

// Defined in main.cpp: sleeps from the main loop, after this activity's loop() has returned.
extern void requestDeepSleepFromActivity();

namespace {
// Error banner drawn into the framebuffer only (no mid-render displayBuffer).
void drawErrorBanner(const GfxRenderer& renderer, const char* message) {
  constexpr int margin = 15;
  constexpr int y = 60;
  const int textWidth = renderer.getTextWidth(UI_12_FONT_ID, message, EpdFontFamily::BOLD);
  const int w = textWidth + margin * 2;
  const int h = renderer.getLineHeight(UI_12_FONT_ID) + margin * 2;
  const int x = (renderer.getScreenWidth() - w) / 2;
  renderer.fillRect(x - 2, y - 2, w + 4, h + 4, true);
  renderer.fillRect(x, y, w, h, false);
  renderer.drawText(UI_12_FONT_ID, x + margin, y + margin - 2, message, true, EpdFontFamily::BOLD);
}
}  // namespace

void LockScreenActivity::onEnter() {
  Activity::onEnter();
  showing = true;
  pinText.clear();
  selectedRow = 0;
  selectedCol = 0;
  showError = false;
  pendingUnlock = false;
  requestUpdate();
}

void LockScreenActivity::onExit() {
  showing = false;
  Activity::onExit();
}

void LockScreenActivity::verifyPin() {
  if (SETTINGS.verifyLockPin(pinText.c_str())) {
    // Navigate only after Confirm is released, or Home would see the release and open the focused book.
    pendingUnlock = true;
    return;
  }
  showError = true;
  pinText.clear();
  requestUpdate();
}

bool LockScreenActivity::handleKeyPress() {
  showError = false;
  const char c = PinEntryActivity::keyAt(selectedRow, selectedCol);
  if (c == '\b') {
    if (!pinText.empty()) pinText.pop_back();
    return true;
  }
  if (c == '\n') {
    if (pinText.length() == PinEntryActivity::PIN_LENGTH) {
      verifyPin();
      return false;
    }
    return true;
  }
  if (c >= '0' && c <= '9' && pinText.length() < PinEntryActivity::PIN_LENGTH) {
    pinText += c;
    if (pinText.length() == PinEntryActivity::PIN_LENGTH) {
      verifyPin();
      return false;
    }
  }
  return true;
}

void LockScreenActivity::loop() {
  if (pendingUnlock) {
    if (!mappedInput.isPressed(MappedInputManager::Button::Confirm)) {
      pendingUnlock = false;
      if (onUnlock) onUnlock();
    }
    return;
  }

  const auto onNav = [this] {
    showError = false;
    requestUpdate();
  };
  // Press-only (no auto-repeat): avoids e-ink refresh storms while a direction is held.
  ButtonNavigator::onPress({MappedInputManager::Button::Up}, [this, onNav] {
    selectedRow = ButtonNavigator::previousIndex(selectedRow, PinEntryActivity::NUM_ROWS);
    onNav();
  });
  ButtonNavigator::onPress({MappedInputManager::Button::Down}, [this, onNav] {
    selectedRow = ButtonNavigator::nextIndex(selectedRow, PinEntryActivity::NUM_ROWS);
    onNav();
  });
  ButtonNavigator::onPress({MappedInputManager::Button::Left}, [this, onNav] {
    selectedCol = ButtonNavigator::previousIndex(selectedCol, PinEntryActivity::NUM_COLS);
    onNav();
  });
  ButtonNavigator::onPress({MappedInputManager::Button::Right}, [this, onNav] {
    selectedCol = ButtonNavigator::nextIndex(selectedCol, PinEntryActivity::NUM_COLS);
    onNav();
  });

  if (mappedInput.wasPressed(MappedInputManager::Button::Confirm)) {
    if (handleKeyPress()) requestUpdate();
    return;
  }
  if (mappedInput.wasPressed(MappedInputManager::Button::Back)) {
    requestDeepSleepFromActivity();
  }
}

void LockScreenActivity::render(RenderLock&&) {
  renderer.clearScreen();

  const auto pageWidth = renderer.getScreenWidth();
  const auto pageHeight = renderer.getScreenHeight();
  const auto& metrics = UITheme::getInstance().getMetrics();

  GUI.drawHeader(renderer, Rect{0, metrics.topPadding, pageWidth, metrics.headerHeight}, tr(STR_ENTER_PIN));

  const int inputStartY = metrics.topPadding + metrics.headerHeight + metrics.verticalSpacing * 3;
  PinEntryActivity::drawPinMask(renderer, inputStartY, pinText.length());

  const int lineHeight = renderer.getLineHeight(UI_12_FONT_ID);
  const auto keypad = PinEntryActivity::computeKeypadLayout(pageWidth);
  const int messageAreaHeight = lineHeight * 2 + 8;
  const int keypadHeight = PinEntryActivity::NUM_ROWS * (keypad.keyHeight + keypad.keySpacing) - keypad.keySpacing;
  const int keypadStartY =
      pageHeight - metrics.buttonHintsHeight - metrics.verticalSpacing * 2 - messageAreaHeight - keypadHeight;
  PinEntryActivity::drawKeypad(renderer, keypadStartY, pageWidth, selectedRow, selectedCol);

  // Owner message lines, bottom-up above the button hints.
  int y = pageHeight - metrics.buttonHintsHeight - metrics.verticalSpacing - lineHeight;
  if (SETTINGS.lockMessageLine2[0] != '\0') {
    renderer.drawCenteredText(UI_12_FONT_ID, y, SETTINGS.lockMessageLine2);
    y -= lineHeight + 4;
  }
  if (SETTINGS.lockMessageLine1[0] != '\0') {
    renderer.drawCenteredText(UI_12_FONT_ID, y, SETTINGS.lockMessageLine1);
  }

  if (showError) drawErrorBanner(renderer, tr(STR_PIN_INCORRECT));

  const auto labels = mappedInput.mapLabels(tr(STR_BACK), tr(STR_SELECT), tr(STR_DIR_LEFT), tr(STR_DIR_RIGHT));
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  GUI.drawSideButtonHints(renderer, ">", "<");

  renderer.displayBuffer();
}
