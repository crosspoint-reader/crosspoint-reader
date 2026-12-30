#include "SettingsActivity.h"

#include <BlePageTurner.h>
#include <BoardConfig.h>
#include <GfxRenderer.h>
#include <HalClock.h>
#include <HalDisplay.h>
#include <LibraryBuilder.h>
#include <Logging.h>
#include <Memory.h>
#include <WiFi.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "AboutActivity.h"
#include "BleSettingsActivity.h"
#include "ButtonRemapActivity.h"
#include "ClearCacheActivity.h"
#include "ClockSettingsActivity.h"
#include "CrossPointSettings.h"
#include "FontDownloadActivity.h"
#include "HomeButtonSettingsActivity.h"
#include "KOReaderSettingsActivity.h"
#include "KeyboardLayoutsActivity.h"
#include "LanguageSelectActivity.h"
#if CROSSPOINT_DESSEN_APPS
#include "util/HomeApps.h"
#endif
#include "MappedInputManager.h"
#include "OpdsServerListActivity.h"
#include "OtaUpdateActivity.h"
#include "ProfileSource.h"
#include "ReaderProfile.h"
#include "SdCardFontSystem.h"
#include "SdFirmwareUpdateActivity.h"
#include "SettingsList.h"
#include "SilentRestart.h"
#include "StatusBarSettingsActivity.h"
#include "TapZonesSettingsActivity.h"
#include "TextSettingsActivity.h"
#include "activities/home/ProfileActivity.h"
#include "activities/network/WifiSelectionActivity.h"
#include "activities/util/IntervalSelectionActivity.h"
#include "components/UITheme.h"
#include "components/UIThemeTokens.h"
#include "components/UiAppHelpers.h"
#include "fontIds.h"
#include "util/PluginEvents.h"

namespace fui = freeink::ui;

namespace {
// Shared-list filtering for this board; false drops the row from the device UI
// (it stays in the shared list for the web settings API).
SettingsSection sectionFor(const SettingInfo& setting);

bool showOnDevice(const SettingInfo& setting) {
  // Gesture actions live on their own sub-screens (HomeButtonSettingsActivity).
  if (sectionFor(setting) == SettingsSection::End || home_button::isSetting(setting.valuePtr)) return false;
#if FREEINK_DEVICE_METALIO_EINK4_PLUS
  if (shortcut_button::isSetting(setting.valuePtr)) return false;
#endif
  if (setting.valuePtr == &CrossPointSettings::hapticIntensity &&
      SETTINGS.vibration == CrossPointSettings::VIBRATION_OFF) {
    return false;
  }
  // Merged into the Text Settings screen.
  if (setting.category == StrId::STR_CAT_READER && setting.inTextSettings) return false;
  return true;
}
// End = not a row here: other categories (KOReader Sync, Status Bar, ...)
// only group the web UI; their rows live on their own sub-screens.
SettingsSection sectionFor(const SettingInfo& setting) {
  if (setting.valuePtr == &CrossPointSettings::moveFinishedToReadFolder)
    return ReaderProfile::sharedDevice() ? SettingsSection::End : SettingsSection::Library;
  if (setting.valuePtr == &CrossPointSettings::libraryUseMetadata ||
      setting.valuePtr == &CrossPointSettings::libraryRecentOpenedOnly ||
      setting.valuePtr == &CrossPointSettings::removeReadBooksFromRecents) {
    return SettingsSection::Library;
  }
  if (setting.valuePtr == &CrossPointSettings::sleepTimeoutMinutes) return SettingsSection::Display;
  if (setting.category == StrId::STR_CAT_DISPLAY) return SettingsSection::Display;
  if (setting.category == StrId::STR_CAT_READER) return SettingsSection::Reader;
  if (setting.category == StrId::STR_CAT_CONTROLS) return SettingsSection::Controls;
  if (setting.category == StrId::STR_CAT_SYSTEM) return SettingsSection::General;
  return SettingsSection::End;
}

// The shared long-press setting deliberately appears in both button groups.
bool belongsToControlsGroup(const SettingInfo& setting, ControlsGroup group) {
  const auto field = setting.valuePtr;
  const bool power =
      setting.key && (std::strcmp(setting.key, "shortPwrBtn") == 0 || std::strcmp(setting.key, "doublePwrBtn") == 0);
  const bool menu = setting.key && std::strcmp(setting.key, "longPressMenuFunction") == 0;
  const bool shared = field == &CrossPointSettings::longPressButtonBehavior;
  switch (group) {
    case ControlsGroup::Power:
      return power;
    case ControlsGroup::Front:
      return shared || menu || field == &CrossPointSettings::frontButtonFollowOrientation ||
             field == &CrossPointSettings::backShortToFileBrowser;
    case ControlsGroup::Side:
      return shared || field == &CrossPointSettings::sideButtonLayout ||
             field == &CrossPointSettings::sideButtonFollowOrientation;
    case ControlsGroup::Touch:
      return field == &CrossPointSettings::touchReaderControls || field == &CrossPointSettings::nextPageSwipe ||
             field == &CrossPointSettings::prevPageSwipe || field == &CrossPointSettings::menuSwipeUp ||
             field == &CrossPointSettings::edgeLightSwipes;
    case ControlsGroup::Root:
      return !belongsToControlsGroup(setting, ControlsGroup::Power) &&
             !belongsToControlsGroup(setting, ControlsGroup::Front) &&
             !belongsToControlsGroup(setting, ControlsGroup::Side) &&
             !belongsToControlsGroup(setting, ControlsGroup::Touch);
  }
  return false;
}

// Device-only action rows added per section, beyond the shared list.
constexpr size_t EXTRA_ROWS_PER_SECTION = 6;
}  // namespace

