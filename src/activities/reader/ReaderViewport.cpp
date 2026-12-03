#include "ReaderViewport.h"

#include <BoardConfig.h>
#include <GfxRenderer.h>

#include <algorithm>

#include "CrossPointSettings.h"
#include "ReaderUtils.h"
#include "components/UITheme.h"

ReaderViewport readerViewport(const GfxRenderer& renderer, const bool automaticPageTurnActive) {
  int top, right, bottom, left;
  renderer.getOrientedViewableTRBL(&top, &right, &bottom, &left);
  top += SETTINGS.screenMargin;
  left += SETTINGS.screenMargin;
  right += SETTINGS.screenMargin;

  const uint8_t statusBarHeight = UITheme::getReaderStatusBarHeight();
  if (automaticPageTurnActive &&
      (statusBarHeight == 0 || statusBarHeight == UITheme::getInstance().getProgressBarHeight())) {
    bottom += SETTINGS.screenMargin + statusBarHeight + UITheme::getInstance().getMetrics().statusBarVerticalMargin;
  } else {
    // statusBarOffsetY lowers the status line toward the edge; the text follows it down.
    const int statusLane = SETTINGS.statusBarSpec().textLaneVisible(true)
                               ? std::max(0, statusBarHeight - BoardConfig::ACTIVE.statusBarOffsetY)
                               : statusBarHeight;
    bottom += SETTINGS.screenMargin + statusLane;
  }
  return {top,
          right,
          bottom,
          left,
          static_cast<uint16_t>(renderer.getScreenWidth() - left - right),
          static_cast<uint16_t>(renderer.getScreenHeight() - top - bottom)};
}

ReaderViewport readerViewportForSettings(GfxRenderer& renderer) {
  const auto saved = renderer.getOrientation();
  ReaderUtils::applyOrientation(renderer, SETTINGS.orientation);
  // A book always opens with automatic page turn off.
  const ReaderViewport viewport = readerViewport(renderer, false);
  renderer.setOrientation(saved);
  return viewport;
}
