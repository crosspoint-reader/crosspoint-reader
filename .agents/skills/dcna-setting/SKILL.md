---
name: dcna-setting
description: Adds a persistent DCNA setting (CrossPointSettings field, JSON key with migration from older saves, Settings list entry, I18n label, host test). Use for any new user option in a DCNA feature. Don't use for KOReader sync credentials or Wi-Fi stores.
---

# Add a DCNA setting

Settings live in `src/CrossPointSettings.{h,cpp}` (JSON file, `fromJson` / `toJson`) and are listed in `src/SettingsList.cpp` via `SettingInfo::Value/Enum/StaticEnum(..., "<jsonKey>", StrId::STR_CAT_...)`.

1. **Test first.** Put any conversion or clamping in a pure function in `src/dcna/` (e.g. `src/dcna/ReaderLayoutSettings.h`) with a gtest under `test/dcna_<topic>/`, registered in `test/CMakeLists.txt` like `test/progress_comparison/`. Cover: default value, clamping at both ends, migration from the old key or older saves. Run it and see it fail first.
2. Add the field inside `#if CUSTOM_DCNA_FEATURES` in `CrossPointSettings.h` with a default. JSON key: `dcna<Name>` (camelCase, prefix `dcna`), so it can never collide with an upstream key.
3. In `fromJson`: when the key is missing, derive the value from the old setting (migration), never from a hard-coded guess that changes the user's layout. Keep writing upstream keys so going back to upstream firmware does not break.
4. Add the `SettingsList` entry under `#if CUSTOM_DCNA_FEATURES`, in the right category, with the label key from skill `dcna-ui-string`. Settings that change layout keep `.withTextSettings()`.
5. If the setting changes text layout, make sure it reaches `ReaderRenderSpec` (cache rebuild). If it only draws, it must not.
6. Build both envs; the upstream env must not see the setting.
7. Verify on the device list (KIEM-TRA): value saved after reboot, old saves migrated.
