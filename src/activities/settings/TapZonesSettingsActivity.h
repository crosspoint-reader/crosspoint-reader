#pragma once

#include <BoardConfig.h>

#if FREEINK_CAP_TOUCH

#include "activities/UiListActivity.h"
#include "components/OptionPopup.h"
#include "util/TapZones.h"

// Edits the reader's 3x3 tap-zone grid: tap a cell to choose its action.
// Rows are the cells (row-major); the header icon resets the grid.
class TapZonesSettingsActivity final : public UiListActivity {
 public:
  TapZonesSettingsActivity(GfxRenderer& renderer, MappedInputManager& input)
      : UiListActivity("TapZonesSettings", renderer, input) {}

 private:
  static constexpr freeink::ui::ActionId ACTION_RESET = ACTION_USER;

  freeink::ui::TileGridItem tiles[tap_zones::CELL_COUNT]{};
  OptionPopup optionPopup;
  // Buttons move a cell highlight; a touch-only user never sees one.
  bool showSelection = false;
  // The error box is shorter than the picker it replaces, so repaint the screen first.
  bool redrawPopupBackground = false;

  int listCount() const override { return tap_zones::CELL_COUNT; }
  const char* headerTitle() const override { return tr(STR_TAP_ZONES); }
  // The FreeInkUI header owns the title and reset touch target.
  void drawChrome() override {}
  void buildScreen(UiScreen& screen) override;
  void onEnter() override;
  void activateIndex(int index) override;
  bool handleCustomInput() override;
  void navigateButtons() override;
  void render(RenderLock&&) override;
  void showNeedMenuMessage();
  static void resetActionTrampoline(const freeink::ui::ActionEvent& event, void* user);
};

#endif
