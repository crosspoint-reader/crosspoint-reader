#pragma once

#include <functional>
#include <string>
#include <utility>

#include "activities/Activity.h"
#include "util/ButtonNavigator.h"

// Shown on boot/wake while the lock screen is enabled: a PIN keypad plus the owner's message lines.
// Back puts the device back to sleep; a correct PIN runs onUnlock (normal boot routing).
class LockScreenActivity final : public Activity {
 public:
  explicit LockScreenActivity(GfxRenderer& renderer, MappedInputManager& mappedInput,
                              std::function<void()> onUnlockCallback)
      : Activity("LockScreen", renderer, mappedInput), onUnlock(std::move(onUnlockCallback)) {}

  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;

  // True while the lock screen is the foreground activity.
  static bool isShowing() { return showing; }

 private:
  static inline bool showing = false;
  std::function<void()> onUnlock;
  ButtonNavigator buttonNavigator;
  std::string pinText;
  int selectedRow = 0;
  int selectedCol = 0;
  bool showError = false;
  bool pendingUnlock = false;

  bool handleKeyPress();
  void verifyPin();
};