void SettingsActivity::rebuildSettings() {
  // Pick up any fonts uploaded/deleted over the web server since the last
  // reader activity ran — otherwise the font-family picker shows stale list.
  sdFontSystem.refreshIfDirty();

  // Rescan /dictionaries on every rebuild to pick up dictionaries copied to the
  // SD card since the last visit. Only the Reader section shows the row.
  std::vector<DictionaryEntry> dictionaries;
  if (section == SettingsSection::Reader) DictionaryRegistry::discover(dictionaries);

  auto all = getSettingsList(&sdFontSystem.registry(), &dictionaries);

  const auto include = [this](const SettingInfo& setting) {
    return sectionFor(setting) == section && showOnDevice(setting) &&
           (section != SettingsSection::Controls || belongsToControlsGroup(setting, controlsGroup));
  };
  const size_t count = std::count_if(all.begin(), all.end(), include);
  settings.clear();
  settings.reserve(count + EXTRA_ROWS_PER_SECTION);

  const auto addAction = [this](SettingsSection target, StrId name, SettingAction action) {
    if (target == section) settings.push_back(SettingInfo::Action(name, action));
  };

  // Language leads so a user stuck in an unfamiliar language finds it first.
  addAction(SettingsSection::General, StrId::STR_LANGUAGE, SettingAction::Language);
  addAction(SettingsSection::General, StrId::STR_KEYBOARD_LAYOUTS, SettingAction::KeyboardLayouts);
#if CROSSPOINT_DESSEN_APPS
  addAction(SettingsSection::Display, StrId::STR_HOME_LAUNCHER, SettingAction::HomeApp);
#endif
  addAction(SettingsSection::Reader, StrId::STR_TEXT_SETTINGS, SettingAction::TextSettings);
  addAction(SettingsSection::Reader, StrId::STR_MANAGE_FONTS, SettingAction::DownloadFonts);
  if (section == SettingsSection::Controls) {
    // Remapping assigns four roles to four distinct physical front keys.
    const bool canRemapFront = !BoardConfig::hasTouch() && BoardConfig::hasHorizontalKeys();
    if (controlsGroup == ControlsGroup::Root) {
#if FREEINK_CAP_TOUCH
      if (BoardConfig::hasHomeKey()) {
        addAction(section, StrId::STR_HOME_BUTTON, SettingAction::HomeButton);
      }
#endif
      const auto addGroup = [&](ControlsGroup group, StrId title, SettingAction action) {
        if (std::any_of(all.begin(), all.end(),
                        [&](const SettingInfo& setting) {
                          return sectionFor(setting) == section && showOnDevice(setting) &&
                                 belongsToControlsGroup(setting, group);
                        }) ||
            (group == ControlsGroup::Front && canRemapFront)) {
          addAction(section, title, action);
        }
      };
      addGroup(ControlsGroup::Power, StrId::STR_POWER_BUTTON, SettingAction::ControlsPower);
      if (!BoardConfig::hasTouch()) {
        addGroup(ControlsGroup::Front, StrId::STR_FRONT_BUTTONS, SettingAction::ControlsFront);
      }
      addGroup(ControlsGroup::Side, StrId::STR_SIDE_BUTTONS, SettingAction::ControlsSide);
      addGroup(ControlsGroup::Touch, StrId::STR_TAPS_AND_GESTURES, SettingAction::ControlsTouch);
    } else if (controlsGroup == ControlsGroup::Front && canRemapFront) {
      addAction(section, StrId::STR_REMAP_FRONT_BUTTONS, SettingAction::RemapFrontButtons);
    }
#if FREEINK_DEVICE_METALIO_EINK4_PLUS
    if (controlsGroup == ControlsGroup::Side) {
      addAction(section, StrId::STR_SHORTCUT_BUTTON, SettingAction::ShortcutButton);
    }
#endif
#if FREEINK_CAP_TOUCH
    if (controlsGroup == ControlsGroup::Touch && BoardConfig::hasTouch()) {
      addAction(section, StrId::STR_TAP_ZONES, SettingAction::TapZones);
    }
#endif
  }

  for (auto& setting : all) {
    if (!include(setting)) continue;
    if (section == SettingsSection::Controls && setting.valuePtr == &CrossPointSettings::longPressButtonBehavior) {
      setting.nameId = StrId::STR_PAGE_TURN_LONG_PRESS;
    }
    const bool isUiTheme = setting.nameId == StrId::STR_UI_THEME;
    settings.push_back(std::move(setting));
    if (isUiTheme) addAction(SettingsSection::Display, StrId::STR_UI_FONT, SettingAction::UiFont);
  }

  if (section == SettingsSection::Controls && controlsGroup == ControlsGroup::Front) {
    for (const char* key : {"longPressButtonBehavior", "longPressMenuFunction"}) {
      const auto row = std::find_if(settings.begin(), settings.end(), [key](const SettingInfo& setting) {
        return setting.key && std::strcmp(setting.key, key) == 0;
      });
      if (row != settings.end()) std::rotate(row, row + 1, settings.end());
    }
  }

#if FREEINK_DEVICE_EEGO_A4
  if (BoardConfig::isEegoA4()) {
    addAction(SettingsSection::Display, StrId::STR_EEGO_A4_CALIBRATE_DISPLAY, SettingAction::CalibrateDisplay);
  }
#endif

  // Clock configuration only exists where the RTC probe found hardware.
  if (halClock.isAvailable()) {
    addAction(SettingsSection::General, StrId::STR_CLOCK, SettingAction::ClockSettings);
  }
  addAction(SettingsSection::Reader, StrId::STR_CUSTOMISE_STATUS_BAR, SettingAction::CustomiseStatusBar);
  addAction(SettingsSection::Reader, StrId::STR_CLEAR_READING_CACHE, SettingAction::ClearCache);

  addAction(SettingsSection::Library, StrId::STR_READER_PROFILE, SettingAction::Profiles);
  addAction(SettingsSection::Library, StrId::STR_LIBRARY_REBUILD, SettingAction::RefreshLibrary);

  addAction(SettingsSection::Network, StrId::STR_WIFI_NETWORKS, SettingAction::Network);
  if (bleturner::status().compiledIn) {
    addAction(SettingsSection::Network, StrId::STR_BT_PAGE_TURNER, SettingAction::Bluetooth);
  }
  addAction(SettingsSection::Network, StrId::STR_KOREADER_SYNC, SettingAction::KOReaderSync);
  addAction(SettingsSection::Network, StrId::STR_OPDS_SERVERS, SettingAction::OPDSBrowser);
  addAction(SettingsSection::Network, StrId::STR_PLUGINS, SettingAction::Plugins);

  // OTA fetches this board's own release asset (see OtaUpdater); boards whose
  // asset isn't published yet just report no update available. The Picco's
  // stock layout has one app slot (partitions_picco.csv), so it cannot update
  // itself either way.
  if (!BoardConfig::isPicco()) {
    addAction(SettingsSection::General, StrId::STR_CHECK_UPDATES, SettingAction::CheckForUpdates);
    addAction(SettingsSection::General, StrId::STR_SD_FIRMWARE_UPDATE, SettingAction::SdFirmwareUpdate);
  }
  addAction(SettingsSection::General, StrId::STR_ABOUT, SettingAction::About);
  rebuildRowItems();
}

