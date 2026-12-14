#pragma once

#include <BoardConfig.h>

#if FREEINK_CAP_TOUCH

#include "activities/UiListActivity.h"
#include "components/OptionPopup.h"
#include "util/TapZones.h"

// Edits the reader's 3x3 tap-zone grid: tap a cell to choose its action.
// Rows 0-8 are the cells (row-major); the last row resets the grid.
class TapZonesSettingsActivity final : public UiListActivity {
 public:
  TapZonesSettingsActivity(GfxRenderer& renderer, MappedInputManager& input)
      : UiListActivity("TapZonesSettings", renderer, input) {}

 private:
  static constexpr int RESET_INDEX = tap_zones::CELL_COUNT;

  freeink::ui::TileGridItem tiles[tap_zones::CELL_COUNT]{};
  OptionPopup optionPopup;
  // Buttons move a cell highlight; a touch-only user never sees one.
  bool showSelection = false;
  // The error box is shorter than the picker it replaces, so repaint the screen first.
  bool redrawPopupBackground = false;

  int listCount() const override { return tap_zones::CELL_COUNT + 1; }
  const char* headerTitle() const override { return tr(STR_TAP_ZONES); }
  void buildScreen(UiScreen& screen) override;
  void activateIndex(int index) override;
  bool handleCustomInput() override;
  void navigateButtons() override;
  void render(RenderLock&&) override;
  void showNeedMenuMessage();
};

#endif
