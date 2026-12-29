#include "NeoTheme.h"

#include <GfxRenderer.h>

#include "fontIds.h"

// Four separate tabs over the front buttons: a 2 px top edge, 1 px sides, and
// nothing where a button has no function.
void NeoTheme::drawButtonHints(GfxRenderer& renderer, const char* btn1, const char* btn2, const char* btn3,
                               const char* btn4) const {
  if (buttonHintsHidden()) return;

  const GfxRenderer::Orientation originalOrientation = renderer.getOrientation();
  renderer.setOrientation(GfxRenderer::Orientation::Portrait);

  constexpr int BUTTON_WIDTH = 92;
  constexpr int BUTTON_HEIGHT = NeoMetrics::values.buttonHintsHeight;
  constexpr int RADIUS = 4;
  // Same button centres as Lyra: the 528-wide X3 spaces its keys wider than
  // the 480-wide boards.
  constexpr int NARROW_X[] = {40, 136, 252, 348};
  constexpr int WIDE_X[] = {57, 153, 283, 379};
  const int* xs = renderer.getScreenWidth() >= 528 ? WIDE_X : NARROW_X;
  const int y = renderer.getScreenHeight() - BUTTON_HEIGHT;
  const char* labels[] = {btn1, btn2, btn3, btn4};
  const bool grayscale = renderer.getRenderMode() != GfxRenderer::BW && !renderer.grayPlanesAreAbsolute();

  for (int i = 0; i < 4; i++) {
    if (labels[i] == nullptr || labels[i][0] == '\0') continue;
    // Zero gray-plane bits leave the monochrome hint from the base pass intact.
    renderer.fillRoundedRect(xs[i], y, BUTTON_WIDTH, BUTTON_HEIGHT, RADIUS, true, true, false, false,
                             grayscale ? Color::Black : Color::White);
    if (grayscale) continue;
    renderer.drawRoundedRect(xs[i], y, BUTTON_WIDTH, BUTTON_HEIGHT, 1, RADIUS, true, true, false, false, true);
    renderer.fillRect(xs[i] + RADIUS, y + 1, BUTTON_WIDTH - RADIUS * 2, 1);
    drawHintLabel(renderer, SMALL_FONT_ID, labels[i], xs[i], BUTTON_WIDTH, y, BUTTON_HEIGHT);
  }

  renderer.setOrientation(originalOrientation);
}
