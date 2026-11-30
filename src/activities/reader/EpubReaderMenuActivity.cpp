#include "EpubReaderMenuActivity.h"

#include <BlePageTurner.h>
#include <GfxRenderer.h>
#include <HalFrontlight.h>
#include <I18n.h>

#include <cstdio>

#include "CrossPointSettings.h"
#include "MappedInputManager.h"
#include "ReaderUtils.h"
#include "components/UITheme.h"
#include "components/UiAppHelpers.h"
#include "util/GeminiConfig.h"
#include "util/SlideSwitch.h"

namespace fui = freeink::ui;

EpubReaderMenuActivity::EpubReaderMenuActivity(
    GfxRenderer& renderer, MappedInputManager& mappedInput, const std::string& title, const int currentPage,
    const int totalPages, const int bookProgressPercent, const uint8_t currentOrientation, const bool hasFootnotes,
    const bool hasBookmarks, const bool hasWordLookup, const bool verticalEnabled, const bool furiganaEnabled,
    const bool hasPageText, const bool imageReaderMinimal, const bool mangaMode, const bool hideGenericLookup,
    const bool showPanelsOnlyToggle, const bool panelsOnlyEnabled, const bool scrubOnEnter, const bool hasClippings,
    const char* jumpBackTarget, std::vector<std::string> recentPageLabels)
    : UiListActivity("EpubReaderMenu", renderer, mappedInput),
      scrubOnEnter_(scrubOnEnter),
      menuItems(buildMenuItems(hasFootnotes, hasBookmarks, hasWordLookup, imageReaderMinimal, mangaMode,
                               hideGenericLookup, showPanelsOnlyToggle, hasClippings, jumpBackTarget != nullptr,
                               !recentPageLabels.empty(), gemini::hasKey())),
      hasPageText(hasPageText),
      recentPageLabels(std::move(recentPageLabels)),
      title(title),
      pendingOrientation(currentOrientation),
      pendingVerticalEnabled(verticalEnabled),
      pendingFuriganaEnabled(furiganaEnabled),
      panelsOnlyEnabled(panelsOnlyEnabled),
      currentPage(currentPage),
      totalPages(totalPages),
      bookProgressPercent(bookProgressPercent) {
  if (jumpBackTarget) snprintf(this->jumpBackTarget, sizeof(this->jumpBackTarget), "%s", jumpBackTarget);
  buildMenuRowItems();
}

// Populates menuRowItems's labels/actionValue from menuItems. Called once
// here since menuItems (and thus which rows exist) never changes after
// construction; buildScreen() only touches the two rows with a live value.
void EpubReaderMenuActivity::buildMenuRowItems() {
  for (size_t i = 0; i < menuItems.size() && i < MAX_MENU_ITEMS; i++) {
    fui::ListItem item;
    item.label = I18N.get(menuItems[i].labelId);
    item.actionValue = static_cast<int16_t>(i);
    // Actions that need text on the current page stay listed but disabled when there is none,
    // so their row positions never shift page-to-page (see hasPageText in the header).
    switch (menuItems[i].action) {
      case MenuAction::WORD_LOOKUP:
      case MenuAction::TRANSLATE_PAGE:
      case MenuAction::DISPLAY_QR:
        item.enabled = hasPageText;
        break;
      case MenuAction::JUMP_BACK:
        item.value = jumpBackTarget;
        break;
      case MenuAction::TOGGLE_PANELS_ONLY:
        item.toggle = true;
        item.toggleChecked = panelsOnlyEnabled;
        break;
      // On/off rows carry a switch, like every on/off row in Settings. The state is refreshed
      // in buildScreen(), since it changes without the menu closing.
      case MenuAction::NIGHT_MODE:
        item.toggle = true;
        break;
      default:
        break;
    }
    menuRowItems[i] = item;
  }
}