SettingsActivity::SettingsActivity(GfxRenderer& renderer, MappedInputManager& mappedInput,
                                   const SettingsSection section, const ControlsGroup controlsGroup)
    : SettingsSourceList("Settings", renderer, mappedInput), section(section), controlsGroup(controlsGroup) {}

void SettingsActivity::onEnter() {
  UiListActivity::onEnter();

  preserveQuickResumeTimeoutOn =
      SETTINGS.quickResumeSleepScreen == CrossPointSettings::QUICK_RESUME_SLEEP_SCREEN::QUICK_RESUME_AFTER_TIMEOUT;
  quickResumeTimeoutAutoEnabled = false;
  syncQuickResumeTimeoutForSleepScreen(/*sleepScreenChanged=*/true, /*quickResumeTimeoutChanged=*/false);

  rebuildSettings();
}

// Rebuilds rowValues_/rowItems_ (label + actionValue) for settings.
// Structural — call only when the setting list changes, never from
// buildScreen(), which only refreshes rowValues_ content and rowItems_[].value
// pointers in place.
void SettingsActivity::rebuildRowItems() {
  rowValues_.assign(settings.size(), std::string());
  rowItems_.clear();
  rowItems_.reserve(settings.size());
  for (size_t i = 0; i < settings.size(); i++) {
    fui::ListItem item;
    item.label = I18N.get(settings[i].nameId);
    item.actionValue = static_cast<int16_t>(i);
    rowItems_.push_back(item);
  }
}

const char* SettingsActivity::headerTitle() const {
  switch (controlsGroup) {
    case ControlsGroup::Power:
      return tr(STR_POWER_BUTTON);
    case ControlsGroup::Front:
      return tr(STR_FRONT_BUTTONS);
    case ControlsGroup::Side:
      return tr(STR_SIDE_BUTTONS);
    case ControlsGroup::Touch:
      return tr(STR_TAPS_AND_GESTURES);
    case ControlsGroup::Root:
      break;
  }
  return I18N.get(SETTINGS_SECTION_TITLES[static_cast<size_t>(section)]);
}

void SettingsActivity::activateIndex(const int index) {
  if (optionPopup.isActive()) return;
  // Most rows repaint a different surface (popup, sub-activity, new value);
  // a lingering tap flash would gray an unrelated element.
  app.clearTapFlash();
  nav.selected = index;
  toggleSelectedSetting();
  requestUpdate();
}

void SettingsActivity::applyUiSettingChange(uint8_t CrossPointSettings::* valuePtr) {
  // Theme changes take effect immediately, on this screen — reload the theme
  // and re-derive the app's tokens so the very next repaint is in the new look.
  if (valuePtr != &CrossPointSettings::uiTheme) {
    return;
  }
  UITheme::getInstance().reload();
  // Re-derive the shared tokens for the new look; the gate stays closed until
  // the repaint that rebuilds the interaction table in the new layout.
  resetUi();
}

SettingsSourceList::SourceRow SettingsActivity::sourceRow(int index) const {
  const auto& setting = settings[index];
  if (setting.action == SettingAction::Network)
    return {&rowItems_[index], setting.nameId, SETTINGS.useDeviceWifi, ProfileSource::setWifi};
  if (setting.action == SettingAction::OPDSBrowser)
    return {&rowItems_[index], setting.nameId, SETTINGS.useDeviceOpds, ProfileSource::setOpds};
  return {};
}

