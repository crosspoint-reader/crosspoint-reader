#include "NeoTheme.h"

#include <GfxRenderer.h>

#include <algorithm>
#include <iterator>

#include "fontIds.h"

namespace {
constexpr int HINT_COUNT = 4;

// Room for a label centred over its button: at least the button, more while the
// labels beside it are short.
int hintLabelRoom(const int index, const int (&widths)[HINT_COUNT], const int* centers) {
  constexpr int GAP = 6;
  constexpr int MIN_WIDTH = 90;
  int room = 150;  // half of it reaches almost to the screen edge
  if (index > 0) room = std::min(room, 2 * (centers[index] - centers[index - 1] - GAP) - widths[index - 1]);
  if (index + 1 < HINT_COUNT) {
    room = std::min(room, 2 * (centers[index + 1] - centers[index] - GAP) - widths[index + 1]);
  }
  return std::max(room, MIN_WIDTH);
}
}  // namespace

// Plain labels over the front buttons, each with an outlined pill at the very
// edge of the screen: a 2 px top, 1 px sides and no bottom. Nothing is drawn
// where a button has no function.
void NeoTheme::drawButtonHints(GfxRenderer& renderer, const char* btn1, const char* btn2, const char* btn3,
                               const char* btn4) const {
  if (buttonHintsHidden()) return;

  const char* labels[HINT_COUNT] = {btn1, btn2, btn3, btn4};
  const auto isEmpty = [](const char* label) { return label == nullptr || label[0] == '\0'; };
  if (std::all_of(std::begin(labels), std::end(labels), isEmpty)) return;

  const GfxRenderer::Orientation originalOrientation = renderer.getOrientation();
  renderer.setOrientation(GfxRenderer::Orientation::Portrait);

  constexpr int HEIGHT = NeoMetrics::values.buttonHintsHeight;
  constexpr int LABEL_HEIGHT = 30;
  constexpr int PILL_WIDTH = 80;
  constexpr int PILL_HEIGHT = 8;
  constexpr int PILL_RADIUS = 6;
  // The centres of the physical buttons: the 528-wide X3 spaces its keys wider
  // than the 480-wide boards.
  constexpr int NARROW_CENTERS[] = {86, 182, 298, 394};
  constexpr int WIDE_CENTERS[] = {103, 199, 329, 425};
  const int width = renderer.getScreenWidth();
  const int* centers = width >= 528 ? WIDE_CENTERS : NARROW_CENTERS;
  const int y = renderer.getScreenHeight() - HEIGHT;
  const int pillY = y + HEIGHT - PILL_HEIGHT;
  const bool grayscale = renderer.getRenderMode() != GfxRenderer::BW && !renderer.grayPlanesAreAbsolute();

  // Without boxes the labels need a clear strip to read over a page or picture.
  // Zero gray-plane bits leave the monochrome hints from the base pass intact.
  renderer.fillRect(0, y, width, HEIGHT, grayscale);
  const int ascent = renderer.getTextHeight(SMALL_FONT_ID);
  const auto drawLine = [&](const char* text, const int center, const int top) {
    renderer.drawText(SMALL_FONT_ID, center - renderer.getTextWidth(SMALL_FONT_ID, text) / 2, top, text);
  };
  int widths[HINT_COUNT]{};
  for (int i = 0; i < HINT_COUNT; i++) {
    if (!isEmpty(labels[i])) widths[i] = renderer.getTextWidth(SMALL_FONT_ID, labels[i]);
  }
  for (int i = 0; i < HINT_COUNT && !grayscale; i++) {
    if (isEmpty(labels[i])) continue;
    const int room = hintLabelRoom(i, widths, centers);
    if (widths[i] <= room) {
      drawLine(labels[i], centers[i], y + (LABEL_HEIGHT - ascent) / 2);
    } else {
      // Two lines set tight, so the second ends above the pill.
      constexpr int LINE_STEP = 15;
      constexpr int LAST_BASELINE = 28;
      const auto lines = renderer.wrappedText(SMALL_FONT_ID, labels[i], room, 2);
      int top = y + LAST_BASELINE - ascent - LINE_STEP * (static_cast<int>(lines.size()) - 1);
      for (const auto& line : lines) {
        drawLine(line.c_str(), centers[i], top);
        top += LINE_STEP;
      }
    }
    const int x = centers[i] - PILL_WIDTH / 2;
    renderer.fillRoundedRect(x, pillY, PILL_WIDTH, PILL_HEIGHT, PILL_RADIUS, true, true, false, false, Color::Black);
    renderer.fillRoundedRect(x + 1, pillY + 2, PILL_WIDTH - 2, PILL_HEIGHT - 2, PILL_RADIUS - 1, true, true, false,
                             false, Color::White);
  }

  renderer.setOrientation(originalOrientation);
}
