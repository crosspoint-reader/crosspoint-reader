#pragma once

#include "OpdsServerStore.h"
#include "activities/UiListActivity.h"

/**
 * Edit screen for a single OPDS server.
 * Shows Name, URL, Username, Password fields and a Delete option.
 * Used for both adding new servers and editing existing ones.
 */
class OpdsSettingsActivity final : public UiListActivity {
 public:
  /**
   * @param serverIndex Index into OpdsServerStore, or -1 for a new server
   */
  explicit OpdsSettingsActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, int serverIndex = -1);

  void onEnter() override;

 private:
  int serverIndex;
  OpdsServer editServer;
  bool isNewServer = false;
  bool showSaveError = false;

  int listCount() const override { return getMenuItemCount(); }
  void buildScreen(UiScreen& screen) override;
  void activateIndex(int index) override;
  const char* headerTitle() const override;
  void drawFooter() override;

  int getMenuItemCount() const;
  void handleSelection();
  bool saveServer();

  // Fixed row storage includes Delete and the optional Tailscale toggle.
#ifdef CROSSPOINT_TAILNET
  static constexpr int MAX_MENU_ITEMS = 8;
#else
  static constexpr int MAX_MENU_ITEMS = 7;
#endif
  freeink::ui::ListItem fieldRowItems[MAX_MENU_ITEMS]{};

  // Masked "Name: ******" display text for the two custom header rows.
  // fieldRowItems[i].value points here, so these must outlive each render
  // (unlike Name/URL/Username, which point directly into editServer's fields).
  std::string headerDisplayBuf[OpdsServer::MAX_CUSTOM_HEADERS];
};
