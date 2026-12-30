#include "CrossPointSettings.h"

#include <BlePageTurnerJson.h>
#include <BoardConfig.h>
#include <I18n.h>
#include <Logging.h>
#include <ObfuscationUtils.h>
#include <VectorFontSupport.h>

#include <algorithm>
#include <cstring>
#include <iterator>
#include <limits>
#include <string>

#include "DeviceSettings.h"
#include "I18nKeys.h"
#include "ReaderFontSizes.h"
#include "ReaderLineSpacing.h"
#include "ReaderProfile.h"
#include "SettingsList.h"
#include "fontIds.h"
#include "util/ParagraphIndentMigration.h"
#include "util/PluginLocations.h"

namespace {

// Stack buffer for "<key>_obf" key construction — avoids a std::string
// allocation per obfuscated setting on every save and load.
constexpr size_t OBF_KEY_BUF = 64;

// Null-terminated copy into a fixed-size settings field.
void copyToField(char* dest, const char* src, const size_t maxLen) {
  // ArduinoJson can link an unchanged member array during a live source switch.
  if (dest != src) strncpy(dest, src, maxLen - 1);
  dest[maxLen - 1] = '\0';
}

}  // namespace

const char* CrossPointSettings::getFilePath() { return ReaderProfile::paths().settings; }

void CrossPointSettings::validateFrontButtonMapping(CrossPointSettings& settings) {
  const uint8_t mapping[] = {settings.frontButtonBack, settings.frontButtonConfirm, settings.frontButtonLeft,
                             settings.frontButtonRight};
  // Without Left/Right keys the remap screen is hidden, so a mapping carried over
  // on the SD card from another device could not be undone on this one.
  bool valid = BoardConfig::hasHorizontalKeys();
  for (size_t i = 0; valid && i < 4; i++) {
    for (size_t j = i + 1; j < 4; j++) {
      if (mapping[i] == mapping[j]) {
        valid = false;
        break;
      }
    }
  }
  if (!valid) {
    settings.frontButtonBack = FRONT_HW_BACK;
    settings.frontButtonConfirm = FRONT_HW_CONFIRM;
    settings.frontButtonLeft = FRONT_HW_LEFT;
    settings.frontButtonRight = FRONT_HW_RIGHT;
  }
}

uint8_t CrossPointSettings::sleepTimeoutEnumToMinutes(const uint8_t legacyValue) {
  switch (legacyValue) {
    case SLEEP_1_MIN:
      return 1;
    case SLEEP_5_MIN:
      return 5;
    case SLEEP_15_MIN:
      return 15;
    case SLEEP_30_MIN:
      return 30;
    case SLEEP_10_MIN:
    default:
      return 10;
  }
}

