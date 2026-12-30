#pragma once

#include "activities/UiListActivity.h"
#include "components/OptionPopup.h"

// A source label opens a picker. The rest of the row keeps its normal action.
class SettingsSourceList : public UiListActivity {
 protected:
  using UiListActivity::UiListActivity;
  static constexpr int16_t VALUE_INSET = 8;
  struct SourceRow {
    const freeink::ui::ListItem* item;
    StrId title;
    bool useDevice;
    bool (*select)(bool);
  };
  virtual SourceRow sourceRow(int index) const = 0;
  OptionPopup optionPopup;
  bool redrawPopupBackground = false;

 private:
  uint32_t lastRenderVisit = 0;
  void openSourcePicker(int index, SourceRow row);
  bool handleCustomInput() override;
#if FREEINK_CAP_TOUCH
  void onRowAction(const freeink::ui::ActionEvent& event) override;
#endif

 public:
  void render(RenderLock&& lock) override;
};
