#include "StatusBarSettingsActivity.h"

#include <GfxRenderer.h>
#include <HalClock.h>
#include <I18n.h>

#include <memory>

#include "CrossPointSettings.h"
#include "MappedInputManager.h"
#include "components/UITheme.h"
#include "fontIds.h"

namespace fui = freeink::ui;

namespace {
constexpr int TITLE_ITEMS = 3;
const StrId titleNames[TITLE_ITEMS] = {StrId::STR_BOOK, StrId::STR_CHAPTER, StrId::STR_HIDE};

constexpr int PROGRESS_BAR_ITEMS = 3;
const StrId progressBarNames[PROGRESS_BAR_ITEMS] = {StrId::STR_BOOK, StrId::STR_CHAPTER, StrId::STR_HIDE};

constexpr int PROGRESS_BAR_THICKNESS_ITEMS = 3;
const StrId progressBarThicknessNames[PROGRESS_BAR_THICKNESS_ITEMS] = {
    StrId::STR_PROGRESS_BAR_THIN, StrId::STR_PROGRESS_BAR_MEDIUM, StrId::STR_PROGRESS_BAR_THICK};

constexpr int LEFT_RIGHT_ITEMS = CrossPointSettings::STATUS_BAR_BATTERY_POSITION_COUNT;
const StrId batteryPositionNames[LEFT_RIGHT_ITEMS] = {StrId::STR_DIR_LEFT, StrId::STR_DIR_RIGHT};

constexpr int EDGE_ITEMS = CrossPointSettings::PROGRESS_BAR_POSITION_COUNT;
const StrId edgeNames[EDGE_ITEMS] = {StrId::STR_BOTTOM, StrId::STR_TOP};

// Index == CrossPointSettings::STATUS_BAR_CLOCK_MODE: hidden, or the corner of the status bar the clock sits in.
constexpr int CLOCK_ITEMS = CrossPointSettings::STATUS_BAR_CLOCK_MODE_COUNT;
const StrId clockNames[CLOCK_ITEMS] = {StrId::STR_HIDE, StrId::STR_DIR_RIGHT, StrId::STR_DIR_LEFT};

const int verticalPreviewTextPadding = 40;

}  // namespace

StatusBarSettingsActivity::StatusBarSettingsActivity(GfxRenderer& renderer, MappedInputManager& mappedInput,
                                                     const bool progressOnly)
    : UiListActivity("StatusBarSettings", renderer, mappedInput), progressOnly(progressOnly) {}

void StatusBarSettingsActivity::onEnter() {
  UiListActivity::onEnter();

  // Clamp values in case of corrupt or migrated data.
  if (SETTINGS.statusBarTitle >= TITLE_ITEMS) SETTINGS.statusBarTitle = CrossPointSettings::HIDE_TITLE;
  if (SETTINGS.statusBarBottomTitle >= TITLE_ITEMS) SETTINGS.statusBarBottomTitle = CrossPointSettings::HIDE_TITLE;
  if (SETTINGS.statusBarProgressBar >= PROGRESS_BAR_ITEMS) {
    SETTINGS.statusBarProgressBar = CrossPointSettings::STATUS_BAR_PROGRESS_BAR::HIDE_PROGRESS;
  }
  if (SETTINGS.statusBarProgressBarThickness >= PROGRESS_BAR_THICKNESS_ITEMS) {
    SETTINGS.statusBarProgressBarThickness = CrossPointSettings::STATUS_BAR_PROGRESS_BAR_THICKNESS::PROGRESS_BAR_NORMAL;
  }
  if (SETTINGS.statusBarClock >= CLOCK_ITEMS) SETTINGS.statusBarClock = CrossPointSettings::STATUS_BAR_CLOCK_HIDE;
  if (SETTINGS.statusBarBatteryPosition >= LEFT_RIGHT_ITEMS) {
    SETTINGS.statusBarBatteryPosition = CrossPointSettings::BATTERY_LEFT;
  }
  if (SETTINGS.statusBarProgressBarPosition >= EDGE_ITEMS) {
    SETTINGS.statusBarProgressBarPosition = CrossPointSettings::PROGRESS_BAR_BOTTOM;
  }

  showPage(progressOnly ? Page::Progress : Page::Menu);
}

