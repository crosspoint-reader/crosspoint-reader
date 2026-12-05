#pragma once

#include <string>

#include "activities/UiListActivity.h"

// Settings > General > Lock Screen: on/off, PIN and the two owner message lines shown on the lock screen.
class LockScreenSettingsActivity final : public UiListActivity {
 public:
  explicit LockScreenSettingsActivity(GfxRenderer& renderer, MappedInputManager& mappedInput);

  static constexpr int ROW_ENABLED = 0;
  static constexpr int ROW_PIN = 1;
  static constexpr int ROW_LINE1 = 2;
  static constexpr int ROW_LINE2 = 3;
  static constexpr int ROW_COUNT = 4;

 private:
  int listCount() const override { return ROW_COUNT; }
  void buildScreen(UiScreen& screen) override;
  void activateIndex(int index) override;
  const char* headerTitle() const override;

  // New PIN flow; enableAfter turns the lock on once a PIN is saved (enabling with no PIN set).
  void promptNewPin(bool enableAfter);
  void promptConfirmPin(bool enableAfter);
  void promptMessageLine(char* dest, size_t destSize, const char* title);

  std::string pendingNewPin;
  std::string rowValues_[ROW_COUNT];
  freeink::ui::ListItem rowItems_[ROW_COUNT]{};
};