std::vector<EpubReaderMenuActivity::MenuItem> EpubReaderMenuActivity::buildMenuItems(
    bool hasFootnotes, bool hasBookmarks, bool hasWordLookup, bool imageReaderMinimal, bool mangaMode,
    bool hideGenericLookup, bool showPanelsOnlyToggle, bool hasClippings, bool hasJumpBack, bool hasRecentPages,
    bool hasTranslate) {
  std::vector<MenuItem> items;
  items.reserve(MAX_MENU_ITEMS);

  // Minimal menu for the image readers (XTC): a page-based format has no text/footnotes/vertical
  // toggles, so only chapter select (when present), Go-to-page, bookmarks, screenshot and
  // sync and clear-cache apply. hasFootnotes is repurposed as "has chapters" in this mode.
  if (imageReaderMinimal) {
    if (hasFootnotes) items.push_back({MenuAction::SELECT_CHAPTER, StrId::STR_SELECT_CHAPTER});
    items.push_back({MenuAction::GO_TO_PERCENT, StrId::STR_GO_TO_PERCENT});
    items.push_back({MenuAction::TOGGLE_BOOKMARK, StrId::STR_TOGGLE_BOOKMARK});
    if (hasBookmarks) items.push_back({MenuAction::BOOKMARKS, StrId::STR_BOOKMARKS});
    items.push_back({MenuAction::SCREENSHOT, StrId::STR_SCREENSHOT_BUTTON});
    items.push_back({MenuAction::SYNC, StrId::STR_SYNC_PROGRESS});
    items.push_back({MenuAction::DELETE_CACHE, StrId::STR_DELETE_CACHE});
    return items;
  }

  items.push_back({MenuAction::SELECT_CHAPTER, StrId::STR_SELECT_CHAPTER});
  // Beside the chapter list, so an accidental jump is one press away from being undone.
  if (hasJumpBack) {
    items.push_back({MenuAction::JUMP_BACK, StrId::STR_JUMP_BACK});
  }
  if (hasRecentPages) {
    items.push_back({MenuAction::RECENT_PAGES, StrId::STR_RECENT_PAGES});
  }
  if (hasFootnotes) {
    items.push_back({MenuAction::FOOTNOTES, StrId::STR_FOOTNOTES});
  }
  if (hasWordLookup) {
    items.push_back({MenuAction::WORD_LOOKUP, StrId::STR_WORD_LOOKUP});
  }
  // Page translation needs a Gemini key (Settings > Reader > Translation Settings).
  if (hasTranslate) {
    items.push_back({MenuAction::TRANSLATE_PAGE, StrId::STR_TRANSLATE_PAGE});
  }
  // Vertical text and furigana are text profile settings (Reader Settings -> Text Settings).
  // Reader Settings itself is shown for manga too, filtered down to the settings manga supports.
  if (showPanelsOnlyToggle) {
    items.push_back({MenuAction::TOGGLE_PANELS_ONLY, StrId::STR_PANELS_ONLY});
  }
  items.push_back({MenuAction::READER_SETTINGS, StrId::STR_READER_SETTINGS});
  if (hasBookmarks) {
    items.push_back({MenuAction::BOOKMARKS, StrId::STR_BOOKMARKS});
  }
  items.push_back({MenuAction::TOGGLE_BOOKMARK, StrId::STR_TOGGLE_BOOKMARK});
  items.push_back({MenuAction::SAVE_CLIPPING, StrId::STR_SAVE_CLIPPING});
  if (hasClippings) {
    items.push_back({MenuAction::VIEW_CLIPPINGS, StrId::STR_VIEW_CLIPPINGS});
  }
  items.push_back({MenuAction::NIGHT_MODE, StrId::STR_NIGHT_MODE});
  if (Frontlight.present() && !slideSwitchOwnsLight()) {
    items.push_back({MenuAction::FRONTLIGHT, StrId::STR_FRONTLIGHT});
  }
  if (bleturner::status().compiledIn) {
    items.push_back({MenuAction::BLUETOOTH, StrId::STR_BT_PAGE_TURNER});
  }
  // Free-form dictionary lookup doesn't apply to manga (Word Lookup covers OCR'd text) or to
  // unsegmented Japanese text, where Word Lookup is the only lookup that makes sense. Without a
  // StarDict dictionary configured it has nothing to search.
  if (!mangaMode && !hideGenericLookup && SETTINGS.dictionaryName[0] != '\0') {
    items.push_back({MenuAction::DICTIONARY, StrId::STR_LOOKUP});
  }
  // Text Settings is not re-added here even though upstream lists it: this fork reaches it
  // through READER_SETTINGS above, which manga can open too.
  // Reading Orientation removed from this quick menu entirely; it's a proper setting under
  // Settings > Reader (SettingsList.h, tied to CrossPointSettings::orientation directly) for
  // every reader type now that Reader Settings is reachable from manga too (see above) --
  // ROTATE_SCREEN's handling below (the option popup, pendingOrientation) is unreachable but
  // left in place rather than torn out along with it.
  items.push_back({MenuAction::AUTO_PAGE_TURN, StrId::STR_AUTO_TURN_PAGES_PER_MIN});
  items.push_back({MenuAction::GO_TO_PERCENT, StrId::STR_GO_TO_PERCENT});
  items.push_back({MenuAction::SCREENSHOT, StrId::STR_SCREENSHOT_BUTTON});
  items.push_back({MenuAction::DISPLAY_QR, StrId::STR_DISPLAY_QR});
  items.push_back({MenuAction::GO_HOME, StrId::STR_GO_HOME_BUTTON});
  items.push_back({MenuAction::SYNC, StrId::STR_SYNC_PROGRESS});
  items.push_back({MenuAction::DELETE_CACHE, StrId::STR_DELETE_CACHE});
  return items;
}

