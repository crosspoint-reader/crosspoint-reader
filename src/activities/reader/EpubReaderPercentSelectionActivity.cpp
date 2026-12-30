#include "EpubReaderPercentSelectionActivity.h"

#include <GfxRenderer.h>
#include <HalGPIO.h>
#include <I18n.h>
#include <components/controls/button.h>

#include <algorithm>
#include <cstdio>

#include "components/UITheme.h"
#include "components/UiSliderDialog.h"
#include "fontIds.h"

namespace fui = freeink::ui;

namespace {
constexpr fui::ActionId ACTION_KEYPAD = 1;
constexpr fui::ActionId ACTION_CHROME = 5;  // absorbs taps on the dialog body; no handler
constexpr int kDelete = -1;
constexpr int kOk = -2;
constexpr int kNoFocus = -1;
constexpr int kColumns = 3;
constexpr int kRows = 4;
constexpr int8_t kKeys[kRows * kColumns] = {1, 2, 3, 4, 5, 6, 7, 8, 9, kDelete, 0, kOk};
constexpr unsigned long kKeypadHoldMs = 500;
// Fine/coarse step sizes for physical buttons.
constexpr int kSmallStep = 1;
constexpr int kLargeStep = 10;
}  // namespace

EpubReaderPercentSelectionActivity::EpubReaderPercentSelectionActivity(GfxRenderer& renderer,
                                                                       MappedInputManager& mappedInput,
                                                                       const int initialPercent)
    : Activity("EpubReaderPercentSelection", renderer, mappedInput),
      UiAppHost(renderer),
      percent(std::clamp(initialPercent, 0, 100)) {}

void EpubReaderPercentSelectionActivity::onEnter() {
  Activity::onEnter();
  resetUi();
  keypadActive = mappedInput.hasTouch();
  keypadFocus = keypadActive ? kNoFocus : 0;
  app.on(ACTION_KEYPAD, &EpubReaderPercentSelectionActivity::onKeypadEvent, this);
  app.setScreen(&EpubReaderPercentSelectionActivity::percentScreen, this);
  // Set up rendering task and mark first frame dirty.
  requestUpdate();
}

void EpubReaderPercentSelectionActivity::onExit() { Activity::onExit(); }

void EpubReaderPercentSelectionActivity::adjustPercent(const int delta) {
  // Wrap using a 100-value ring (0% and 100% are the same wrap point), but keep 100 as the
  // natural landing value when reached without crossing the boundary (e.g. 90 + 10 = 100).
  {
    RenderLock lock;
    const int raw = percent + delta;
    percent = raw > 0 && raw % 100 == 0 ? 100 : ((raw % 100) + 100) % 100;
  }
  requestUpdate();
}

void EpubReaderPercentSelectionActivity::onKeypadEvent(const fui::ActionEvent& event, void* user) {
  static_cast<EpubReaderPercentSelectionActivity*>(user)->handleKey(event.value, true);
}

void EpubReaderPercentSelectionActivity::handleKey(const int value, const bool fromTouch) {
  if (value == kOk) {
    app.clearTapFlash();
    confirm();
    return;
  }

  {
    RenderLock lock;
    // A touch key takes focus back from the directional buttons, even if
    // its digit would exceed the limit.
    const bool focusChanged = fromTouch && keypadFocus != kNoFocus;
    if (focusChanged) keypadFocus = kNoFocus;
    // The first digit replaces the displayed starting position.
    const int next = value == kDelete ? percent / 10 : (hasTyped ? percent * 10 + value : value);
    if (next <= 100) {
      percent = next;
      hasTyped = true;
    } else if (!focusChanged) {
      return;
    }
  }
  requestUpdate();
}

void EpubReaderPercentSelectionActivity::moveKeypadFocus(const int row, const int column) {
  {
    RenderLock lock;
    if (keypadFocus == kNoFocus) {
      keypadFocus = 0;
    } else {
      const int nextRow = (keypadFocus / kColumns + row + kRows) % kRows;
      const int nextColumn = (keypadFocus % kColumns + column + kColumns) % kColumns;
      keypadFocus = nextRow * kColumns + nextColumn;
    }
  }
  requestUpdate();
}

void EpubReaderPercentSelectionActivity::cancel() {
  ActivityResult result;
  result.isCancelled = true;
  setResult(std::move(result));
  finish();
}

void EpubReaderPercentSelectionActivity::confirm() {
  setResult(PercentResult{percent});
  finish();
}