void CrossPointSettings::toJson(JsonDocument& doc) const {
  const CrossPointSettings& s = *this;

  auto visit = [&](const SettingInfo& info) {
    if (!info.key) return;
    // Dynamic entries (KOReader etc.) are stored in their own files — skip.
    if (!info.valuePtr && !info.stringOffset) return;

    if (info.stringOffset) {
      const char* strPtr = (const char*)&s + info.stringOffset;
      if (info.obfuscated) {
        char obfKey[OBF_KEY_BUF];
        snprintf(obfKey, sizeof(obfKey), "%s_obf", info.key);
        doc[obfKey] = obfuscation::obfuscateToBase64(strPtr);
      } else {
        doc[info.key] = strPtr;
      }
    } else {
      doc[info.key] = s.*(info.valuePtr);
    }
  };
  forEachBaseSetting(visit);

  // Front button remap — managed by RemapFrontButtons sub-activity, not in SettingsList.
  doc["frontButtonBack"] = frontButtonBack;
  doc["frontButtonConfirm"] = frontButtonConfirm;
  doc["frontButtonLeft"] = frontButtonLeft;
  doc["frontButtonRight"] = frontButtonRight;
  // Font family and size — both use dynamic getter/setters in SettingsList (the
  // option lists depend on the SD font registry), so the generic loop skips them.
  doc["fontFamily"] = STORED_NOTOSANS;
  doc["fontSize"] = fontPointSize;
  doc["paragraphIndentSpaces"] = paragraphIndentSpaces;
  // SD card font family name — not in SettingsList, save manually
  if (sdFontFamilyName[0] != '\0') {
    doc["sdFontFamilyName"] = sdFontFamilyName;
  }
#if CROSSPOINT_DESSEN_APPS
  if (customHomeApp[0] != '\0') {
    doc["customHomeApp"] = customHomeApp;
  }
#endif
  if (uiFontFamilyName[0] != '\0') {
    doc["uiFontFamilyName"] = uiFontFamilyName;
  }
  // Dictionary folder name — uses dynamic getter/setter in SettingsList, save manually
  if (dictionaryName[0] != '\0') {
    doc["dictionaryName"] = dictionaryName;
  }
  // The displayed option list varies by board, so this setting uses a dynamic
  // display-index mapping and is skipped by the generic persistence loop.
  doc["longPressMenuFunction"] = longPressMenuFunction;
  doc["shortPwrBtn"] = shortPwrBtn;
  doc["doublePwrBtn"] = doublePwrBtn;

  // Language -- managed by LanguageSelectActivity, not in SettingsList.
  // Stored as ISO code string ("EN", "DE", ...) for stability across enum reorders.
  doc["language"] = (language < getLanguageCount()) ? LANGUAGE_CODES[language] : "EN";

  // A uint16_t mask, so it does not fit the uint8_t generic loop. Omitted while
  // unconfigured, so the default keeps following the UI language.
  if (keyboardLayouts != 0) {
    doc["keyboardLayouts"] = keyboardLayouts;
  }

#if FREEINK_CAP_TOUCH
  // Not in SettingsList: edited by TapZonesSettingsActivity. Omitted while default.
  if (!tap_zones::isDefault(tapZones.data())) {
    JsonArray zones = doc["tapZones"].to<JsonArray>();
    for (const uint8_t cell : tapZones) zones.add(cell);
  }
#endif

  doc["useDeviceWifi"] = useDeviceWifi;
  doc["useDeviceOpds"] = useDeviceOpds;
  doc["useDeviceReader"] = useDeviceReader;
  doc["useDeviceControls"] = useDeviceControls;
  bleturner::writeJson(ble, doc);
}

namespace {
constexpr SettingsGroup GROUPS[] = {SettingsGroup::Reader, SettingsGroup::Controls};

const char* sourceKey(SettingsGroup group) {
  return group == SettingsGroup::Reader ? "useDeviceReader" : "useDeviceControls";
}

const char* groupKey(SettingsGroup group) { return group == SettingsGroup::Reader ? "reader" : "controls"; }

bool validGroup(SettingsGroup group, JsonObjectConst values) {
  // Both are written even when using the built-in font or default button mapping.
  return values[group == SettingsGroup::Reader ? "fontSize" : "frontButtonConfirm"].is<uint8_t>();
}

// Publish missing groups before saving the profile. A retry reuses any groups already written.
bool startWithDeviceGroups(const char* path, JsonDocument& profile, JsonDocument& device, bool deviceChanged = false) {
  if (profile.overflowed() || !device["language"].is<const char*>()) return false;
  for (auto group : GROUPS) {
    const char* key = groupKey(group);
    if (device[key].isUnbound() &&
        !copySettingsGroup(group, device[key].to<JsonObject>(), profile.as<JsonObjectConst>(), deviceChanged))
      return false;
    if (!validGroup(group, device[key].as<JsonObjectConst>())) return false;
    profile[sourceKey(group)] = true;
  }
  if (profile.overflowed() || device.overflowed()) return false;
  if (deviceChanged && !CrossPointSettings::writeDocToFile(device_settings::PATH, device)) return false;
  device_settings::removeShared(profile);
  return CrossPointSettings::writeDocToFile(path, profile);
}

bool loadGroups(JsonDocument& profile, const JsonDocument& device) {
  for (auto group : GROUPS) {
    const JsonVariantConst choice = profile[sourceKey(group)];
    if (choice.isUnbound()) continue;  // Profiles from before the selector are personal.
    if (!choice.is<bool>()) return false;
    if (!choice.as<bool>()) continue;
    // Older firmware may have rewritten the device file without these groups.
    if (device[groupKey(group)].isUnbound()) {
      profile[sourceKey(group)] = false;
      continue;
    }
    const auto shared = device[groupKey(group)].as<JsonObjectConst>();
    bool changed = false;
    if (!validGroup(group, shared) || !copySettingsGroup(group, profile.as<JsonObject>(), shared, changed))
      return false;
  }
  return !profile.overflowed();
}
}  // namespace