// Rows of each screen, in order. The clock row only exists on devices where the RTC probe found hardware; time,
// zone and format live in Settings > System > Clock.
void StatusBarSettingsActivity::showPage(const Page next) {
  const Page previous = page;
  page = next;
  rowCount = 0;
  const auto add = [this](const Row row) { rows_[rowCount++] = row; };
  switch (page) {
    case Page::Menu:
      add(Row::OpenTop);
      add(Row::OpenBottom);
      break;
    case Page::Top:
      add(Row::Battery);
      add(Row::BatteryPosition);
      if (halClock.isAvailable()) add(Row::Clock);
      add(Row::TopTitle);
      break;
    case Page::Bottom:
      add(Row::BottomTitle);
      add(Row::PageCount);
      add(Row::BookPercent);
      break;
    case Page::Progress:
      add(Row::ProgressMode);
      add(Row::ProgressThickness);
      add(Row::ProgressPosition);
      break;
  }

  for (int i = 0; i < rowCount; i++) {
    // Start from a clean item: a row that was a checkbox on the previous screen must not keep its checkbox.
    rowItems_[i] = fui::ListItem{};
    rowItems_[i].label = I18N.get(rowLabelId(rows_[i]));
    rowItems_[i].actionValue = static_cast<int16_t>(i);
  }
  // Coming back from a screen, land on the entry that opened it.
  int selection = 0;
  if (page == Page::Menu && previous != Page::Menu) selection = static_cast<int>(previous) - 1;
  moveSelectionTo(selection);
}

bool StatusBarSettingsActivity::handleCustomInput() {
  return optionPopup.handleInput(mappedInput, [this] { requestUpdate(); });
}

void StatusBarSettingsActivity::onBackButton() {
  if (page != Page::Menu && !progressOnly) {
    showPage(Page::Menu);
    requestUpdate();
    return;
  }
  finish();
}

void StatusBarSettingsActivity::activateIndex(const int index) {
  if (optionPopup.isActive()) return;
  if (index < 0 || index >= rowCount) return;
  nav.selected = index;
  // Activation opens a popup/sub-screen or repaints a new value; a lingering
  // flash would gray an unrelated row.
  app.clearTapFlash();
  handleSelection();
  requestUpdate();
}