void EpubReaderPercentSelectionActivity::loop() {
  const auto route = routeTouch(mappedInput);
  if (route.routed && app.invalidated()) requestUpdate();
  if (route) return;

  // The dialog absorbs internal taps; a tap outside or Back cancels.
  using Button = MappedInputManager::Button;
  if ((route.routed && route.snap.touchReleased && route.snap.touchX >= 0) || mappedInput.wasReleased(Button::Back)) {
    cancel();
    return;
  }

  if (keypadActive) {
    if (mappedInput.wasReleased(Button::Confirm)) {
      if (keypadFocus == kNoFocus) {
        confirm();
      } else {
        handleKey(kKeys[keypadFocus]);
      }
      return;
    }
    buttonNavigator.onPressAndContinuous({Button::ScreenLeft}, [this] { moveKeypadFocus(0, -1); });
    buttonNavigator.onPressAndContinuous({Button::ScreenRight}, [this] { moveKeypadFocus(0, 1); });
    buttonNavigator.onPressAndContinuous({Button::ScreenUp}, [this] { moveKeypadFocus(-1, 0); });
    buttonNavigator.onPressAndContinuous({Button::ScreenDown}, [this] { moveKeypadFocus(1, 0); });
    return;
  }

  if (mappedInput.wasLongPressed(Button::Confirm, kKeypadHoldMs)) {
    {
      RenderLock lock;
      keypadActive = true;
    }
    requestUpdate();
    return;
  }

  // Swipes and buttons move the slider the way they point.
  const int rightSmall = kSmallStep * UITheme::rightStep();
  const int rightLarge = kLargeStep * UITheme::rightStep();
  const auto swipe = mappedInput.wasSwipe();
  if (swipe == MappedInputManager::SwipeDir::Right) {
    adjustPercent(rightLarge);
    return;
  }
  if (swipe == MappedInputManager::SwipeDir::Left) {
    adjustPercent(-rightLarge);
    return;
  }

  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    confirm();
    return;
  }

  buttonNavigator.onPressAndContinuous({MappedInputManager::Button::Left},
                                       [this, rightSmall] { adjustPercent(-rightSmall); });
  buttonNavigator.onPressAndContinuous({MappedInputManager::Button::Right},
                                       [this, rightSmall] { adjustPercent(rightSmall); });

  // On edge-button boards (X3, X4 Pro) the side buttons sit on the left/right edges of the screen rather
  // than as a vertical up/down rocker (X4), so BTN_UP is physically the left button and BTN_DOWN the right
  // one. There they move the slider the way they point, like Left/Right.
  const int upDelta = gpio.hasEdgeSideButtons() ? -rightLarge : kLargeStep;
  const int downDelta = gpio.hasEdgeSideButtons() ? rightLarge : -kLargeStep;
  buttonNavigator.onPressAndContinuous({MappedInputManager::Button::Up}, [this, upDelta] { adjustPercent(upDelta); });
  buttonNavigator.onPressAndContinuous({MappedInputManager::Button::Down},
                                       [this, downDelta] { adjustPercent(downDelta); });
}

void EpubReaderPercentSelectionActivity::percentScreen(UiScreen& screen, void* user) {
  static_cast<EpubReaderPercentSelectionActivity*>(user)->buildPercentScreen(screen);
}

void EpubReaderPercentSelectionActivity::buildPercentScreen(UiScreen& screen) {
  if (keypadActive) {
    buildKeypad(screen);
    return;
  }
  char readout[16];
  snprintf(readout, sizeof(readout), "%d%%", percent);
  char hint1[64];
  snprintf(hint1, sizeof(hint1), "%s %d%%", I18N.get(StrId::STR_STEP_HINT_FRONT), kSmallStep);
  char hint2[64];
  snprintf(hint2, sizeof(hint2), "%s %d%%", I18N.get(StrId::STR_STEP_HINT_SIDE), kLargeStep);

  char keypadHint[64];
  snprintf(keypadHint, sizeof(keypadHint), tr(STR_HOLD_FOR_PERCENT_KEYPAD), tr(STR_SELECT));

  UiSliderDialogSpec spec;
  spec.title = tr(STR_GO_TO_PERCENT);
  spec.readout = readout;
  spec.value = percent;
  spec.max = 100;
  spec.minLabel = "0%";
  spec.maxLabel = "100%";
  spec.chromeAction = ACTION_CHROME;
  spec.hintLine1 = hint1;
  spec.hintLine2 = hint2;
  spec.hintLine3 = keypadHint;
  buildSliderDialogScreen(screen, uiTarget, mappedInput, spec);
}

