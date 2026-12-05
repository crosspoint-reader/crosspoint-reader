#include "PinEntryActivity.h"

#include <I18n.h>

#include "MappedInputManager.h"
#include "components/UITheme.h"

namespace {
constexpr char DIGIT_KEYS[9] = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};

void drawKey(const GfxRenderer& renderer, const Rect& rect, const char* label, const bool isSelected) {
  const int textWidth = renderer.getTextWidth(UI_12_FONT_ID, label, EpdFontFamily::BOLD);
  const int lineHeight = renderer.getLineHeight(UI_12_FONT_ID);
  const int textX = rect.x + (rect.width - textWidth) / 2;
  const int textY = rect.y + (rect.height - lineHeight) / 2;
  if (isSelected) {
    renderer.fillRect(rect.x + 2, rect.y + 2, rect.width - 4, rect.height - 4, true);
  } else {
    renderer.drawRect(rect.x + 2, rect.y + 2, rect.width - 4, rect.height - 4, true);
  }
  renderer.drawText(UI_12_FONT_ID, textX, textY, label, !isSelected, EpdFontFamily::BOLD);
}
}  // namespace

PinEntryActivity::KeypadLayout PinEntryActivity::computeKeypadLayout(const int pageWidth) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  KeypadLayout layout{};
  layout.rowWidth = pageWidth / 2;
  layout.keySpacing = metrics.keyboardKeySpacing;
  layout.keyWidth = (layout.rowWidth - (NUM_COLS - 1) * layout.keySpacing) / NUM_COLS;
  layout.keyHeight = metrics.keyboardKeyHeight;
  layout.leftMargin = (pageWidth - layout.rowWidth) / 2;
  return layout;
}

char PinEntryActivity::keyAt(const int row, const int col) {
  if (row < 0 || row >= NUM_ROWS || col < 0 || col >= NUM_COLS) return '\0';
  if (row < SPECIAL_ROW) return DIGIT_KEYS[row * NUM_COLS + col];
  if (col == BACKSPACE_COL) return '\b';
  if (col == ZERO_COL) return '0';
  if (col == DONE_COL) return '\n';
  return '\0';
}

void PinEntryActivity::drawKeypad(const GfxRenderer& renderer, const int startY, const int pageWidth,
                                  const int selectedRow, const int selectedCol) {
  const auto keypad = computeKeypadLayout(pageWidth);
  for (int row = 0; row < NUM_ROWS; row++) {
    const int rowY = startY + row * (keypad.keyHeight + keypad.keySpacing);
    for (int col = 0; col < NUM_COLS; col++) {
      const int keyX = keypad.leftMargin + col * (keypad.keyWidth + keypad.keySpacing);
      const char keyChar = keyAt(row, col);
      const char* label = "";
      char digitLabel[2] = {};
      if (keyChar == '\b') {
        label = "<-";
      } else if (keyChar == '\n') {
        label = tr(STR_OK_BUTTON);
      } else if (keyChar >= '0' && keyChar <= '9') {
        digitLabel[0] = keyChar;
        label = digitLabel;
      }
      drawKey(renderer, Rect{keyX, rowY, keypad.keyWidth, keypad.keyHeight}, label,
              row == selectedRow && col == selectedCol);
    }
  }
}

void PinEntryActivity::drawPinMask(const GfxRenderer& renderer, const int y, const size_t digits) {
  const std::string displayText = std::string(digits, '*') + "_";
  renderer.drawCenteredText(PIN_MASK_FONT_ID, y, displayText.c_str());
  const int textWidth = renderer.getTextWidth(PIN_MASK_FONT_ID, displayText.c_str());
  GUI.drawTextField(renderer, Rect{0, y, renderer.getScreenWidth(), renderer.getLineHeight(PIN_MASK_FONT_ID)},
                    textWidth);
}

void PinEntryActivity::onEnter() {
  Activity::onEnter();
  requestUpdate();
}

bool PinEntryActivity::handleKeyPress() {
  const char c = keyAt(selectedRow, selectedCol);
  if (c == '\b') {
    if (!text.empty()) text.pop_back();
    return true;
  }
  if (c == '\n') {
    if (text.length() == PIN_LENGTH) {
      onComplete();
      return false;
    }
    return true;
  }
  if (c >= '0' && c <= '9' && text.length() < PIN_LENGTH) {
    text += c;
    if (text.length() == PIN_LENGTH) {
      onComplete();
      return false;
    }
  }
  return true;
}

void PinEntryActivity::loop() {
  buttonNavigator.onPressAndContinuous({MappedInputManager::Button::Up}, [this] {
    selectedRow = ButtonNavigator::previousIndex(selectedRow, NUM_ROWS);
    requestUpdate();
  });
  buttonNavigator.onPressAndContinuous({MappedInputManager::Button::Down}, [this] {
    selectedRow = ButtonNavigator::nextIndex(selectedRow, NUM_ROWS);
    requestUpdate();
  });
  buttonNavigator.onPressAndContinuous({MappedInputManager::Button::Left}, [this] {
    selectedCol = ButtonNavigator::previousIndex(selectedCol, NUM_COLS);
    requestUpdate();
  });
  buttonNavigator.onPressAndContinuous({MappedInputManager::Button::Right}, [this] {
    selectedCol = ButtonNavigator::nextIndex(selectedCol, NUM_COLS);
    requestUpdate();
  });

  if (mappedInput.wasPressed(MappedInputManager::Button::Confirm)) {
    if (handleKeyPress()) requestUpdate();
    return;
  }
  if (mappedInput.wasPressed(MappedInputManager::Button::Back)) {
    onCancel();
  }
}

void PinEntryActivity::render(RenderLock&&) {
  renderer.clearScreen();

  const auto pageWidth = renderer.getScreenWidth();
  const auto& metrics = UITheme::getInstance().getMetrics();

  GUI.drawHeader(renderer, Rect{0, metrics.topPadding, pageWidth, metrics.headerHeight}, title.c_str());

  const int inputStartY = metrics.topPadding + metrics.headerHeight + metrics.verticalSpacing * 3;
  drawPinMask(renderer, inputStartY, text.length());
  const int keyboardStartY = inputStartY + renderer.getLineHeight(PIN_MASK_FONT_ID) + metrics.verticalSpacing * 4;
  drawKeypad(renderer, keyboardStartY, pageWidth, selectedRow, selectedCol);

  const auto labels = mappedInput.mapLabels(tr(STR_BACK), tr(STR_SELECT), tr(STR_DIR_LEFT), tr(STR_DIR_RIGHT));
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  GUI.drawSideButtonHints(renderer, ">", "<");

  renderer.displayBuffer();
}

void PinEntryActivity::onComplete() {
  setResult(KeyboardResult{text});
  finish();
}

void PinEntryActivity::onCancel() {
  ActivityResult result;
  result.isCancelled = true;
  setResult(std::move(result));
  finish();
}
