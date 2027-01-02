#include "UiAppHost.h"

#include <Logging.h>

#include "UiAppHelpers.h"

namespace fui = freeink::ui;

UiAppHost::UiAppHost(const GfxRenderer& renderer)
    : uiTarget(makeUiTarget(renderer)), app(uiTarget, uiTarget.deviceContext()) {}

fui::ListProps UiAppHost::makeListProps() {
  fui::ListProps props;
  props.inputMask = fui::InputTouch;
  return props;
}

fui::Insets UiAppHost::fullWidthContentMargin() {
  const auto& metrics = UITheme::getInstance().getMetrics();
  return {static_cast<int16_t>(metrics.topPadding + metrics.headerHeight + metrics.verticalSpacing), 0,
          static_cast<int16_t>(metrics.buttonHintsHeight), 0};
}

fui::Insets UiAppHost::safeAreaContentMargin(const GfxRenderer& renderer) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, true, false);
  return {static_cast<int16_t>(safe.y + metrics.topPadding + metrics.headerHeight + metrics.verticalSpacing),
          static_cast<int16_t>(renderer.getScreenWidth() - (safe.x + safe.width)),
          static_cast<int16_t>(renderer.getScreenHeight() - (safe.y + safe.height)), static_cast<int16_t>(safe.x)};
}

void UiAppHost::resetUi() {
  uiReady = false;
  applySharedUiTheme(app, uiTarget);
}

void UiAppHost::renderUi() {
  app.setDevice(uiTarget.deviceContext());
  app.render();
#if FREEINK_CAP_TOUCH
  // Both caps drop silently: a dropped handler leaves a control that does
  // nothing, a dropped interaction leaves rows that ignore taps.
  if (app.handlerOverflowed()) LOG_ERR("UI", "action handler table full; a control has no handler");
  if (app.interactionOverflowed()) LOG_ERR("UI", "interaction table full; some touch targets dropped");
#endif
  uiReady = true;
}

UiAppHost::TouchRoute UiAppHost::routeTouch(const MappedInputManager& input, const bool withLongPress,
                                            const bool routeHeld) {
  TouchRoute result;  // named apart from route() — cppcheck flags the shadow
  if (!uiReady) return result;
  result.snap = touchSnapshotFrom(input, withLongPress);
  if (!result.snap.touchPressed && !result.snap.touchReleased && !(routeHeld && result.snap.touchHeld)) {
    return result;
  }
  result.routed = true;
  result.event = route(result.snap);
  return result;
}

fui::ActionEvent UiAppHost::route(const fui::InputSnapshot& snap) {
  if (!uiReady) return {};
  const auto event = app.route(snap);
  // Releases activate controls; held/pressed frames only highlight or drag.
  // Empty/disabled hit regions produce no event and therefore no feedback.
  if (event && (snap.touchReleased || snap.swipeLeft || snap.swipeRight)) {
    haptic_feedback::touchAction(event.longPress);
  }
  return event;
}

void UiAppHost::syncListViewport(UiScreen& screen, fui::ListNav& n, fui::ListProps& props, const int count,
                                 const int selectionOffset) {
  props.toggleCheckbox = true;
  props.toggleWidth = 28;
  props.toggleHeight = 28;
  props.partialTrailingRow = true;
  const int prevTop = n.top;
  const bool trusted = n.trusts(count);
  const int drawn = n.drawnRows;

  screen.syncListViewport(n, props, count, selectionOffset);

  // Keep visible selections anchored. At the next row, prevent only a
  // backwards tail clamp; ordinary forward following must work in one build.
  // Swipes retain their independent viewport.
  if (n.followPending && trusted && drawn > 0) {
    const int sel = props.selectedIndex;
    const int pageEnd = prevTop + drawn;
    if (sel >= prevTop && (sel < pageEnd || (sel == pageEnd && n.top < prevTop))) {
      n.top = prevTop;
      props.topIndex = static_cast<uint16_t>(prevTop);
    }
  }
}