bool CrossPointSettings::loadAtBoot() {
  // Boot runs before any other task can save settings.
  JsonDocument profile;
  bool initialize = false;
  bool startOnDevice = false;
  if (hasSavedFile(getFilePath())) {
    if (!readDocFromFile(getFilePath(), profile)) return false;
    startOnDevice = profile[device_settings::INITIALIZE_GROUPS] | false;
    profile.remove(device_settings::INITIALIZE_GROUPS);
    // Without legacy settings the migration seeds only the two network choices.
    // Use this board's defaults instead of applying old gesture and plugin migrations.
    initialize = profile.size() == 2 && profile["useDeviceWifi"] == true && profile["useDeviceOpds"] == true;
    if (initialize) {
      useDeviceWifi = true;
      useDeviceOpds = true;
      toJson(profile);
    }
  } else {
    // A reset profile starts with private network lists.
    if (!confirmMissing(getFilePath())) return false;
    toJson(profile);
  }
  {
    JsonDocument device;
    bool changed;
    if (!readDocFromFile(device_settings::PATH, device) || !device_settings::merge(profile, device, changed))
      return false;
    if (startOnDevice) {
      // Normalize legacy gestures, fonts and button mappings before sharing them.
      if (!fromJson(profile.as<JsonVariantConst>())) return false;
      profile.clear();
      toJson(profile);
      // Conversions can also produce shared keys such as sleepTimeoutMinutes.
      if (!device_settings::merge(device, profile, changed) ||
          !startWithDeviceGroups(getFilePath(), profile, device, changed) ||
          !device_settings::merge(profile, device, changed))
        return false;
      initialize = false;
    }
    if (!loadGroups(profile, device)) return false;
  }
  resaveRequested = false;
  if (!fromJson(profile.as<JsonVariantConst>())) return false;
  if (initialize || resaveRequested) {
    resaveRequested = false;
    profile.clear();
    return saveToFile();
  }
  return true;
}

bool CrossPointSettings::saveToFile() const {
  std::lock_guard<std::mutex> lock(storeMutex);
  return saveUnlocked();
}

bool CrossPointSettings::saveUnlocked() const {
  JsonDocument profile;
  toJson(profile);
  if (profile.overflowed()) return false;
  {
    JsonDocument device;
    bool changed;
    if (!readDocFromFile(device_settings::PATH, device) || !device["language"].is<const char*>() ||
        !device_settings::merge(device, profile, changed))
      return false;
    for (auto group : GROUPS) {
      if (!profile[sourceKey(group)].as<bool>()) continue;
      auto shared = device[groupKey(group)].as<JsonObject>();
      if (!validGroup(group, shared) || !copySettingsGroup(group, shared, profile.as<JsonObjectConst>(), changed))
        return false;
    }
    // Publish device changes first. Never publish a profile source switch after a device save failure.
    if (changed && !writeDocToFile(device_settings::PATH, device)) return false;
  }
  if (useDeviceReader || useDeviceControls) {
    // Restore dormant personal values before publishing the profile. Reuse the
    // device document's memory budget instead of keeping a second settings cache.
    JsonDocument personal;
    if (!readDocFromFile(getFilePath(), personal)) return false;
    for (auto group : GROUPS) {
      if (!profile[sourceKey(group)].as<bool>()) continue;
      bool changed = false;
      const auto saved = personal.as<JsonObjectConst>();
      if (!validGroup(group, saved) || !copySettingsGroup(group, profile.as<JsonObject>(), saved, changed))
        return false;
    }
  }
  device_settings::removeShared(profile);
  return writeDocToFile(getFilePath(), profile);
}

