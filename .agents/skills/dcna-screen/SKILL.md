---
name: dcna-screen
description: Creates a new DCNA screen (activity) on the device that looks and behaves like CrossPoint's own screens — shared list/host components, buttons and touch, partial refresh, background network work, entry points. Use for the Lights screen and any other new DCNA screen. Don't use for small changes inside an existing upstream screen.
---

# New DCNA screen

1. Read `.agents/rules/dcna-device-ui.md`, `.agents/rules/ui-activities.md` and `docs/contributing/touch-and-ui.md`.
2. Pick the closest existing screen as the model and say which in the plan:
   - plain list with values → a `UiListActivity` user (e.g. settings lists, `src/activities/plugins/PluginCatalogActivity.cpp` picker);
   - simple info/QR screen → `src/activities/reader/QrDisplayActivity.cpp`;
   - custom layout → a `UiAppHost` user.
3. Before code, draw the screen as a text mock-up in the plan (header, rows, hint line, error line) and list its states (loading / ready / busy / error / offline) with what is shown in each. Get the owner's OK.
4. Put the screen in `src/activities/<area>/`, all logic that can be tested (state transitions, parsing, decisions) in `src/dcna/` with gtests written first.
5. Input: `MappedInputManager::Button`, `ButtonNavigator` for press/hold; Back always exits; every action also works by touch.
6. Network or slow work runs outside the render path (worker task per `.agents/rules/ui-activities.md#freertos-task-guidelines`: justified stack size, clean stop in `onExit`, no drawing from the task). Turn Wi-Fi off when leaving.
7. Text only via skill `dcna-ui-string`. Values like On/Off reuse `STR_STATE_ON/OFF`.
8. Entry points (Home item, button action) are short hooks in upstream files inside `#if CUSTOM_DCNA_FEATURES`; new enum values go at the end, before `Count`.
9. Write the device test script for the owner (skill `dcna-report`, section "Bạn tự kiểm tra"): open, use every action, error cases, leave and come back to the same reading page.
