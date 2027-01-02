#pragma once

#include "CrossPointSettings.h"
#include "activities/Activity.h"

// Full-screen version of the screen shift: a frame on the edge of the content area, moved with the direction buttons
// (or taps near an edge) until all four sides clear the case.
class ScreenAlignActivity final : public Activity {
 public:
  explicit ScreenAlignActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : Activity("ScreenAlign", renderer, mappedInput) {}

  void onEnter() override;
  void loop() override;
  void render(RenderLock&&) override;

 private:
  // Previewed values: SETTINGS gets them only on Done. Written under RenderLock.
  uint8_t shiftX = SETTINGS.screenShiftX;
  uint8_t shiftY = SETTINGS.screenShiftY;

  void move(int right, int down);
};
