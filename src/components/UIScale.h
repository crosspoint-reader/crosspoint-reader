#pragma once
#include "components/UITheme.h"
#include "fontIds.h"

// FreeInkUI font slots. Row heights, header height, and touch sizes are not
// chosen here: FreeInkApp derives all metric tokens from the body font's line
// height (themeTokensForLineHeight). One fixed tier for every board — the
// user-facing UI-scale setting was removed.
struct UIScaleSpec {
  int smallFontId;
  int bodyFontId;
  int titleFontId;
};

inline UIScaleSpec uiScaleSpec() {
  UIScaleSpec spec{};
  spec.smallFontId = UI_10_FONT_ID;
  spec.bodyFontId = UI_12_FONT_ID;
  // Titles use a UI face, not a reader font: fui headers draw book and
  // directory titles, and the built-in UI faces cover Hebrew and Arabic (plus
  // the size-matched SD CJK fallback) where the NotoSans reader subsets do not.
  spec.titleFontId = UITheme::titleFontId();
  return spec;
}
