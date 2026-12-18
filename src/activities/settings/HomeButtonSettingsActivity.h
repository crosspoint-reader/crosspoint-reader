#pragma once

#include "HomeButtonSettings.h"
#include "activities/UiListActivity.h"
#include "components/OptionPopup.h"

class HomeButtonSettingsActivity final : public UiListActivity {
 public:
  HomeButtonSettingsActivity(GfxRenderer& renderer, MappedInputManager& input,
                             const ButtonGestureSettings& gestures = home_button::SCREEN)
      : UiListActivity("HomeButtonSettings", renderer, input), gestures(gestures) {}

 private:
  static constexpr int GESTURE_COUNT = 3;

  const ButtonGestureSettings& gestures;
  freeink::ui::ListItem rows[GESTURE_COUNT]{};
  OptionPopup optionPopup;

  int listCount() const override { return GESTURE_COUNT; }
  const char* headerTitle() const override { return I18N.get(gestures.title); }
  void buildScreen(UiScreen& screen) override;
  void activateIndex(int index) override;
  bool handleCustomInput() override;
  void render(RenderLock&&) override;
};
