---
trigger: glob
globs: "src/activities/**, src/components/**, src/dcna/**, lib/Epub/Epub/blocks/TextBlock.cpp, lib/Epub/Epub/LineGuide.*"
description: "How DCNA screens on the e-ink device must look and behave so they match CrossPoint's own UI."
---

# DCNA device UI rules (e-ink, Metalio E-Ink4-Plus)

New DCNA screens must look like they were always part of CrossPoint. Before writing UI code, read `.agents/rules/ui-activities.md` (sections "Shared UI and input", "Input frames and ownership", "Activity Lifecycle", "FreeRTOS Task Guidelines") and `docs/contributing/touch-and-ui.md`.

## Building blocks (do not invent new ones)
- Lists: `UiListActivity` (or `UiTabListActivity`), selection via `fui::ListNav`, rows via `fui::ListProps::rowProvider` with bounded storage reused between repaints.
- Custom layouts: `UiAppHost`. Popups: `OptionPopup`, `UiSliderDialog`. Theme values: `UITheme` / `UIThemeTokens.h`. No hard-coded fonts, sizes or colours.
- Buttons: `MappedInputManager::Button` only (never raw `HalGPIO::BTN_*`). Navigation press/hold through `ButtonNavigator`. Global Home/Back gestures and header Back taps use the shared routing.
- Gray: `fui::Paint::dither(fui::Color::LightGray)` / `fillRectDither(..., Color::LightGray)` as the existing code does.

## Look and behaviour
- Header with the screen title (I18n), content, and the button hint row at the bottom, like other settings/list screens.
- One screen = one job. At most 8 rows on the Lights screen; settings rows use the existing settings list style (label left, value right).
- State words: reuse `STR_STATE_ON` / `STR_STATE_OFF`; loading `...`; error marker `!` plus one short line explaining what to do.
- Partial refresh for small changes (a row value); full refresh only when the layout changes. No animation.
- Works in every orientation the reader supports (see "Orientation-Aware Logic").
- Touch and buttons both work for every action; Back always leaves the screen.
- Network work never runs on the render path; drawing only under the render lock.

## Reading page (line guide, margins)
- Never change layout cache keys (`ReaderRenderSpec`) for drawing-only features.
- Compare against the owner's reference photo described in `docs/dcna/antigravity/phase-1-trang-doc/GHI-CHU-KY-THUAT.md`.
