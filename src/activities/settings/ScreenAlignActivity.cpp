#include "ScreenAlignActivity.h"

#include <BoardConfig.h>
#include <GfxRenderer.h>
#include <HalGPIO.h>
#include <I18n.h>

#include <algorithm>
#include <string>

#include "CrossPointSettings.h"
#include "MappedInputManager.h"
#include "components/UITheme.h"
#include "fontIds.h"

namespace {
uint8_t shifted(const uint8_t setting, const int step, const int insetBefore, const int insetAfter) {
  constexpr int zero = CrossPointSettings::SCREEN_SHIFT_MAX;
  return static_cast<uint8_t>(
      std::clamp(setting + step, zero - std::min(zero, insetBefore), zero + std::min(zero, insetAfter)));
}

// The top and bottom insets sit at the case edge, so those two sides of the frame are drawn further in.
constexpr int ALIGN_FRAME_INSET = 6;
// The button hints stay clear of the edges, so the frame never touches them.
constexpr int RAISED_HINT_HEIGHT = 34;
constexpr int RAISED_HINTS_TOP = 66;  // distance of their top from the bottom of the screen

void drawAlignFrame(const GfxRenderer& renderer) {
  const Rect area = UITheme::getContentArea(renderer);
  constexpr int lineWidth = 2;
  renderer.drawRect(area.x, area.y + ALIGN_FRAME_INSET, area.width, area.height - 2 * ALIGN_FRAME_INSET, lineWidth,
                    true);
}

void drawRaisedButtonHints(const GfxRenderer& renderer, const char* btn1, const char* btn2, const char* btn3,
                           const char* btn4) {
  if (BaseTheme::buttonHintsHidden()) return;
  // Same columns as the Lyra hints, over the buttons they name.
  constexpr int buttonWidth = 92;
  constexpr int narrowButtonPositions[] = {40, 136, 252, 348};
  constexpr int wideButtonPositions[] = {57, 153, 283, 379};
  const int* positions = renderer.getScreenWidth() >= 528 ? wideButtonPositions : narrowButtonPositions;
  const char* labels[] = {btn1, btn2, btn3, btn4};
  const int y = renderer.getScreenHeight() - RAISED_HINTS_TOP;
  for (int i = 0; i < 4; ++i) {
    renderer.fillRoundedRect(positions[i], y, buttonWidth, RAISED_HINT_HEIGHT, 6, Color::White);
    renderer.drawRoundedRect(positions[i], y, buttonWidth, RAISED_HINT_HEIGHT, 1, 6, true);
    BaseTheme::drawHintLabel(renderer, SMALL_FONT_ID, labels[i], positions[i], buttonWidth, y, RAISED_HINT_HEIGHT);
  }
}

void drawRaisedSideHints(const GfxRenderer& renderer, const char* up, const char* down) {
  if (gpio.hasTouch()) return;
  constexpr int width = 56;
  constexpr int edge = 28;
  const int right = renderer.getScreenWidth() - edge - width;
  const bool edgeButtons = gpio.hasEdgeSideButtons();
  const Rect boxes[] = {
      edgeButtons ? Rect{edge, 176, width, RAISED_HINT_HEIGHT} : Rect{right, 364, width, RAISED_HINT_HEIGHT},
      Rect{right, edgeButtons ? 176 : 446, width, RAISED_HINT_HEIGHT}};
  const char* labels[] = {up, down};
  for (int i = 0; i < 2; ++i) {
    renderer.drawRoundedRect(boxes[i].x, boxes[i].y, width, RAISED_HINT_HEIGHT, 1, 6, true);
    BaseTheme::drawHintLabel(renderer, SMALL_FONT_ID, labels[i], boxes[i].x, width, boxes[i].y, RAISED_HINT_HEIGHT);
  }
}
}  // namespace

void ScreenAlignActivity::onEnter() {
  Activity::onEnter();
  requestUpdate();
}

