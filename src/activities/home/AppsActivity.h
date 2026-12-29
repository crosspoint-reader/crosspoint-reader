#pragma once

#include "activities/UiListActivity.h"

// Neo's Apps entry: the screens Home does not list itself. A plain list until
// the Apps screen of the new design replaces it.
class AppsActivity final : public UiListActivity {
 public:
  explicit AppsActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : UiListActivity("Apps", renderer, mappedInput) {}

  void onEnter() override;

 private:
  enum class App : uint8_t { Plugins, Catalogs, Files, Fonts };
  static constexpr int MAX_ROWS = 4;

  int listCount() const override { return rowCount; }
  const char* headerTitle() const override;
  void buildScreen(UiScreen& screen) override;
  void activateIndex(int index) override;
  void onBackButton() override { onGoHome(); }

  freeink::ui::ListItem rows[MAX_ROWS]{};
  App apps[MAX_ROWS]{};
  int rowCount = 0;
};