void StatusBarSettingsActivity::handleSelection() {
  switch (rows_[nav.selected]) {
    case Row::OpenTop:
      showPage(Page::Top);
      return;
    case Row::OpenBottom:
      showPage(Page::Bottom);
      return;
    case Row::Battery:
      SETTINGS.statusBarBattery = (SETTINGS.statusBarBattery + 1) % 2;
      break;
    case Row::BatteryPosition:
      // Two choices: a tap flips them, as every other two-value setting does.
      SETTINGS.statusBarBatteryPosition = (SETTINGS.statusBarBatteryPosition + 1) % LEFT_RIGHT_ITEMS;
      break;
    case Row::Clock:
      optionPopup.show(StrId::STR_CLOCK, clockNames, CLOCK_ITEMS, SETTINGS.statusBarClock, [this](int idx) {
        SETTINGS.statusBarClock = idx;
        SETTINGS.saveToFile();
      });
      return;
    case Row::TopTitle:
      optionPopup.show(StrId::STR_TOP_BAR_TITLE, titleNames, TITLE_ITEMS, SETTINGS.statusBarTitle, [this](int idx) {
        SETTINGS.statusBarTitle = idx;
        SETTINGS.saveToFile();
      });
      return;
    case Row::BottomTitle:
      optionPopup.show(StrId::STR_BOTTOM_BAR_TITLE, titleNames, TITLE_ITEMS, SETTINGS.statusBarBottomTitle,
                       [this](int idx) {
                         SETTINGS.statusBarBottomTitle = idx;
                         SETTINGS.saveToFile();
                       });
      return;
    case Row::PageCount:
      SETTINGS.statusBarChapterPageCount = (SETTINGS.statusBarChapterPageCount + 1) % 2;
      break;
    case Row::BookPercent:
      SETTINGS.statusBarBookProgressPercentage = (SETTINGS.statusBarBookProgressPercentage + 1) % 2;
      break;
    case Row::ProgressMode:
      optionPopup.show(StrId::STR_PROGRESS_BAR, progressBarNames, PROGRESS_BAR_ITEMS, SETTINGS.statusBarProgressBar,
                       [this](int idx) {
                         SETTINGS.statusBarProgressBar = idx;
                         SETTINGS.saveToFile();
                       });
      return;
    case Row::ProgressThickness:
      optionPopup.show(StrId::STR_PROGRESS_BAR_THICKNESS, progressBarThicknessNames, PROGRESS_BAR_THICKNESS_ITEMS,
                       SETTINGS.statusBarProgressBarThickness, [this](int idx) {
                         SETTINGS.statusBarProgressBarThickness = idx;
                         SETTINGS.saveToFile();
                       });
      return;
    case Row::ProgressPosition:
      SETTINGS.statusBarProgressBarPosition = (SETTINGS.statusBarProgressBarPosition + 1) % EDGE_ITEMS;
      break;
  }
  SETTINGS.saveToFile();
}

StrId StatusBarSettingsActivity::rowLabelId(const Row row) {
  switch (row) {
    case Row::OpenTop:
      return StrId::STR_TOP_BAR;
    case Row::OpenBottom:
      return StrId::STR_BOTTOM_BAR;
    case Row::ProgressMode:
      return StrId::STR_PROGRESS_BAR;
    case Row::Battery:
      return StrId::STR_BATTERY;
    case Row::BatteryPosition:
      return StrId::STR_BATTERY_POSITION;
    case Row::Clock:
      return StrId::STR_CLOCK;
    case Row::TopTitle:
    case Row::BottomTitle:
      return StrId::STR_TITLE;
    case Row::PageCount:
      return StrId::STR_CHAPTER_PAGE_COUNT;
    case Row::BookPercent:
      return StrId::STR_BOOK_PROGRESS_PERCENTAGE;
    case Row::ProgressThickness:
      return StrId::STR_PROGRESS_BAR_THICKNESS;
    case Row::ProgressPosition:
      return StrId::STR_PROGRESS_BAR_POSITION;
  }
  return StrId::STR_TITLE;
}

std::string StatusBarSettingsActivity::rowValueText(const Row row) const {
  switch (row) {
    case Row::BatteryPosition:
      return I18N.get(batteryPositionNames[SETTINGS.statusBarBatteryPosition]);
    case Row::Clock:
      return I18N.get(clockNames[SETTINGS.statusBarClock]);
    case Row::TopTitle:
      return I18N.get(titleNames[SETTINGS.statusBarTitle]);
    case Row::BottomTitle:
      return I18N.get(titleNames[SETTINGS.statusBarBottomTitle]);
    case Row::ProgressMode:
      return I18N.get(progressBarNames[SETTINGS.statusBarProgressBar]);
    case Row::ProgressThickness:
      return I18N.get(progressBarThicknessNames[SETTINGS.statusBarProgressBarThickness]);
    case Row::ProgressPosition:
      return I18N.get(edgeNames[SETTINGS.statusBarProgressBarPosition]);
    default:
      return "";
  }
}

const char* StatusBarSettingsActivity::pageTitle() const {
  switch (page) {
    case Page::Top:
      return tr(STR_TOP_BAR);
    case Page::Bottom:
      return tr(STR_BOTTOM_BAR);
    case Page::Progress:
      return tr(STR_PROGRESS_BAR);
    default:
      return tr(STR_CUSTOMISE_STATUS_BAR);
  }
}