void ScreenAlignActivity::move(const int right, const int down) {
  const auto& insets = BoardConfig::ACTIVE.viewableInsets;
  {
    RenderLock lock;
    shiftX = shifted(shiftX, right, insets.left, insets.right);
    shiftY = shifted(shiftY, down, insets.top, insets.bottom);
  }
  requestUpdate();
}

void ScreenAlignActivity::loop() {
  using Button = MappedInputManager::Button;
  if (mappedInput.wasReleased(Button::Back)) {
    finish();
    return;
  }
  bool done = mappedInput.wasReleased(Button::Confirm);

  int x = 0;
  int y = 0;
  if (mappedInput.wasScreenTapped(x, y)) {
    // A tap in the outer quarter of the screen moves the frame that way; the middle confirms.
    const int width = renderer.getScreenWidth();
    const int height = renderer.getScreenHeight();
    if (x < width / 4 || x >= width * 3 / 4) {
      move(x < width / 4 ? -1 : 1, 0);
    } else if (y < height / 4 || y >= height * 3 / 4) {
      move(0, y < height / 4 ? -1 : 1);
    } else {
      done = true;
    }
  }
  if (done) {
    {
      RenderLock lock;
      SETTINGS.screenShiftX = shiftX;
      SETTINGS.screenShiftY = shiftY;
    }
    SETTINGS.saveToFile();
    finish();
    return;
  }

  if (mappedInput.wasPressed(Button::ScreenLeft)) move(-1, 0);
  if (mappedInput.wasPressed(Button::ScreenRight)) move(1, 0);
  if (mappedInput.wasPressed(Button::ScreenUp)) move(0, -1);
  if (mappedInput.wasPressed(Button::ScreenDown)) move(0, 1);
}

void ScreenAlignActivity::render(RenderLock&&) {
  renderer.clearScreen();
  renderer.setViewableShift(shiftX - CrossPointSettings::SCREEN_SHIFT_MAX,
                            shiftY - CrossPointSettings::SCREEN_SHIFT_MAX);

  // The text stays still while the frame moves, so it is clear what moved.
  const int width = renderer.getScreenWidth();
  int y = renderer.getScreenHeight() / 2 - 80;
  const auto drawValue = [&](const char* name, const uint8_t setting, const int insetBefore, const int insetAfter) {
    const int shift = setting - CrossPointSettings::SCREEN_SHIFT_MAX;
    std::string text = std::string(name) + (shift > 0 ? ": +" : ": ") + std::to_string(shift);
    // The insets can differ from side to side, so say why the next press does nothing.
    if (shifted(setting, -1, insetBefore, insetAfter) == setting ||
        shifted(setting, 1, insetBefore, insetAfter) == setting) {
      text += std::string(" (") + tr(STR_SCREEN_ALIGN_LIMIT) + ")";
    }
    renderer.drawCenteredText(UI_12_FONT_ID, y, text.c_str());
    y += renderer.getLineHeight(UI_12_FONT_ID) + 6;
  };
  const auto& insets = BoardConfig::ACTIVE.viewableInsets;
  drawValue(tr(STR_HORIZONTAL), shiftX, insets.left, insets.right);
  drawValue(tr(STR_VERTICAL), shiftY, insets.top, insets.bottom);
  UITheme::drawCenteredWrappedText(renderer, Rect{width / 6, y + 20, width * 2 / 3, 160}, UI_10_FONT_ID,
                                   mappedInput.hasTouch() ? tr(STR_SCREEN_ALIGN_HELP_TOUCH) : tr(STR_SCREEN_ALIGN_HELP),
                                   6, true, EpdFontFamily::REGULAR, UITheme::TextVerticalAlignment::TOP);

  const auto labels = mappedInput.mapLabels(tr(STR_BACK), tr(STR_DONE), tr(STR_DIR_LEFT), tr(STR_DIR_RIGHT));
  drawRaisedButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  drawRaisedSideHints(renderer, tr(STR_DIR_UP), tr(STR_DIR_DOWN));
  drawAlignFrame(renderer);
  renderer.displayBuffer();
}