void EpubReaderMenuActivity::toggleBluetooth() {
  SETTINGS.ble.enabled = SETTINGS.ble.enabled ? 0 : 1;
  if (!SETTINGS.ble.enabled) bleturner::switchOff();
  SETTINGS.saveToFile();
  // Enabling waits for the main-loop lifecycle's reader heap gates, then says in the status bar
  // whether a remote linked.
  if (SETTINGS.ble.enabled) bleturner::requestConnect();
}

void EpubReaderMenuActivity::closeCancelled() {
  ActivityResult result;
  result.isCancelled = true;
  result.data = MenuResult{-1, pendingOrientation, selectedPageTurnOption};
  setResult(std::move(result));
  finish();
}

bool EpubReaderMenuActivity::handleHomeGesture() {
  closeCancelled();
  return true;
}

void EpubReaderMenuActivity::activateIndex(const int index) {
  if (optionPopup.isActive() || !menuRowItems[index].enabled) return;
  // The activated row leaves this screen (popup or finish); a lingering flash
  // would gray an unrelated element on the next render.
  app.clearTapFlash();
  nav.selected = index;

  const auto selectedAction = menuItems[index].action;
  if (selectedAction == MenuAction::ROTATE_SCREEN) {
    optionPopup.show(StrId::STR_ORIENTATION, orientationLabels.data(), static_cast<int>(orientationLabels.size()),
                     pendingOrientation, [this](int idx) {
                       pendingOrientation = idx;
                       // Rotate the menu immediately. Only the renderer turns;
                       // SETTINGS.orientation stays unchanged so the reader's
                       // result handler still detects the change and reflows.
                       ReaderUtils::applyOrientation(renderer, pendingOrientation);
                       app.setDevice(uiTarget.deviceContext());  // hit rects follow the new frame
                       requestUpdate(true);
                     });
    requestUpdate();
    return;
  }

  if (selectedAction == MenuAction::AUTO_PAGE_TURN) {
    optionPopup.show(I18N.get(StrId::STR_AUTO_TURN_PAGES_PER_MIN), pageTurnLabels.data(),
                     static_cast<int>(pageTurnLabels.size()), selectedPageTurnOption, [this](int idx) {
                       selectedPageTurnOption = idx;
                       requestUpdate();
                     });
    requestUpdate();
    return;
  }

  if (selectedAction == MenuAction::RECENT_PAGES) {
    optionPopup.show(StrId::STR_RECENT_PAGES, recentPageLabels, 0, [this](int idx) {
      MenuResult result{static_cast<int>(MenuAction::RECENT_PAGES), pendingOrientation, selectedPageTurnOption};
      result.recentPageIndex = static_cast<int8_t>(idx);
      setResult(std::move(result));
      finish();  // deferred by ActivityManager, so this popup outlives its callback
    });
    requestUpdate();
    return;
  }

  if (selectedAction == MenuAction::NIGHT_MODE) {
    SETTINGS.screenInverted = SETTINGS.screenInverted == 0 ? 1 : 0;
    SETTINGS.saveToFile();
    requestUpdate();
    return;
  }

  if (selectedAction == MenuAction::BLUETOOTH) {
    toggleBluetooth();
    requestUpdate();
    return;
  }

  if (selectedAction == MenuAction::FRONTLIGHT) {
    const bool lightOn = !Frontlight.isOn();
    Frontlight.setOn(lightOn);
    SETTINGS.frontlightOn = lightOn ? 1 : 0;
    SETTINGS.saveToFile();
    requestUpdate();
    return;
  }

  setResult(MenuResult{static_cast<int>(selectedAction), pendingOrientation, selectedPageTurnOption});
  finish();
}

bool EpubReaderMenuActivity::handleCustomInput() {
  return optionPopup.handleInput(mappedInput, [this] { requestUpdate(); });
}

bool EpubReaderMenuActivity::handleButtons() {
  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    closeCancelled();
    return true;
  }

  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    activateIndex(nav.selected);
    return true;
  }

  return false;
}

int EpubReaderMenuActivity::enabledIndexFrom(int index, const int direction) const {
  const int count = listCount();
  for (int checked = 0; checked < count; checked++) {
    if (menuRowItems[index].enabled) return index;
    index = direction > 0 ? ButtonNavigator::nextIndex(index, count) : ButtonNavigator::previousIndex(index, count);
  }
  return nav.selected;
}