void SettingsActivity::manageNetworkList(SettingAction action) {
  if (action == SettingAction::OPDSBrowser) {
    auto activity = makeUniqueNoThrow<OpdsServerListActivity>(renderer, mappedInput);
    if (!activity) {
      LOG_ERR("SETTINGS", "OOM: OpdsServerListActivity");
      return;
    }
    startActivityForResult(std::move(activity), [](const ActivityResult&) { SETTINGS.saveToFile(); });
    return;
  }
  auto activity = makeUniqueNoThrow<WifiSelectionActivity>(renderer, mappedInput, false);
  if (!activity) {
    LOG_ERR("SETTINGS", "OOM: WifiSelectionActivity");
    return;
  }
  startActivityForResult(std::move(activity), [](const ActivityResult&) {
    SETTINGS.saveToFile();
    // Every other WiFi consumer hands the radio to a session it owns;
    // these rows only save credentials, so nothing here would ever
    // release the driver's heap. The scan alone brings it up, so tear
    // down whether or not the user joined a network.
    if (WiFi.getMode() == WIFI_MODE_NULL) return;
    WiFi.disconnect(false);
    delay(30);
    // Unlike the onExit() teardowns, this runs from the loop task with
    // no lock held; the restart popup paints straight to the panel.
    RenderLock lock;
    silentRestartToSettings();
  });
}

