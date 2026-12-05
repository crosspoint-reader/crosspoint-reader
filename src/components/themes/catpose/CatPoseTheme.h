#pragma once

#include "components/themes/lyra/LyraTheme.h"

class GfxRenderer;

// CatPose home: sleeping-cat welcome band, a carousel of recent books (focused cover +25%) and a 2-column menu grid.
// Every other screen keeps Lyra styling.
namespace CatPoseMetrics {
constexpr int kSectionTopPad = 10;
constexpr int kSectionHeaderH = 36;
constexpr int kCoverMetaH = 58;
constexpr int kBaseCoverH = 120;                     // sized for ~3 visible covers
constexpr int kFocusCoverH = (kBaseCoverH * 5) / 4;  // selected cover is 25% larger
constexpr int kCoverTileH = kSectionTopPad + kSectionHeaderH + kFocusCoverH + kCoverMetaH;

constexpr ThemeMetrics values = [] {
  ThemeMetrics v = LyraMetrics::values;
  v.topPadding = 5;
  v.contentSidePadding = 16;
  v.homeTopPadding = 124;  // status row + 96px cat below
  v.homeCoverHeight = kBaseCoverH;
  v.homeCoverTileHeight = kCoverTileH;
  v.homeRecentBooksCount = 5;
  v.homeMenuTopOffset = 0;
  v.menuRowHeight = 136;
  v.menuSpacing = 8;
  v.buttonHintsHeight = 32;
  return v;
}();
}  // namespace CatPoseMetrics

class CatPoseTheme : public LyraTheme {
 public:
  void drawHomeHeader(const GfxRenderer& renderer, Rect rect, const char* title) const override;
  void drawRecentBookCover(GfxRenderer& renderer, Rect rect, const std::vector<RecentBook>& recentBooks,
                           const int selectorIndex, bool& coverRendered, bool& coverBufferStored, bool& bufferRestored,
                           std::function<bool()> storeCoverBuffer) const override;
  void drawButtonMenu(GfxRenderer& renderer, Rect rect, int buttonCount, int selectedIndex,
                      const std::function<std::string(int index)>& buttonLabel,
                      const std::function<UIIcon(int index)>& rowIcon) const override;
  int homeCoverThumbHeight(const GfxRenderer& renderer) const override;

 private:
  // Carousel focus the cached cover buffer was drawn for; a new focus redraws the covers.
  mutable int lastLayoutFocus = -1;
};
