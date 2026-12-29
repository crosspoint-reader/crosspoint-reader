#include "AppsActivity.h"

#include <I18n.h>
#include <Logging.h>
#include <Memory.h>

#include "CrossPointSettings.h"
#include "activities/ActivityManager.h"
#include "activities/settings/FontDownloadActivity.h"
#include "components/UiAppHelpers.h"

namespace fui = freeink::ui;

void AppsActivity::onEnter() {
  UiListActivity::onEnter();
  rowCount = 0;
  const auto add = [this](const App app, const StrId label, const UIIcon icon) {
    fui::ListItem& row = rows[rowCount];
    row = {};
    row.label = I18N.get(label);
    row.icon = listIconFor(icon);
    row.actionValue = static_cast<int16_t>(rowCount);
    GUI.setNavigationRow(row);
    apps[rowCount++] = app;
  };
  if (SETTINGS.pluginsEnabled) add(App::Plugins, StrId::STR_PLUGINS, UIIcon::Plugins);
  add(App::Catalogs, StrId::STR_OPDS_BROWSER, UIIcon::Book);
  add(App::Files, StrId::STR_BROWSE_FILES, UIIcon::Folder);
  add(App::Fonts, StrId::STR_MANAGE_FONTS, UIIcon::Text);
}

const char* AppsActivity::headerTitle() const { return tr(STR_APPS); }

void AppsActivity::buildScreen(UiScreen& screen) {
  screen.setContentMarginFromScreen(fullWidthContentMargin());
  fui::ListProps props = makeListProps();
  props.items = rows;
  props.count = static_cast<uint16_t>(rowCount);
  props.action = ACTION_ROW;
  syncListViewport(screen, props);
  screen.list(props);
}

void AppsActivity::activateIndex(const int index) {
  if (index < 0 || index >= rowCount) return;
  nav.selected = index;
  app.clearTapFlash();
  switch (apps[index]) {
    case App::Plugins:
      activityManager.goToPlugins();
      break;
    case App::Catalogs:
      activityManager.goToBrowser();
      break;
    case App::Files:
      activityManager.goToFileBrowser();
      break;
    case App::Fonts: {
      auto fonts = makeUniqueNoThrow<FontDownloadActivity>(renderer, mappedInput);
      if (!fonts) {
        LOG_ERR("APPS", "OOM: font manager");
        return;
      }
      startActivityForResult(std::move(fonts), [](const ActivityResult&) { SETTINGS.saveToFile(); });
      break;
    }
  }
}