void SettingsActivity::toggleSelectedSetting() {
  mappedInput.resetHomeButtonInput();
  const int selectedSetting = nav.selected;
  if (selectedSetting < 0 || selectedSetting >= static_cast<int>(settings.size())) {
    return;
  }

  const auto& setting = settings[selectedSetting];
  const bool sleepScreenChanged = setting.valuePtr == &CrossPointSettings::sleepScreen;
  const bool quickResumeTimeoutChanged = setting.valuePtr == &CrossPointSettings::quickResumeSleepScreen;

  if (setting.nameId == StrId::STR_TIME_TO_SLEEP) {
    openSleepTimeoutPicker();
    return;
  }

  if (setting.type == SettingType::TOGGLE && setting.valuePtr != nullptr) {
    // Toggle the boolean value using the member pointer
    const bool currentValue = SETTINGS.*(setting.valuePtr);
    SETTINGS.*(setting.valuePtr) = !currentValue;
  } else if (setting.type == SettingType::ENUM && setting.valuePtr != nullptr) {
    const uint8_t currentValue = SETTINGS.*(setting.valuePtr);
    const auto enumLabels = setting.enumLabels();
    if (enumLabels.size() > 2) {
      const auto valuePtr = setting.valuePtr;
      optionPopup.show(setting.nameId, enumLabels.data(), static_cast<int>(enumLabels.size()), currentValue,
                       [this, valuePtr, sleepScreenChanged, quickResumeTimeoutChanged](int idx) {
                         SETTINGS.*valuePtr = idx;
                         syncQuickResumeTimeoutForSleepScreen(sleepScreenChanged, quickResumeTimeoutChanged);
                         SETTINGS.saveToFile();
                         rebuildSettings();
                         applyUiSettingChange(valuePtr);
                       });
      requestUpdate();
      return;
    }
    SETTINGS.*(setting.valuePtr) = (currentValue + 1) % static_cast<uint8_t>(enumLabels.size());
  } else if (setting.type == SettingType::ENUM && setting.valueGetter && setting.valueSetter) {
    const uint8_t totalValues = setting.enumStringValues.empty()
                                    ? static_cast<uint8_t>(setting.enumLabels().size())
                                    : static_cast<uint8_t>(setting.enumStringValues.size());
    const uint8_t cur = setting.valueGetter();
    if (totalValues > 2) {
      const auto valueSetter = setting.valueSetter;
      auto onSelect = [this, valueSetter, sleepScreenChanged, quickResumeTimeoutChanged](int idx) {
        valueSetter(idx);
        syncQuickResumeTimeoutForSleepScreen(sleepScreenChanged, quickResumeTimeoutChanged);
        SETTINGS.saveToFile();
        rebuildSettings();
      };
      if (!setting.enumStringValues.empty()) {
        optionPopup.show(setting.nameId, setting.enumStringValues, cur, std::move(onSelect));
      } else {
        const auto enumLabels = setting.enumLabels();
        optionPopup.show(setting.nameId, enumLabels.data(), static_cast<int>(enumLabels.size()), cur,
                         std::move(onSelect));
      }
      requestUpdate();
      return;
    }
    setting.valueSetter((cur + 1) % totalValues);
  } else if (setting.type == SettingType::VALUE && setting.valuePtr != nullptr) {
    const int8_t currentValue = SETTINGS.*(setting.valuePtr);
    if (currentValue + setting.valueRange.step > setting.valueRange.max) {
      SETTINGS.*(setting.valuePtr) = setting.valueRange.min;
    } else {
      SETTINGS.*(setting.valuePtr) = currentValue + setting.valueRange.step;
    }
  } else if (setting.type == SettingType::ACTION) {
    auto resultHandler = [this](const ActivityResult&) { SETTINGS.saveToFile(); };

    switch (setting.action) {
      case SettingAction::ControlsPower:
      case SettingAction::ControlsFront:
      case SettingAction::ControlsSide:
      case SettingAction::ControlsTouch: {
        ControlsGroup group = ControlsGroup::Root;
        switch (setting.action) {
          case SettingAction::ControlsPower:
            group = ControlsGroup::Power;
            break;
          case SettingAction::ControlsFront:
            group = ControlsGroup::Front;
            break;
          case SettingAction::ControlsSide:
            group = ControlsGroup::Side;
            break;
          case SettingAction::ControlsTouch:
            group = ControlsGroup::Touch;
            break;
          default:
            break;  // Only the four group actions reach this branch.
        }
        // The activity stack owns the child until Back returns to this menu.
        auto activity = makeUniqueNoThrow<SettingsActivity>(renderer, mappedInput, SettingsSection::Controls, group);
        if (!activity) {
          LOG_ERR("SET", "OOM: Controls settings (%u bytes)", static_cast<unsigned>(sizeof(SettingsActivity)));
          return;
        }
        startActivityForResult(std::move(activity), [this](const ActivityResult&) { requestUpdate(); });
        return;
      }
#if FREEINK_CAP_TOUCH
      case SettingAction::HomeButton:
        openButtonGestures(home_button::SCREEN);
        return;
#if FREEINK_DEVICE_METALIO_EINK4_PLUS
      case SettingAction::ShortcutButton:
        openButtonGestures(shortcut_button::SCREEN);
        return;
#endif
      case SettingAction::TapZones: {
        auto activity = makeUniqueNoThrow<TapZonesSettingsActivity>(renderer, mappedInput);
        if (!activity) {
          LOG_ERR("SET", "OOM: Tap zones settings");
          return;
        }
        startActivityForResult(std::move(activity), [this](const ActivityResult&) { requestUpdate(); });
        return;
      }
#endif
      case SettingAction::RemapFrontButtons:
        startActivityForResult(std::make_unique<ButtonRemapActivity>(renderer, mappedInput), resultHandler);
        break;
      case SettingAction::CustomiseStatusBar:
        startActivityForResult(std::make_unique<StatusBarSettingsActivity>(renderer, mappedInput), resultHandler);
        break;
      case SettingAction::ClockSettings:
        if (auto activity = makeUniqueNoThrow<ClockSettingsActivity>(renderer, mappedInput)) {
          startActivityForResult(std::move(activity), resultHandler);
        } else {
          LOG_ERR("SETTINGS", "OOM: ClockSettingsActivity");
        }
        break;
      case SettingAction::KOReaderSync:
        startActivityForResult(std::make_unique<KOReaderSettingsActivity>(renderer, mappedInput), resultHandler);
        break;
      case SettingAction::OPDSBrowser:
      case SettingAction::Network:
        manageNetworkList(setting.action);
        break;
      case SettingAction::Bluetooth: {
        auto activity = makeUniqueNoThrow<BleSettingsActivity>(renderer, mappedInput);
        if (!activity) {
          LOG_ERR("SETTINGS", "OOM: BleSettingsActivity");
          return;
        }
        startActivityForResult(std::move(activity), resultHandler);
        break;
      }
      case SettingAction::ClearCache:
        startActivityForResult(std::make_unique<ClearCacheActivity>(renderer, mappedInput), resultHandler);
        break;
      case SettingAction::Profiles: {
        auto picker = makeUniqueNoThrow<ProfileActivity>(renderer, mappedInput);
        if (!picker) {
          LOG_ERR("SET", "OOM: profile picker");
          return;
        }
        startActivityForResult(
            std::move(picker), [this, shared = ReaderProfile::sharedDevice()](const ActivityResult&) {
              if (shared == ReaderProfile::sharedDevice()) return;
              // Removing the last other reader restores the automatic move setting.
              RenderLock lock(*this);
              rebuildSettings();
              const auto row = std::find_if(settings.begin(), settings.end(), [](const SettingInfo& item) {
                return item.action == SettingAction::Profiles;
              });
              if (row != settings.end()) nav.selected = static_cast<int>(row - settings.begin());
              nav.follow(listCount());
            });
        break;
      }
      case SettingAction::RefreshLibrary: {
        // Blocking, like the Library screen's own rebuild: the walk needs the
        // card to itself, so the render task stays locked out.
        RenderLock lock;
        GUI.drawPopup(renderer, tr(STR_LIBRARY_REBUILDING));
        library::BuildStats stats;
        const bool ok = library::buildLibraryIndex("/", stats, SETTINGS.libraryUseMetadata != 0);
        if (!ok) LOG_ERR("SET", "library index build failed");
        GUI.drawPopup(renderer, ok ? tr(STR_LIBRARY_REBUILD_DONE) : tr(STR_LIBRARY_REBUILD_FAILED));
        delay(1000);
        requestUpdate();
        break;
      }
      case SettingAction::CheckForUpdates:
        startActivityForResult(std::make_unique<OtaUpdateActivity>(renderer, mappedInput), resultHandler);
        break;
      case SettingAction::SdFirmwareUpdate:
        startActivityForResult(std::make_unique<SdFirmwareUpdateActivity>(renderer, mappedInput), resultHandler);
        break;
      case SettingAction::DownloadFonts:
        startActivityForResult(std::make_unique<FontDownloadActivity>(renderer, mappedInput),
                               [this](const ActivityResult&) {
                                 SETTINGS.saveToFile();
                                 rebuildSettings();
                               });
        break;
      case SettingAction::TextSettings: {
        // A source change can select a different SD font before a book opens.
        RenderLock lock;
        sdFontSystem.ensureLoaded(renderer, /*retryUnavailable=*/false);
      }
        startActivityForResult(std::make_unique<TextSettingsActivity>(renderer, mappedInput, &sdFontSystem.registry(),
                                                                      TextSettingsActivity::Tab::Family),
                               [this](const ActivityResult&) {
                                 // TextSettingsActivity saves on each change; no save needed here.
                                 rebuildSettings();
                               });
        break;
      case SettingAction::Language:
        // Row labels are translated once in rebuildRowItems() and don't
        // re-run on Pop (see ActivityManager::loop()), so a language switch
        // needs an explicit rebuild here rather than the generic resultHandler.
        startActivityForResult(std::make_unique<LanguageSelectActivity>(renderer, mappedInput),
                               [this](const ActivityResult&) {
                                 SETTINGS.saveToFile();
                                 rebuildSettings();
                               });
        break;
#if CROSSPOINT_DESSEN_APPS
      case SettingAction::HomeApp: {
        const std::vector<HomeApp> apps = scanHomeApps();
        std::vector<std::string> options;
        options.reserve(apps.size() + 1);
        options.emplace_back("Default (CrossPoint)");
        int current = 0;
        for (size_t i = 0; i < apps.size(); i++) {
          options.push_back(apps[i].title);
          if (apps[i].appPath == SETTINGS.customHomeApp) current = static_cast<int>(i) + 1;
        }
        optionPopup.show(StrId::STR_HOME_LAUNCHER, options, current, [this, apps](const int idx) {
          if (idx <= 0 || idx > static_cast<int>(apps.size())) {
            SETTINGS.customHomeApp[0] = '\0';
          } else {
            strncpy(SETTINGS.customHomeApp, apps[idx - 1].appPath.c_str(), sizeof(SETTINGS.customHomeApp) - 1);
            SETTINGS.customHomeApp[sizeof(SETTINGS.customHomeApp) - 1] = '\0';
          }
          SETTINGS.saveToFile();
          rebuildSettings();
        });
        requestUpdate();
        return;
      }
#endif
#if FREEINK_DEVICE_EEGO_A4
      case SettingAction::CalibrateDisplay: {
        const char* const options[] = {tr(STR_CANCEL), tr(STR_CONFIRM)};
        optionPopup.showMessage(
            tr(STR_EEGO_A4_CALIBRATE_DISPLAY), tr(STR_EEGO_A4_CALIBRATE_DISPLAY_PROMPT), options, 2, 0,
            [this](int selection) {
              if (selection != 1) return;
              // Keep other renders off the panel until the measurement finishes.
              RenderLock lock;
              renderer.clearScreen();
              GUI.drawPopup(renderer, tr(STR_EEGO_A4_CALIBRATING_DISPLAY));
              const auto median = display.calibrateVcom();
              if (median) {
                LOG_INF("SET", "Display calibration saved: VCOM 0x%02X", static_cast<unsigned>(median));
              } else {
                LOG_ERR("SET",
                        "Display calibration failed; previous setting kept. On early failure, check panel response.");
              }
              const char* const done[] = {tr(STR_OK_BUTTON)};
              optionPopup.showMessage(tr(STR_EEGO_A4_CALIBRATE_DISPLAY),
                                      median ? tr(STR_DONE) : tr(STR_ERROR_GENERAL_FAILURE), done, 1, 0, nullptr);
              redrawPopupBackground = true;
            });
        break;
      }
#endif
      case SettingAction::UiFont: {
        const auto& families = sdFontSystem.registry().getFamilies();
        std::vector<std::string> options;
        options.reserve(families.size() + 1);
        options.emplace_back(tr(STR_DEFAULT_VALUE));
        int current = 0;
        for (const auto& fam : families) {
          if (!SdCardFontSystem::supportsUiFont(fam)) continue;
          if (fam.name == sdFontSystem.activeUiFontName()) current = static_cast<int>(options.size());
          options.push_back(fam.name);
        }
        optionPopup.show(StrId::STR_UI_FONT, std::move(options), current, [this](const int idx) {
          const char* name = idx == 0 ? "" : optionPopup.optionLabel(idx);
          bool applied;
          {
            RenderLock lock;
            if (strcmp(name, sdFontSystem.activeUiFontName()) == 0 && strcmp(name, SETTINGS.uiFontFamilyName) == 0)
              return;
            char previous[sizeof(SETTINGS.uiFontFamilyName)];
            snprintf(previous, sizeof(previous), "%s", sdFontSystem.activeUiFontName());
            applied = sdFontSystem.applyUiFont(renderer, name);
            if (!applied && previous[0] != '\0') sdFontSystem.applyUiFont(renderer, previous);
            resetUi();
            if (!applied) {
              const char* const errorOptions[] = {tr(STR_OK_BUTTON)};
              optionPopup.showMessage("", tr(STR_UI_FONT_LOAD_FAILED), errorOptions, 1, 0, nullptr);
              redrawPopupBackground = true;
            }
          }
          if (!applied) return;
          if (strcmp(name, SETTINGS.uiFontFamilyName) != 0) {
            snprintf(SETTINGS.uiFontFamilyName, sizeof(SETTINGS.uiFontFamilyName), "%s", name);
            SETTINGS.saveToFile();
          }
          rebuildSettings();
        });
        requestUpdate();
        return;
      }
      case SettingAction::Plugins: {
        const bool shared = ReaderProfile::sharedDevice();
        const char* options[] = {tr(STR_ENABLED), tr(STR_DISABLED), tr(STR_CANCEL)};
        RenderLock pickerLock;
        optionPopup.showMessage(tr(STR_PLUGINS), shared ? tr(STR_PROFILE_PLUGINS) : "", options, 3,
                                SETTINGS.pluginsEnabled ? 0 : 1, [this](const int idx) {
                                  if (idx == 2) return;
                                  RenderLock lock;
                                  SETTINGS.pluginsEnabled = idx == 0 ? 1 : 0;
                                  // Turning plugins on brings back a dismissed Plugin Hub install row.
                                  if (SETTINGS.pluginsEnabled) SETTINGS.pluginHubPromptHidden = 0;
                                  SETTINGS.saveToFile();
                                  // Applies to event delivery now, not after a reboot.
                                  pluginevents::refreshSubscriptions();
                                  rebuildSettings();
                                });
        requestUpdate();
        return;
      }
      case SettingAction::KeyboardLayouts:
        if (auto activity = makeUniqueNoThrow<KeyboardLayoutsActivity>(renderer, mappedInput)) {
          startActivityForResult(std::move(activity), nullptr);
        } else {
          LOG_ERR("SETTINGS", "OOM: KeyboardLayoutsActivity");
        }
        break;
      case SettingAction::About:
        if (auto activity = makeUniqueNoThrow<AboutActivity>(renderer, mappedInput)) {
          startActivityForResult(std::move(activity), nullptr);
        } else {
          LOG_ERR("SETTINGS", "OOM: AboutActivity");
        }
        break;
      case SettingAction::None:
        // Do nothing
        break;
    }
    return;  // Results will be handled in the result handler, so we can return early here
  } else {
    return;
  }

  syncQuickResumeTimeoutForSleepScreen(sleepScreenChanged, quickResumeTimeoutChanged);
  SETTINGS.saveToFile();
  const auto valuePtr = setting.valuePtr;  // rebuildSettings() replaces `setting`
  rebuildSettings();
  applyUiSettingChange(valuePtr);
  // Rows can appear/disappear with a change (e.g. the footnote-back toggle).
  nav.selected = std::min(selectedSetting, static_cast<int>(settings.size()) - 1);
}