void EpubReaderMenuActivity::navigateButtons() {
  const int count = listCount();
  buttonNavigator.onNextPress(
      [this, count] { moveSelectionTo(enabledIndexFrom(ButtonNavigator::nextIndex(nav.selected, count), 1)); });
  buttonNavigator.onPreviousPress(
      [this, count] { moveSelectionTo(enabledIndexFrom(ButtonNavigator::previousIndex(nav.selected, count), -1)); });
  buttonNavigator.onNextContinuous([this, count] {
    moveSelectionTo(enabledIndexFrom(ButtonNavigator::nextPageIndex(nav.selected, count, nav.visibleRows), 1));
  });
  buttonNavigator.onPreviousContinuous([this, count] {
    moveSelectionTo(enabledIndexFrom(ButtonNavigator::previousPageIndex(nav.selected, count, nav.visibleRows), -1));
  });
}

void EpubReaderMenuActivity::buildScreen(UiScreen& screen) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, true, false);
  // Content: the safe area minus the header band GUI.drawHeader paints.
  screen.setContentMarginFromScreen(fui::Insets{
      static_cast<int16_t>(safe.y + metrics.topPadding + metrics.headerHeight),
      static_cast<int16_t>(renderer.getScreenWidth() - (safe.x + safe.width)),
      static_cast<int16_t>(renderer.getScreenHeight() - (safe.y + safe.height)), static_cast<int16_t>(safe.x)});

  // Progress summary where the old sub-header band sat.
  std::string progressLine;
  if (totalPages > 0) {
    char pages[48];
    I18N.formatCount(pages, sizeof(pages), StrId::STR_PAGES_COUNT, totalPages);
    progressLine = std::string(tr(STR_CHAPTER_PREFIX)) + std::to_string(currentPage) + "/" +
                   std::to_string(totalPages) + pages + "  |  ";
  }
  progressLine += std::string(tr(STR_BOOK_PREFIX)) + std::to_string(bookProgressPercent) + "%";
  const fui::Rect band = screen.takeTop(static_cast<int16_t>(metrics.tabBarHeight));
  const int16_t pad = screen.theme().headerSidePadding;
  screen.target().text(band.inset(fui::Insets{0, pad, 0, pad}), progressLine.c_str(), screen.theme().smallText);
  screen.spacer(static_cast<int16_t>(metrics.verticalSpacing));

  // menuRowItems's labels/actionValue were set once in the constructor (see
  // buildMenuRowItems()); only rows with live values need refreshing here.
  for (size_t i = 0; i < menuItems.size(); i++) {
    const auto action = menuItems[i].action;
    if (action == MenuAction::ROTATE_SCREEN) {
      menuRowItems[i].value = I18N.get(orientationLabels[pendingOrientation]);
    } else if (action == MenuAction::AUTO_PAGE_TURN) {
      menuRowItems[i].value = pageTurnLabels[selectedPageTurnOption];
    } else if (action == MenuAction::NIGHT_MODE) {
      // A switch row draws its state in the switch, so the value slot stays empty.
      menuRowItems[i].toggleChecked = SETTINGS.screenInverted != 0;
    } else if (action == MenuAction::BLUETOOTH) {
      menuRowItems[i].toggleChecked = SETTINGS.ble.enabled != 0;
    } else if (action == MenuAction::FRONTLIGHT) {
      menuRowItems[i].value = I18N.get(Frontlight.isOn() ? StrId::STR_STATE_ON : StrId::STR_STATE_OFF);
    }
  }

  fui::ListProps props;
  props.items = menuRowItems;
  props.count = static_cast<uint16_t>(menuItems.size());
  props.action = ACTION_ROW;
  props.inputMask = fui::InputTouch;  // physical buttons stay in loop()
  props.valueInset = 8;               // air between the value and the row edge
  applySwitchStyle(props);            // pill switches, as everywhere else
  // Label at the value's font size: both sides of the row read as one unit.
  // maxLines=2 also marks the style caller-owned (see textStyleUnset).
  props.labelText = screen.theme().smallText;
  props.labelText.maxLines = 2;
  const fui::Rect listRect = screen.body();
  syncListViewport(screen, props);
  screen.list(props);

  thinDisabledRows(renderer, screen, props, listRect, listCount(), nav.visibleRows);
}

void EpubReaderMenuActivity::drawChrome() {
  // Header via GUI.drawHeader (already FreeInkUI-themed) for the battery
  // indicator; the rest of the screen renders through the app.
  GUI.drawHeader(renderer, UITheme::getInstance().getHeaderRect(renderer, true, false), title.c_str());
}

void EpubReaderMenuActivity::render(RenderLock&&) {
  if (optionPopup.processRender(renderer, mappedInput)) return;

  renderer.clearScreen();
  drawChrome();

  renderUi();

  drawFooter();
  // A reader page with images leaves gray charge that a FAST diff cannot drive out,
  // so the page shows through this screen. One HALF pass on entry scrubs it; moving
  // the selection afterwards stays fast.
  const bool scrub = scrubOnEnter_ && firstPaint_;
  firstPaint_ = false;
  renderer.displayBuffer(scrub ? HalDisplay::HALF_REFRESH : HalDisplay::FAST_REFRESH);
}