void StatusBarSettingsActivity::buildScreen(UiScreen& screen) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  // The bar screens reserve the bottom band for the live preview (label + bar) so the list never runs underneath
  // it, plus the button-hints row below.
  const int previewBand =
      previewShown() ? metrics.statusBarVerticalMargin + verticalPreviewTextPadding + metrics.verticalSpacing : 0;
  screen.setContentMarginFromScreen(fui::Insets{static_cast<int16_t>(metrics.topPadding + metrics.headerHeight), 0,
                                                static_cast<int16_t>(metrics.buttonHintsHeight + previewBand), 0});
  screen.spacer(static_cast<int16_t>(metrics.verticalSpacing));

  // Only the live value text needs refreshing here, by assigning into the existing rowValues_ strings.
  for (int i = 0; i < rowCount; i++) {
    rowValues_[i] = rowValueText(rows_[i]);
    rowItems_[i].value = rowValues_[i].empty() ? nullptr : rowValues_[i].c_str();
    switch (rows_[i]) {
      case Row::Battery:
        GUI.setCheckboxRow(rowItems_[i], SETTINGS.statusBarBattery);
        break;
      case Row::PageCount:
        GUI.setCheckboxRow(rowItems_[i], SETTINGS.statusBarChapterPageCount);
        break;
      case Row::BookPercent:
        GUI.setCheckboxRow(rowItems_[i], SETTINGS.statusBarBookProgressPercentage);
        break;
      default:
        break;
    }
  }

  fui::ListProps props;
  props.items = rowItems_;
  props.count = static_cast<uint16_t>(rowCount);
  props.action = ACTION_ROW;
  props.inputMask = fui::InputTouch;  // physical buttons stay in loop()
  props.valueInset = 8;               // air between the value and the row edge
  props.labelText = screen.theme().smallText;
  props.labelText.maxLines = 2;  // also the explicitly-set marker, see SettingsActivity
  syncListViewport(screen, props);
  screen.list(props);
}

void StatusBarSettingsActivity::render(RenderLock&&) {
  if (optionPopup.processRender(renderer, mappedInput)) return;

  renderer.clearScreen();

  const auto& metrics = UITheme::getInstance().getMetrics();
  const auto pageWidth = renderer.getScreenWidth();

  // Header via GUI.drawHeader (already FreeInkUI-themed) for the battery indicator; the list renders through the
  // app; the preview stays raw.
  GUI.drawHeader(renderer, Rect{0, metrics.topPadding, pageWidth, metrics.headerHeight}, pageTitle());

  renderUi();

  const auto labels = mappedInput.mapLabels(tr(STR_BACK), tr(STR_TOGGLE), tr(STR_DIR_UP), tr(STR_DIR_DOWN));
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);

  if (previewShown()) {
    // The bar as the reader draws it, as a footer directly above the button hints.
    const bool top = page == Page::Top;
    const uint8_t titleMode = top ? SETTINGS.statusBarTitle : SETTINGS.statusBarBottomTitle;
    std::string title;
    if (titleMode == CrossPointSettings::STATUS_BAR_TITLE::BOOK_TITLE) {
      title = tr(STR_EXAMPLE_BOOK);
    } else if (titleMode == CrossPointSettings::STATUS_BAR_TITLE::CHAPTER_TITLE) {
      title = tr(STR_EXAMPLE_CHAPTER);
    }
    const int lane = metrics.statusBarVerticalMargin;
    const int barY = renderer.getScreenHeight() - metrics.buttonHintsHeight - lane - 4;
    if (top) {
      GUI.drawTopBar(renderer, std::move(title), barY);
    } else {
      GUI.drawBottomBar(renderer, 75, 8, 32, std::move(title), barY);
    }
    renderer.drawCenteredText(
        UI_10_FONT_ID, renderer.getScreenHeight() - lane - metrics.buttonHintsHeight - verticalPreviewTextPadding,
        tr(STR_PREVIEW));
  }

  renderer.displayBuffer();
}