void SettingsActivity::syncQuickResumeTimeoutForSleepScreen(bool sleepScreenChanged, bool quickResumeTimeoutChanged) {
  if (quickResumeTimeoutChanged) {
    preserveQuickResumeTimeoutOn =
        SETTINGS.quickResumeSleepScreen == CrossPointSettings::QUICK_RESUME_SLEEP_SCREEN::QUICK_RESUME_AFTER_TIMEOUT;
    quickResumeTimeoutAutoEnabled = false;
  }

  if (SETTINGS.sleepScreen == CrossPointSettings::SLEEP_SCREEN_MODE::QUICK_RESUME) {
    if (SETTINGS.quickResumeSleepScreen != CrossPointSettings::QUICK_RESUME_SLEEP_SCREEN::QUICK_RESUME_AFTER_TIMEOUT) {
      SETTINGS.quickResumeSleepScreen = CrossPointSettings::QUICK_RESUME_SLEEP_SCREEN::QUICK_RESUME_AFTER_TIMEOUT;
      quickResumeTimeoutAutoEnabled = !preserveQuickResumeTimeoutOn;
    } else if (sleepScreenChanged && !preserveQuickResumeTimeoutOn) {
      quickResumeTimeoutAutoEnabled = true;
    }
    return;
  }

  if (sleepScreenChanged && quickResumeTimeoutAutoEnabled && !preserveQuickResumeTimeoutOn) {
    SETTINGS.quickResumeSleepScreen = CrossPointSettings::QUICK_RESUME_SLEEP_SCREEN::QUICK_RESUME_NEVER;
    quickResumeTimeoutAutoEnabled = false;
  }
}

