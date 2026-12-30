#include "TapZonesSettingsActivity.h"

#if FREEINK_CAP_TOUCH

#include <algorithm>
#include <array>
#include <utility>

#include "CrossPointSettings.h"
#include "components/CatalogScreens.h"
#include "components/UITheme.h"
#include "components/icons/headerIcons.h"

namespace fui = freeink::ui;

namespace {
using tap_zones::Action;

constexpr auto ACTION_LABELS = [] {
  std::array<StrId, static_cast<size_t>(Action::Count)> labels{};
  const auto set = [&labels](const Action action, const StrId label) { labels[static_cast<size_t>(action)] = label; };
  set(Action::None, StrId::STR_NONE_OPT);
  set(Action::Prev, StrId::STR_PREV_PAGE);
  set(Action::Next, StrId::STR_NEXT_PAGE);
  set(Action::Menu, StrId::STR_READER_MENU);
  set(Action::FontSettings, StrId::STR_TEXT_SETTINGS);
  set(Action::ToggleBookmark, StrId::STR_TOGGLE_BOOKMARK);
  set(Action::Bookmarks, StrId::STR_BOOKMARKS);
  set(Action::FullRefresh, StrId::STR_FORCE_REFRESH);
  set(Action::Back, StrId::STR_BACK);
  return labels;
}();
static_assert(std::find(ACTION_LABELS.begin(), ACTION_LABELS.end(), StrId{}) == ACTION_LABELS.end(),
              "a tap-zone action has no label");
}  // namespace

void TapZonesSettingsActivity::onEnter() {
  UiListActivity::onEnter();
  app.on(ACTION_RESET, &TapZonesSettingsActivity::resetActionTrampoline, this);
}

void TapZonesSettingsActivity::resetActionTrampoline(const fui::ActionEvent&, void* user) {
  auto* self = static_cast<TapZonesSettingsActivity*>(user);
  if (self->optionPopup.isActive()) return;
  self->app.clearTapFlash();
  if (!tap_zones::isDefault(SETTINGS.tapZones.data())) {
    tap_zones::reset(SETTINGS.tapZones.data());
    SETTINGS.saveToFile();
  }
  self->requestUpdate();
}

bool TapZonesSettingsActivity::handleCustomInput() {
  return optionPopup.handleInput(mappedInput, [this] { requestUpdate(); });
}

void TapZonesSettingsActivity::navigateButtons() {
  using Button = MappedInputManager::Button;
  if (mappedInput.wasPressed(Button::NavNext) || mappedInput.wasPressed(Button::NavPrevious)) showSelection = true;
  UiListActivity::navigateButtons();
}

void TapZonesSettingsActivity::showNeedMenuMessage() {
  const char* const ok[] = {I18N.get(StrId::STR_OK_BUTTON)};
  optionPopup.showMessage(I18N.get(StrId::STR_TAP_ZONES), I18N.get(StrId::STR_TAP_ZONES_NEED_MENU), ok, 1, 0,
                          [](int) {});
  redrawPopupBackground = true;
}

void TapZonesSettingsActivity::activateIndex(const int index) {
  if (index < 0 || index >= listCount() || optionPopup.isActive()) return;
  app.clearTapFlash();
  nav.selected = index;

  optionPopup.show(StrId::STR_TAP_ZONES, ACTION_LABELS.data(), static_cast<int>(ACTION_LABELS.size()),
                   SETTINGS.tapZones[index], [this, index](const int selected) {
                     if (!tap_zones::set(SETTINGS.tapZones.data(), index, static_cast<Action>(selected))) {
                       showNeedMenuMessage();
                       return;
                     }
                     SETTINGS.saveToFile();
                   });
  requestUpdate();
}

void TapZonesSettingsActivity::render(RenderLock&& lock) {
  if (std::exchange(redrawPopupBackground, false) && optionPopup.isActive()) {
    renderer.clearScreen();
    drawChrome();
    renderUi();
  }
  if (optionPopup.processRender(renderer, mappedInput)) return;
  UiListActivity::render(std::move(lock));
}

void TapZonesSettingsActivity::buildScreen(UiScreen& screen) {
  catalogScreenHeader(screen, renderer, headerTitle(), {fui::bitmapFromIcon(icon_rotate_ccw_32), ACTION_RESET});
  auto margin = fullWidthContentMargin();
  margin.left = margin.right = static_cast<int16_t>(UITheme::getInstance().getMetrics().contentSidePadding);
  screen.setContentMarginFromScreen(margin);

  for (int i = 0; i < tap_zones::CELL_COUNT; ++i) {
    tiles[i].label = I18N.get(ACTION_LABELS[std::min<int>(SETTINGS.tapZones[i], static_cast<int>(Action::Count) - 1)]);
    tiles[i].value = static_cast<int16_t>(i);
    tiles[i].state = showSelection && nav.selected == i ? fui::StateSelected : fui::StateNormal;
  }

  const auto& theme = screen.theme();
  fui::Rect body = screen.body();
  // The grid pictures the physical screen, so its columns are never mirrored.
  const fui::LtrRegion ltr(screen.frame(), body);
  const int16_t gap = theme.spaceSm;
  // Cells mirror the page's proportions, shrunk to fit the space left.
  const int tileWidth = (body.width - 2 * gap) / tap_zones::COLUMNS;
  const int pageHeight = renderer.getScreenHeight();
  const int pageWidth = std::max(1, renderer.getScreenWidth());
  const int fitHeight = (body.height - 2 * gap) / tap_zones::COLUMNS;

  fui::TileGridProps grid;
  grid.items = tiles;
  grid.count = tap_zones::CELL_COUNT;
  grid.action = ACTION_ROW;
  grid.columns = tap_zones::COLUMNS;
  grid.gap = gap;
  grid.tileHeight = static_cast<int16_t>(std::max(1, std::min(fitHeight, tileWidth * pageHeight / pageWidth)));
  grid.text = theme.smallText;
  grid.text.maxLines = 2;
  grid.radius = theme.controlRadius;
  fui::tileGrid(screen.frame(), body, grid);
}

#endif
