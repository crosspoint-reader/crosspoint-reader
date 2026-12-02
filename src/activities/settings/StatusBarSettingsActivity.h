#pragma once
#include <string>

#include "activities/UiListActivity.h"
#include "components/OptionPopup.h"

// Reader bar configuration: a menu of three screens (top bar, bottom bar, progress bar). The top and bottom bar
// screens show a live preview of that bar.
class StatusBarSettingsActivity final : public UiListActivity {
 public:
  // progressOnly opens straight onto the progress bar screen, as its own entry in the Reader settings.
  explicit StatusBarSettingsActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, bool progressOnly = false);

  // The most rows any screen shows.
  static constexpr int MAX_ROWS = 4;

  void onEnter() override;
  void render(RenderLock&&) override;

 private:
  enum class Page : uint8_t { Menu, Top, Bottom, Progress };
  enum class Row : uint8_t {
    OpenTop,
    OpenBottom,
    Battery,
    BatteryPosition,
    Clock,
    TopTitle,
    BottomTitle,
    PageCount,
    BookPercent,
    ProgressMode,
    ProgressThickness,
    ProgressPosition,
  };

  OptionPopup optionPopup;
  const bool progressOnly;
  Page page = Page::Menu;
  Row rows_[MAX_ROWS]{};
  int rowCount = 0;

  int listCount() const override { return rowCount; }
  void buildScreen(UiScreen& screen) override;
  void activateIndex(int index) override;
  bool handleCustomInput() override;
  void onBackButton() override;

  void showPage(Page next);
  void handleSelection();
  static StrId rowLabelId(Row row);
  std::string rowValueText(Row row) const;
  bool previewShown() const { return page == Page::Top || page == Page::Bottom; }
  const char* pageTitle() const;

  // Fixed-capacity row storage: no heap allocation for the list. Labels are set when a page is shown;
  // buildScreen() only refreshes the live value text.
  std::string rowValues_[MAX_ROWS];
  freeink::ui::ListItem rowItems_[MAX_ROWS]{};
};