bool CrossPointSettings::setGroupSource(SettingsGroup group, bool useDevice) {
  std::lock_guard<std::mutex> lock(storeMutex);
  if ((group == SettingsGroup::Reader ? useDeviceReader : useDeviceControls) == useDevice) return true;
  if (!saveUnlocked()) return false;

  JsonDocument next;
  toJson(next);
  if (next.overflowed()) return false;
  JsonDocument stored;
  bool changed = false;
  if (useDevice) {
    if (!readDocFromFile(device_settings::PATH, stored)) return false;
    const char* key = groupKey(group);
    if (stored[key].isUnbound()) {
      // The first reader to opt in seeds this group, independently of the other group.
      if (!copySettingsGroup(group, stored[key].to<JsonObject>(), next.as<JsonObjectConst>(), changed) ||
          !writeDocToFile(device_settings::PATH, stored))
        return false;
    } else {
      const auto shared = stored[key].as<JsonObjectConst>();
      if (!validGroup(group, shared) || !copySettingsGroup(group, next.as<JsonObject>(), shared, changed)) return false;
    }
    stored.clear();
  }

  if (!readDocFromFile(getFilePath(), stored)) return false;
  if (!useDevice && (!validGroup(group, stored.as<JsonObjectConst>()) ||
                     !copySettingsGroup(group, next.as<JsonObject>(), stored.as<JsonObjectConst>(), changed)))
    return false;
  next[sourceKey(group)] = useDevice;
  stored[sourceKey(group)] = useDevice;
  if (next.overflowed() || !writeDocToFile(getFilePath(), stored)) return false;
  return fromJson(next.as<JsonVariantConst>());
}

bool CrossPointSettings::saveForNewProfile(const char* path) const {
  std::lock_guard<std::mutex> lock(storeMutex);
  JsonDocument settings;
  toJson(settings);
  // Plugin accounts and their outboxes live outside the profile.
  settings["pluginsEnabled"] = 0;
  settings["useDeviceWifi"] = true;
  settings["useDeviceOpds"] = true;
  JsonDocument device;
  return readDocFromFile(device_settings::PATH, device) && startWithDeviceGroups(path, settings, device);
}