void EpubReaderPercentSelectionActivity::buildKeypad(UiScreen& screen) {
  const auto& theme = screen.theme();
  const auto& metrics = UITheme::getInstance().getMetrics();
  const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, !mappedInput.hasTouch(), false);
  const auto frame = screen.frame().screen();
  // Button-only devices open over the slider. Match its x/width so it is fully covered.
  const bool touch = mappedInput.hasTouch();
  const fui::Rect bounds = screen.target().screenRect(
      fui::Rect{touch ? fui::clampI16(safe.x) : frame.x, fui::clampI16(safe.y),
                touch ? fui::clampI16(safe.width) : frame.width, fui::clampI16(safe.height)});
  char readout[8];
  snprintf(readout, sizeof(readout), "%d%%", percent);
  uiTarget.setFont(fui::GfxRendererTarget::FONT_TITLE, NOTOSANS_18_FONT_ID);

  auto& dialogProps = sliderDialogChrome(screen, tr(STR_GO_TO_PERCENT), readout);

  const int16_t width =
      fui::clampI16(std::min<int>(bounds.width * 3 / 4, bounds.width - metrics.optionPopupDialogSideMargin * 2));
  const int16_t gap = theme.spaceSm;
  const int16_t maxContent =
      fui::clampI16(kRows * std::max<int>(theme.rowHeight, theme.minTouchSize) + (kRows - 1) * gap);
  const int chromeHeight = fui::optionDialogHeight(screen.target(), dialogProps, width) + dialogProps.gap;
  dialogProps.contentHeight = fui::clampI16(std::min<int>(maxContent, bounds.height - chromeHeight), 0, bounds.height);
  const auto dialog = fui::centeredRect(bounds, {width, fui::clampI16(chromeHeight + dialogProps.contentHeight)});
  screen.frame().hit(dialog, ACTION_CHROME, 0, fui::InputTouch);
  auto area = fui::optionDialog(screen.frame(), dialog, dialogProps);
  // Digits keep their keypad order, which moveKeypadFocus() also assumes.
  const fui::LtrRegion ltr(screen.frame(), area);

  const int16_t cellWidth = (area.width - (kColumns - 1) * gap) / kColumns;
  const int16_t cellHeight = (area.height - (kRows - 1) * gap) / kRows;
  if (cellWidth <= 0 || cellHeight <= 0) return;
  static constexpr const char* digits[] = {"0", "1", "2", "3", "4", "5", "6", "7", "8", "9"};
  const char* ok = tr(STR_OK_BUTTON);
  // Reuse one render-only button; its styles alone exceed the C3 stack budget.
  static fui::ButtonProps key;
  key.action = ACTION_KEYPAD;
  key.inputMask = touch ? fui::InputTouch : fui::InputNone;
  key.text = theme.bodyText;
  key.styles = fui::defaultKeyStyles();
  key.radius = 3;
  key.minTouchSize = std::min({theme.minTouchSize, cellWidth, cellHeight});
  for (int i = 0; i < kRows * kColumns; ++i) {
    key.value = kKeys[i];
    key.label = key.value == kDelete ? nullptr : key.value == kOk ? ok : digits[key.value];
    key.icon = key.value == kDelete ? fui::lucideDeleteIcon28() : fui::BitmapRef{};
    key.state = i == keypadFocus ? fui::StateSelected : fui::StateNormal;
    const auto x = static_cast<int16_t>(area.x + (i % kColumns) * (cellWidth + gap));
    const auto y = static_cast<int16_t>(area.y + (i / kColumns) * (cellHeight + gap));
    fui::button(screen.frame(), {x, y, cellWidth, cellHeight}, key);
  }
}

void EpubReaderPercentSelectionActivity::render(RenderLock&&) {
  renderUi();
  const auto labels = keypadActive ? mappedInput.mapDirectionalLabels(tr(STR_BACK), tr(STR_SELECT), "<", ">", "^", "v")
                                   : mappedInput.mapLabels(tr(STR_BACK), tr(STR_SELECT), I18N.isRtl() ? "+" : "-",
                                                           I18N.isRtl() ? "-" : "+");
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  renderer.displayBuffer();
}
