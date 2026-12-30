#pragma once

#include <ArduinoJson.h>

namespace device_settings {
constexpr char PATH[] = "/.crosspoint/settings.json";
// Only the first profile created by the legacy settings split carries this until boot.
constexpr char INITIALIZE_GROUPS[] = "initializeDeviceGroups";

// These settings are shared even when the first profile is inactive.
inline constexpr const char* KEYS[] = {"language",
                                       "keyboardLayouts",
                                       "showHiddenFiles",
                                       "showFileExtensions",
                                       "clockUtcOffsetQ",
                                       "clockFormat",
                                       "clockTimezone",
                                       "clockDst",
                                       "clockShowHeader",
                                       "clockHasBeenSynced",
                                       "sleepScreen",
                                       "sleepScreenCoverMode",
                                       "sleepScreenCoverFilter",
                                       "quickResumeSleepScreen",
                                       "hideBatteryPercentage",
                                       "refreshFrequency",
                                       "uiTheme",
                                       "uiFontFamilyName",
#if CROSSPOINT_DESSEN_APPS
                                       "customHomeApp",
#endif
                                       "fadingFix",
                                       "frontlightRestoreOnWake",
                                       "frontlightBrightness",
                                       "frontlightWarmth",
                                       "frontlightOn",
                                       "screenInverted",
                                       "sleepTimeoutMinutes",
                                       "libraryUseMetadata",
                                       "libraryRecentOpenedOnly",
                                       "removeReadBooksFromRecents",
                                       "moveFinishedToReadFolder"};

inline void removeShared(JsonDocument& profile) {
  for (const char* key : KEYS) profile.remove(key);
}

inline bool merge(JsonDocument& target, JsonVariantConst source, bool& changed) {
  changed = false;
  if (!target.is<JsonObject>() || !source["language"].is<const char*>()) return false;
  for (const char* key : KEYS) {
    const JsonVariantConst value = source[key];
    if (target[key] == value) continue;
    if (value.isNull()) {
      target.remove(key);
    } else if (!target[key].set(value)) {
      return false;
    }
    changed = true;
  }
  return !target.overflowed();
}
}  // namespace device_settings