bool CrossPointSettings::fromJson(JsonVariantConst doc) {
  if (!doc["useDeviceWifi"].is<bool>() || !doc["useDeviceOpds"].is<bool>()) {
    return false;
  }
  CrossPointSettings& s = *this;
  bool needsResave = false;

  auto clamp = [](uint8_t val, uint8_t maxVal, uint8_t def) -> uint8_t { return val < maxVal ? val : def; };

  auto visit = [&](const SettingInfo& info) {
    if (!info.key) return;
    // Dynamic entries (KOReader etc.) are stored in their own files — skip.
    if (!info.valuePtr && !info.stringOffset) return;

    if (info.stringOffset) {
      // destPtr starts out holding the struct-initializer default; it stays that
      // way unless the document actually carries a value for this key.
      char* destPtr = (char*)&s + info.stringOffset;
      if (info.stringMaxLen == 0) {
        LOG_ERR("CPS", "Misconfigured SettingInfo: stringMaxLen is 0 for key '%s'", info.key);
        destPtr[0] = '\0';
        needsResave = true;
        return;
      }

      bool loaded = false;
      if (info.obfuscated) {
        char obfKey[OBF_KEY_BUF];
        snprintf(obfKey, sizeof(obfKey), "%s_obf", info.key);
        bool ok = false;
        bool tooLong = false;
        const std::string decoded =
            obfuscation::deobfuscateFromBase64(doc[obfKey] | "", info.stringMaxLen - 1, &ok, &tooLong);
        if (tooLong) {
          LOG_ERR("CPS", "Oversized obfuscated value for key '%s'", info.key);
          needsResave = true;
        }
        if (ok && !decoded.empty()) {
          copyToField(destPtr, decoded.c_str(), info.stringMaxLen);
          loaded = true;
        }
      }
      if (!loaded) {
        // Read as const char*, never `| std::string(...)`: ArduinoJson's
        // std::string converter drags a per-TU copy of the serializer into
        // flash. See the note in PersistableStore.h.
        const char* raw = doc[info.key].is<const char*>() ? doc[info.key].as<const char*>() : nullptr;
        if (raw) {
          // Obfuscated field recovered from a legacy plaintext value -> resave.
          if (info.obfuscated && strcmp(raw, destPtr) != 0) needsResave = true;
          copyToField(destPtr, raw, info.stringMaxLen);
        }
      }
    } else {
      const uint8_t fieldDefault = s.*(info.valuePtr);  // struct-initializer default, read before we overwrite it
      uint8_t v = doc[info.key] | fieldDefault;
      if (info.type == SettingType::ENUM) {
        v = clamp(v, (uint8_t)info.enumLabels().size(), fieldDefault);
      } else if (info.type == SettingType::TOGGLE) {
        v = clamp(v, (uint8_t)2, fieldDefault);
      } else if (info.type == SettingType::VALUE) {
        if (v < info.valueRange.min)
          v = info.valueRange.min;
        else if (v > info.valueRange.max)
          v = info.valueRange.max;
      }
      s.*(info.valuePtr) = v;
    }
  };
  forEachBaseSetting(visit);

  // Keep landscape swapping opt-in when loading older settings.
  if (doc["sideButtonFollowOrientation"].isNull()) {
    sideButtonFollowOrientation = 0;
    needsResave = true;
  }

  useDeviceWifi = doc["useDeviceWifi"].as<bool>();
  useDeviceOpds = doc["useDeviceOpds"].as<bool>();
  useDeviceReader = doc["useDeviceReader"] | false;
  useDeviceControls = doc["useDeviceControls"] | false;

  // Plugin System did not exist in older settings files. Preserve the behavior
  // of users who already have SD plugins installed, while keeping the new
  // default disabled on clean installs.
  if (doc["pluginsEnabled"].isNull() && ReaderProfile::active() == 0) {
    pluginsEnabled = PluginLocations::anyPluginInstalledOnDisk() ? 1 : 0;
    needsResave = true;
  }

  const auto indentSpaces = doc["paragraphIndentSpaces"];
  const bool hasSavedWidth = indentSpaces.is<int>();
  const int savedWidth = hasSavedWidth ? indentSpaces.as<int>() : 0;
  paragraphIndentSpaces = migrateParagraphIndentSpaces(hasSavedWidth, savedWidth, extraParagraphSpacing != 0);
  if (!hasSavedWidth || (savedWidth != PARAGRAPH_INDENT_BOOK_STYLE && (savedWidth < 0 || savedWidth > 5))) {
    needsResave = true;
  }

  // Saves before the tap-zone grid kept page turns in "pageTurnGesture" /
  // "previousPageGesture": 0 tap + swipe, 1 tap, 2 swipe, 3 inverted tap, 4
  // off. Even older files stored one combined touch mode under
  // "touchReaderControls": 0=off, 1=tap, 2=swipe, 3=inverted tap (the generic
  // loop above already folded out-of-range toggle values back to On).
  // Swipes carry over as toggles and taps become a tap-zone grid.
  [[maybe_unused]] bool migratedTapGrid = false;
  [[maybe_unused]] tap_zones::Grid legacyTapGrid = tap_zones::DEFAULTS;
  if (doc["nextPageSwipe"].isNull() && doc["prevPageSwipe"].isNull()) {
    constexpr uint8_t LEGACY_TAP_AND_SWIPE = 0;
    constexpr uint8_t LEGACY_TAP_ONLY = 1;
    constexpr uint8_t LEGACY_SWIPE_ONLY = 2;
    constexpr uint8_t LEGACY_INVERTED_TAP = 3;
    uint8_t nextGesture = LEGACY_SWIPE_ONLY;
    uint8_t prevGesture = LEGACY_SWIPE_ONLY;
    bool found = false;
    const auto readGesture = [&](const char* key, uint8_t& gesture) {
      if (!doc[key].is<uint8_t>()) return;
      gesture = doc[key].as<uint8_t>();
      found = true;
    };
    readGesture("pageTurnGesture", nextGesture);
    readGesture("previousPageGesture", prevGesture);
    if (!found && doc["touchReaderControls"].is<uint8_t>()) {
      const uint8_t mode = doc["touchReaderControls"].as<uint8_t>();
      if (mode >= 1 && mode <= 3) {
        touchReaderControls = TOUCH_READER_ON;
        nextGesture = prevGesture = mode == 2 ? LEGACY_SWIPE_ONLY : mode == 3 ? LEGACY_INVERTED_TAP : LEGACY_TAP_ONLY;
        found = true;
      }
    }
    if (found) {
      const auto takesTaps = [](const uint8_t gesture) {
        return gesture == LEGACY_TAP_AND_SWIPE || gesture == LEGACY_TAP_ONLY || gesture == LEGACY_INVERTED_TAP;
      };
      const auto takesSwipes = [](const uint8_t gesture) {
        return gesture == LEGACY_TAP_AND_SWIPE || gesture == LEGACY_SWIPE_ONLY;
      };
      nextPageSwipe = takesSwipes(nextGesture);
      prevPageSwipe = takesSwipes(prevGesture);
      tap_zones::fromLegacyTaps(legacyTapGrid.data(), takesTaps(nextGesture), takesTaps(prevGesture),
                                nextGesture == LEGACY_INVERTED_TAP || prevGesture == LEGACY_INVERTED_TAP);
      migratedTapGrid = true;
      needsResave = true;
    }
  }
  // "tapForReaderMenu" was 0 off, 1 center tap, 2 bottom-edge swipe up. The
  // tap is now a grid cell, so only Swipe Up carries over; Off is dropped.
  if (doc["menuSwipeUp"].isNull() && doc["tapForReaderMenu"].is<uint8_t>()) {
    menuSwipeUp = doc["tapForReaderMenu"].as<uint8_t>() == 2;
    needsResave = true;
  }

  if (doc["sleepTimeoutMinutes"].isNull() && !doc["sleepTimeout"].isNull()) {
    const uint8_t legacyValue =
        clamp(doc["sleepTimeout"] | (uint8_t)SLEEP_10_MIN, SLEEP_TIMEOUT_COUNT, (uint8_t)SLEEP_10_MIN);
    sleepTimeoutMinutes = sleepTimeoutEnumToMinutes(legacyValue);
    needsResave = true;
  }
  // "lineSpacing" saves predate the 1.0 option: Tight/Normal/Wide/Extra Wide (0..3) become 1.1..1.45.
  if (doc["lineHeight"].isNull() && doc["lineSpacing"].is<uint8_t>()) {
    const int legacyValue = doc["lineSpacing"].as<uint8_t>();
    lineSpacing = legacyValue + 1 < LINE_COMPRESSION_COUNT ? static_cast<uint8_t>(legacyValue + 1) : LINE_SPACING_120;
    needsResave = true;
  }
  // Front button remap — managed by RemapFrontButtons sub-activity, not in SettingsList.
  frontButtonBack = clamp(doc["frontButtonBack"] | (uint8_t)FRONT_HW_BACK, FRONT_BUTTON_HARDWARE_COUNT, FRONT_HW_BACK);
  frontButtonConfirm =
      clamp(doc["frontButtonConfirm"] | (uint8_t)FRONT_HW_CONFIRM, FRONT_BUTTON_HARDWARE_COUNT, FRONT_HW_CONFIRM);
  frontButtonLeft = clamp(doc["frontButtonLeft"] | (uint8_t)FRONT_HW_LEFT, FRONT_BUTTON_HARDWARE_COUNT, FRONT_HW_LEFT);
  frontButtonRight =
      clamp(doc["frontButtonRight"] | (uint8_t)FRONT_HW_RIGHT, FRONT_BUTTON_HARDWARE_COUNT, FRONT_HW_RIGHT);
  validateFrontButtonMapping(s);

  // Reader font size — an actual point size since 1.5. Files written by 1.4 and
  // earlier hold the old SMALL/MEDIUM/LARGE/EXTRA_LARGE slot in 0..3; no font is
  // renderable at those sizes, so the range is unambiguous and folds to the
  // point sizes those slots used to mean. Drop this once 1.4 upgrades are done.
  uint8_t storedFontSize = doc["fontSize"] | DEFAULT_FONT_POINT_SIZE;
  if (storedFontSize <= LEGACY_FONT_SIZE_MAX) {
    storedFontSize = 12 + storedFontSize * 2;  // 0,1,2,3 -> 12,14,16,18
    needsResave = true;
  }
  fontPointSize = storedFontSize;

  // Font family — uses dynamic getter/setter in SettingsList so the generic loop skips it.
  const uint8_t storedFontFamily = doc["fontFamily"] | STORED_NOTOSANS;
  fontFamily = NOTOSANS;
  // These controls use board-specific display-index mappings and are skipped by
  // the generic settings loop. Persisted action IDs remain stable across boards.
  longPressMenuFunction = clamp(doc["longPressMenuFunction"] | (uint8_t)LP_MENU_DISABLED,
                                (uint8_t)LONG_PRESS_MENU_FUNCTION_COUNT, (uint8_t)LP_MENU_DISABLED);
  shortPwrBtn = clamp(doc["shortPwrBtn"] | (uint8_t)IGNORE, (uint8_t)SHORT_PWRBTN_COUNT, (uint8_t)IGNORE);
  const uint8_t legacyDoublePwrBtn = doc["doubleClickPwrLight"].isNull()         ? defaultDoublePwrBtn()
                                     : (doc["doubleClickPwrLight"] | (uint8_t)1) ? (uint8_t)PWR_FRONTLIGHT
                                                                                 : (uint8_t)IGNORE;
  doublePwrBtn = clamp(doc["doublePwrBtn"] | legacyDoublePwrBtn, (uint8_t)SHORT_PWRBTN_COUNT, defaultDoublePwrBtn());
  if (BoardConfig::hasHomeKey() && doc["homeButtonLongPressAction"].isNull() &&
      !doc["longPressMenuFunction"].isNull()) {
    static constexpr HomeButtonAction LEGACY[] = {HomeButtonAction::Sync,       HomeButtonAction::Ignore,
                                                  HomeButtonAction::Bookmark,   HomeButtonAction::Dictionary,
                                                  HomeButtonAction::ReaderMenu, HomeButtonAction::CreateClipping};
    if (s.longPressMenuFunction < sizeof(LEGACY) / sizeof(LEGACY[0])) {
      s.homeButtonLongPressAction = static_cast<uint8_t>(LEGACY[s.longPressMenuFunction]);
      needsResave = true;
    }
  }

  // SD card font family name — not in SettingsList, load manually
  copyToField(sdFontFamilyName, doc["sdFontFamilyName"] | "", sizeof(sdFontFamilyName));
#if CROSSPOINT_DESSEN_APPS
  copyToField(customHomeApp, doc["customHomeApp"] | "", sizeof(customHomeApp));
#endif
  copyToField(uiFontFamilyName, doc["uiFontFamilyName"] | "", sizeof(uiFontFamilyName));
  if (sdFontFamilyName[0] == '\0') {
    switch (storedFontFamily) {
      case LEGACY_NOTOSERIF:
        copyToField(sdFontFamilyName, "NotoSerif", sizeof(sdFontFamilyName));
        break;
      case LEGACY_OPENDYSLEXIC:
        copyToField(sdFontFamilyName, "OpenDyslexic", sizeof(sdFontFamilyName));
        break;
    }
  }
  if (storedFontFamily != STORED_NOTOSANS) needsResave = true;
  // Dictionary folder name — uses dynamic getter/setter in SettingsList, load manually
  copyToField(dictionaryName, doc["dictionaryName"] | "", sizeof(dictionaryName));
  // Language -- stored as code string for stability across enum reorders.
  if (doc["language"].is<const char*>()) {
    language = static_cast<uint8_t>(I18n::languageFromCode(doc["language"].as<const char*>()));
  }

  // Absent means unconfigured, which is the default.
  if (doc["keyboardLayouts"].is<uint16_t>()) {
    keyboardLayouts = doc["keyboardLayouts"].as<uint16_t>();
  }

#if FREEINK_CAP_TOUCH
  tap_zones::reset(tapZones.data());
  if (doc["tapZones"].is<JsonArrayConst>()) {
    const JsonArrayConst zones = doc["tapZones"].as<JsonArrayConst>();
    uint8_t loaded[tap_zones::CELL_COUNT];
    bool ok = zones.size() == tap_zones::CELL_COUNT;
    for (int i = 0; ok && i < tap_zones::CELL_COUNT; i++) {
      const JsonVariantConst cell = zones[i];
      ok = cell.is<uint8_t>();
      if (ok) loaded[i] = cell.as<uint8_t>();
    }
    if (ok && tap_zones::isValid(loaded)) {
      std::copy(loaded, loaded + tap_zones::CELL_COUNT, tapZones.begin());
    } else {
      needsResave = true;
    }
  }
  if (migratedTapGrid && tap_zones::isDefault(tapZones.data())) tapZones = legacyTapGrid;
#endif

  if (!bleturner::readJson(ble, doc)) {
    needsResave = true;
  }

  if (needsResave) {
    LOG_DBG("CPS", "Resaving settings to update format");
    requestResave();
  }

  LOG_DBG("CPS", "Settings loaded from file");

  return true;
}

