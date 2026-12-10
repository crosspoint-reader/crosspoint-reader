#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "XtcZoomBuild.h"
#include "activities/UiListActivity.h"

#if XTC_ZOOM_SUPPORTED
class XtcReaderMenuActivity final : public UiListActivity {
 public:
  enum class Action : int { Chapters = 0, Zoom = 1, Rotation = 2 };

  XtcReaderMenuActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, bool hasChapters);

  bool handleHomeGesture() override;

 private:
  enum class Row : uint8_t { Chapters, Zoom, Rotation, LongConfirmAction };
  static constexpr size_t MAX_ROWS = 4;

  std::array<Row, MAX_ROWS> rows{};
  std::array<freeink::ui::ListItem, MAX_ROWS> rowItems{};
  size_t rowCount = 0;
  bool showSaveError = false;

  void buildRows(bool hasChapters);
  int listCount() const override { return static_cast<int>(rowCount); }
  void buildScreen(UiScreen& screen) override;
  void activateIndex(int index) override;
  bool handleButtons() override;
  void closeCancelled();
  void drawChrome() override;
  void drawFooter() override;
};
#endif