#if FREEINK_CAP_TOUCH
void SettingsActivity::openButtonGestures(const ButtonGestureSettings& gestures) {
  // Activities must outlive this call and are owned by the activity stack.
  auto activity = makeUniqueNoThrow<HomeButtonSettingsActivity>(renderer, mappedInput, gestures);
  if (!activity) {
    LOG_ERR("SET", "OOM: Button gesture settings");
    return;
  }
  startActivityForResult(std::move(activity), [this](const ActivityResult&) { requestUpdate(); });
}
#endif

void SettingsActivity::openSleepTimeoutPicker() {
  startActivityForResult(
      std::make_unique<IntervalSelectionActivity>(
          renderer, mappedInput, "SleepTimeoutInterval", StrId::STR_TIME_TO_SLEEP, SETTINGS.sleepTimeoutMinutes,
          CrossPointSettings::MIN_SLEEP_TIMEOUT_MINUTES, CrossPointSettings::MAX_SLEEP_TIMEOUT_MINUTES, 1, 5,
          StrId::STR_SLEEP_TIMER_VALUE_FORMAT, false, StrId::STR_SLEEP_NEVER),
      [this](const ActivityResult& result) {
        if (!result.isCancelled) {
          SETTINGS.sleepTimeoutMinutes = static_cast<uint8_t>(std::get<IntervalResult>(result.data).value);
          SETTINGS.saveToFile();
        }
        requestUpdate();
      });
}