CrossPointSettings::StatusBarSpec CrossPointSettings::statusBarSpec() const {
  StatusBarSpec spec;
  spec.showChapterPageCount = statusBarChapterPageCount != 0;
  spec.showBookProgressPercent = statusBarBookProgressPercentage != 0;
  spec.titleMode = statusBarTitle;
  spec.showBattery = statusBarBattery != 0;
  spec.showBatteryPercent = hideBatteryPercentage == HIDE_NEVER;
  spec.clockMode = statusBarClock;
  spec.clock12h = clockFormat == 1;
  spec.progressBarMode = statusBarProgressBar;
  spec.progressBarHeightPx =
      statusBarProgressBar != HIDE_PROGRESS ? static_cast<uint8_t>((statusBarProgressBarThickness + 1) * 2) : 0;
  spec.xtcMode = xtcStatusBarMode;
  return spec;
}

ReaderRenderSpec CrossPointSettings::readerRenderSpec(const uint16_t viewportWidth,
                                                      const uint16_t viewportHeight) const {
  ReaderRenderSpec spec;
  spec.fontId = getReaderFontId();
  spec.lineCompression = getReaderLineCompression();
  spec.characterSpacing = getCharacterSpacing();
  spec.wordSpacingPercent = wordSpacing;
  spec.extraParagraphSpacing = extraParagraphSpacing != 0;
  spec.paragraphIndentSpaces = paragraphIndentSpaces;
  spec.paragraphAlignment = paragraphAlignment;
  spec.viewportWidth = viewportWidth;
  spec.viewportHeight = viewportHeight;
  spec.hyphenationEnabled = hyphenationEnabled != 0;
  spec.embeddedStyle = embeddedStyle != 0;
  // Same layout as Display, so switching between them keeps the section cache.
  spec.imageRendering = imageRendering == IMAGES_DISPLAY_BW ? static_cast<uint8_t>(IMAGES_DISPLAY) : imageRendering;
  spec.focusReadingEnabled = focusReadingEnabled != 0;
#if CROSSPOINT_VECTOR_FONTS
  if (spec.embeddedStyle && publisherFonts <= static_cast<uint8_t>(PublisherFonts::All)) {
    spec.publisherFonts = static_cast<PublisherFonts>(publisherFonts);
  }
#endif
  return spec;
}

