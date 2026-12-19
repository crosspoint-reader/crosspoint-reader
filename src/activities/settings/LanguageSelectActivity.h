#pragma once

#include <GfxRenderer.h>
#include <I18n.h>

#include "activities/UiListActivity.h"

class MappedInputManager;

/**
 * Activity for selecting UI language
 */
class LanguageSelectActivity final : public UiListActivity {
 public:
  explicit LanguageSelectActivity(GfxRenderer& renderer, MappedInputManager& mappedInput);

  void onEnter() override;

 private:
  int listCount() const override { return totalItems; }
  void buildScreen(UiScreen& screen) override;
  void activateIndex(int index) override;
  const char* headerTitle() const override;

  // Languages this build can actually show: the compiled ones
  // (custom_i18n_builtin_langs) plus any language with a pack on the SD card.
  // Filled in onEnter(); the Storage checks happen there, not per row build.
  constexpr static uint8_t kMaxLanguageRows = 36;
  uint8_t totalItems = 0;
  uint8_t languageOrder[kMaxLanguageRows]{};

  // Row storage: at most one row per language, so a fixed-capacity array avoids
  // any heap allocation for the row list. Built once in onEnter() —
  // activateIndex() finishes the activity immediately on selection, so
  // buildScreen() never needs to see a different "Selected" row within one
  // visit.
  freeink::ui::ListItem rowItems[kMaxLanguageRows]{};
};