std::string SettingsActivity::settingValueText(const SettingInfo& setting) {
  if (setting.action == SettingAction::UiFont) {
    const char* name = sdFontSystem.activeUiFontName();
    return name[0] == '\0' ? tr(STR_DEFAULT_VALUE) : name;
  }
  if (setting.action == SettingAction::Network)
    return SETTINGS.useDeviceWifi ? tr(STR_SCOPE_DEVICE) : tr(STR_SCOPE_PROFILE);
  if (setting.action == SettingAction::OPDSBrowser)
    return SETTINGS.useDeviceOpds ? tr(STR_SCOPE_DEVICE) : tr(STR_SCOPE_PROFILE);
  if (setting.action == SettingAction::Plugins) return SETTINGS.pluginsEnabled ? tr(STR_ENABLED) : tr(STR_DISABLED);
#if CROSSPOINT_DESSEN_APPS
  if (setting.action == SettingAction::HomeApp) {
    const std::string p = SETTINGS.customHomeApp;
    if (p.empty()) return "Default";
    const size_t slash = p.find_last_of('/');  // ".../plugins/<name>/app.bin" -> <name>
    const size_t prev = slash == std::string::npos ? std::string::npos : p.find_last_of('/', slash - 1);
    return (slash != std::string::npos && prev != std::string::npos) ? p.substr(prev + 1, slash - prev - 1) : "Custom";
  }
#endif
  if (setting.type == SettingType::ENUM && setting.valuePtr != nullptr) {
    // Guard like the valueGetter branch below: a corrupt/migrated settings
    // byte must not index past the enum table.
    const uint8_t value = SETTINGS.*(setting.valuePtr);
    const auto enumLabels = setting.enumLabels();
    if (value >= enumLabels.size()) return "";
    return I18N.get(enumLabels[value]);
  }
  if (setting.type == SettingType::ENUM && setting.valueGetter) {
    const uint8_t value = setting.valueGetter();
    if (!setting.enumStringValues.empty() && value < setting.enumStringValues.size()) {
      return setting.enumStringValues[value];
    }
    const auto enumLabels = setting.enumLabels();
    if (value < enumLabels.size()) {
      return I18N.get(enumLabels[value]);
    }
    return "";
  }
  if (setting.type == SettingType::VALUE && setting.valuePtr != nullptr) {
    if (setting.nameId == StrId::STR_TIME_TO_SLEEP) {
      if (SETTINGS.sleepTimeoutMinutes >= CrossPointSettings::SLEEP_TIMEOUT_NEVER_MINUTES) {
        return tr(STR_SLEEP_NEVER);
      }
      char valueBuffer[32];
      snprintf(valueBuffer, sizeof(valueBuffer), tr(STR_SLEEP_TIMER_VALUE_FORMAT),
               static_cast<unsigned int>(SETTINGS.*(setting.valuePtr)));
      return valueBuffer;
    }
    return std::to_string(SETTINGS.*(setting.valuePtr));
  }
  return "";
}

void SettingsActivity::buildScreen(UiScreen& screen) {
  screen.setContentMarginFromScreen(fullWidthContentMargin());

  // rowItems_ (label/actionValue) was built by rebuildRowItems(); only the
  // live value text needs refreshing here, by assigning into the existing
  // rowValues_ strings (no vector growth).
  for (size_t i = 0; i < settings.size(); i++) {
    const auto& setting = settings[i];
    if (setting.action == SettingAction::Profiles) {
      rowItems_[i].value = ReaderProfile::name();
      continue;
    }
    const auto labels = setting.enumLabels();
    const bool checkbox = setting.type == SettingType::TOGGLE ||
                          (setting.type == SettingType::ENUM && setting.enumStringValues.empty() &&
                           labels.size() == 2 && labels[0] == StrId::STR_STATE_OFF && labels[1] == StrId::STR_STATE_ON);
    if (checkbox && (setting.valuePtr || setting.valueGetter)) {
      const bool checked = setting.valuePtr ? SETTINGS.*(setting.valuePtr) != 0 : setting.valueGetter() != 0;
      rowValues_[i].clear();
      GUI.setCheckboxRow(rowItems_[i], checked);
    } else {
      rowValues_[i] = settingValueText(setting);
      rowItems_[i].value = rowValues_[i].empty() ? nullptr : rowValues_[i].c_str();
    }
  }

  fui::ListProps props = makeListProps();
  props.items = rowItems_.data();
  props.count = static_cast<uint16_t>(rowItems_.size());
  props.action = ACTION_ROW;
  props.valueInset = VALUE_INSET;  // air between the value and the row edge
  // Touch uses the standard list sizing, as in Bluetooth; buttons keep compact labels.
  // maxLines also marks smallText as explicit so the list does not replace it with bodyText.
  props.labelText = mappedInput.hasTouch() ? screen.theme().bodyText : screen.theme().smallText;
  props.labelText.maxLines = 2;
  syncListViewport(screen, props);
  screen.list(props);
}

void SettingsActivity::drawFooter() {
  const int selected = nav.selected;
  const bool picker =
      selected >= 0 && selected < static_cast<int>(settings.size()) &&
      (settings[selected].type == SettingType::ACTION || settings[selected].nameId == StrId::STR_TIME_TO_SLEEP);
  const auto labels =
      mappedInput.mapLabels(tr(STR_BACK), picker ? tr(STR_SELECT) : tr(STR_TOGGLE), tr(STR_DIR_UP), tr(STR_DIR_DOWN));
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
}