float CrossPointSettings::getReaderLineCompression() const {
  return LINE_SPACING_MULTIPLIERS[lineSpacing < LINE_COMPRESSION_COUNT ? lineSpacing : LINE_SPACING_120];
}

unsigned long CrossPointSettings::getSleepTimeoutMs() const {
  if (sleepTimeoutMinutes >= SLEEP_TIMEOUT_NEVER_MINUTES) return 0UL;
  const uint8_t minutes =
      std::clamp(sleepTimeoutMinutes, MIN_SLEEP_TIMEOUT_MINUTES, static_cast<uint8_t>(SLEEP_TIMEOUT_NEVER_MINUTES - 1));
  return static_cast<unsigned long>(minutes) * 60UL * 1000UL;
}

int CrossPointSettings::getRefreshFrequency() const {
  switch (refreshFrequency) {
    case REFRESH_1:
      return 1;
    case REFRESH_5:
      return 5;
    case REFRESH_10:
      return 10;
    case REFRESH_15:
    default:
      return 15;
    case REFRESH_30:
      return 30;
    case REFRESH_NEVER:
      // Effectively disables the periodic full refresh; the page counter
      // counts down from here and never reaches the threshold in practice.
      return std::numeric_limits<int>::max();
  }
}

void CrossPointSettings::clearSdFontFamily() {
  sdFontFamilyName[0] = '\0';
  fontPointSize =
      snapToNearestPointSize(BUILTIN_READER_POINT_SIZES, std::size(BUILTIN_READER_POINT_SIZES), fontPointSize);
  saveToFile();
}

int CrossPointSettings::getReaderFontId() const { return getReaderFontId(fontPointSize); }

int CrossPointSettings::getReaderFontId(const uint8_t pointSize) const {
  // Check SD card font first
  if (sdFontFamilyName[0] != '\0' && sdFontIdResolver) {
    int id = sdFontIdResolver(sdFontResolverCtx, sdFontFamilyName, pointSize);
    if (id != 0) return id;
    // Fall through to built-in if SD font not found
  }

  // A built-in family only exists at BUILTIN_READER_POINT_SIZES, so a size
  // carried over from an SD family may not be one of them. ensureLoaded()
  // normally persists the snap; snap again here (without allocating — this runs
  // in the page render loop) so rendering is correct even before it has run.
  const uint8_t pt =
      snapToNearestPointSize(BUILTIN_READER_POINT_SIZES, std::size(BUILTIN_READER_POINT_SIZES), pointSize);
  switch (pt) {
    case 12:
      return NOTOSANS_12_FONT_ID;
    case 16:
      return NOTOSANS_16_FONT_ID;
    case 18:
      return NOTOSANS_18_FONT_ID;
    case 14:
    default:
      return NOTOSANS_14_FONT_ID;
  }
}
