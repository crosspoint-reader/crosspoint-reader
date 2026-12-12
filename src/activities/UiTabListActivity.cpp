#include "UiTabListActivity.h"

#include <GfxRenderer.h>

#include <algorithm>
#include <cassert>

#include "MappedInputManager.h"
#include "activities/RenderLock.h"
#include "activities/TabWindow.h"
#include "components/UITheme.h"

namespace fui = freeink::ui;

namespace {
constexpr int16_t TOUCH_TAB_BAR_HEIGHT = 50;
// Air a tab label needs inside its slot before the bar scrolls instead of squeezing it.
constexpr int kTabLabelPad = 12;

using tabwindow::scrollTabWindow;
using tabwindow::visibleTabCount;
}  // namespace

UiTabListActivity::UiTabListActivity(const char* name, GfxRenderer& renderer, MappedInputManager& mappedInput,
                                     const bool wantsTouchLongPress)
    : UiListActivity(name, renderer, mappedInput, wantsTouchLongPress) {}

void UiTabListActivity::onEnter() {
  // Size the per-tab state before the base resets activeNav() (which indexes
  // into it).
  tabNavs.assign(static_cast<size_t>(tabCount()), fui::ListNav{});
  UiListActivity::onEnter();
  app.on(ACTION_TAB, &UiTabListActivity::tabActionTrampoline, this);
}

fui::ListNav& UiTabListActivity::activeNav() {
  if (tabNavs.empty()) return nav;  // pre-onEnter fallback
  // Invariant: subclasses keep activeTab() inside [0, tabCount()), and
  // tabCount() does not change after onEnter() sized tabNavs.
  assert(activeTab() >= 0 && static_cast<size_t>(activeTab()) < tabNavs.size());
  return tabNavs[static_cast<size_t>(activeTab())];
}

int UiTabListActivity::ringPos() const {
  if (tabNavs.empty()) return 0;
  assert(activeTab() >= 0 && static_cast<size_t>(activeTab()) < tabNavs.size());
  return tabNavs[static_cast<size_t>(activeTab())].selected;
}

void UiTabListActivity::tabActionTrampoline(const fui::ActionEvent& event, void* user) {
  auto* self = static_cast<UiTabListActivity*>(user);
  if (event.value < 0 || event.value >= self->tabCount()) return;
  self->onTabAction(event.value);
}

void UiTabListActivity::loop() {
  if (handleTabBarSwipe()) return;
  // Buttons re-follow the active tab after a manual swipe scroll of the tab window.
  // Done here rather than in navigateButtons() so overrides (Library) get it too.
  // Under the render lock: buildTabBar() computes and stores the window there,
  // and an interleaved store from either side would lose the other's update.
  {
    RenderLock lock;
    if (tabWindowManualFor >= 0 && (mappedInput.wasPressed(MappedInputManager::Button::NavNext) ||
                                    mappedInput.wasPressed(MappedInputManager::Button::NavPrevious))) {
      tabWindowManualFor = -1;
    }
  }
  UiListActivity::loop();
}

bool UiTabListActivity::handleTabBarSwipe() {
  // Only a horizontal swipe that starts inside the tab band scrolls the window; it never selects a tab.
  // An edge (back) gesture belongs to navigation, not to tab scrolling.
  if (mappedInput.wasBackGesture()) return false;
  // Geometry and window state are written by buildTabBar() on the render task;
  // read and update them under the render lock so neither side can act on (or
  // overwrite) the other's half-updated view.
  RenderLock lock;
  if (tabBandBottom <= tabBandTop || tabVisibleCount >= tabTotalCount) return false;
  const auto swipe = mappedInput.wasSwipe();
  if (swipe != MappedInputManager::SwipeDir::Left && swipe != MappedInputManager::SwipeDir::Right) return false;
  int sx = 0;
  int sy = 0;
  int ex = 0;
  int ey = 0;
  if (!mappedInput.decodeSwipe(sx, sy, ex, ey) || sy < tabBandTop || sy >= tabBandBottom) return false;
  const int next =
      tabwindow::swipeScroll(tabFirstVisible.load(), ex - sx, tabSlotWidth, tabVisibleCount, tabTotalCount);
  if (next != tabFirstVisible.load()) {
    tabFirstVisible.store(next);
    tabWindowManualFor.store(activeTab());
    requestUpdate();
  }
  return true;
}

void UiTabListActivity::onRowAction(const fui::ActionEvent& event) {
  activeNav().selected = event.value + 1;  // ring position, not row index
  if (event.longPress) {
    onRowLongPress(event.value);
    return;
  }
  activateIndex(event.value);
}

void UiTabListActivity::moveRingTo(const int ringIndex) {
#if FREEINK_CAP_TOUCH
  closeSwipeDelete();
#endif
  activeNav().requestSelection(ringIndex);
  requestUpdate();
}

void UiTabListActivity::navigateButtons() {
  if (mappedInput.wasPressed(MappedInputManager::Button::NavNext) ||
      mappedInput.wasPressed(MappedInputManager::Button::NavPrevious)) {
    navigationStartedOnTabs = ringPos() == 0;
  }
  // Buttons walk the tab band (index 0) plus the rows (1..listCount).
  const int ringSize = listCount() + 1;
  buttonNavigator.onNextPress([this, ringSize] { moveRingTo(ButtonNavigator::nextIndex(ringPos(), ringSize)); });
  buttonNavigator.onPreviousPress(
      [this, ringSize] { moveRingTo(ButtonNavigator::previousIndex(ringPos(), ringSize)); });
  buttonNavigator.onNextContinuous([this] {
    if (navigationStartedOnTabs) {
      activeNav().selected = 0;
    } else if (ringPos() == 0 && listCount() > 0) {
      activeNav().selected = 1;
    }
    stepTab(1);
  });
  buttonNavigator.onPreviousContinuous([this] {
    if (navigationStartedOnTabs) {
      activeNav().selected = 0;
    } else if (ringPos() == 0 && listCount() > 0) {
      activeNav().selected = 1;
    }
    stepTab(-1);
  });
}

void UiTabListActivity::syncTabListViewport(UiScreen& screen, fui::ListProps& props) {
  syncListViewport(screen, props, 1);
}

void UiTabListActivity::buildTabBar(UiScreen& screen) {
  const auto& metrics = UITheme::getInstance().getMetrics();

  // Tabs. The selected pill dims to a dither when the selection is down in
  // the list (the legacy focused/unfocused tab distinction).
  // Stack array, not a heap vector: this runs on every render and the tab
  // count is small and fixed.
  constexpr int MAX_TABS = 8;
  const int total = tabCount() < MAX_TABS ? tabCount() : MAX_TABS;
  fui::TabItem tabs[MAX_TABS];
  fui::TabBarProps tabProps;
  int first = 0;  // first tab of the window that fits, set below
  int count = total;
  tabProps.action = ACTION_TAB;
  tabProps.inputMask = fui::InputTouch;
  // Pill shape and label size are theme-driven. Lyra uses equal-width slots
  // with small labels so wide text (e.g. "Controls") still fits at large UI scales.
  // Full-slot (RoundedRaff): the pill fills its slot like the legacy layout
  // (slot minus a 4px frame, 8px clearance above the divider) with
  // body-size labels; zero horizontal contentInset disables the tabBar's
  // label-width shrink.
  const bool tabsFocused = ringPos() == 0;
  if (metrics.tabPillFullSlot) {
    tabProps.text = screen.theme().bodyText;
    tabProps.tabInset = fui::Insets{4, 4, 7, 4};
    tabProps.contentInset = fui::Insets{2, 0, 2, 0};
  } else {
    tabProps.text = screen.theme().smallText;
    tabProps.gap = static_cast<int16_t>(metrics.tabSpacing);
    // Unfocused state: no bottom inset, so the pill (and the 2px selected
    // underline drawn along its bottom edge) reaches the band's 1px divider —
    // legacy Lyra drew the underline sitting on that rule, not floating above.
    tabProps.tabInset = tabsFocused ? fui::Insets{2, 4, 4, 4} : fui::Insets{2, 4, 0, 4};
    tabProps.contentInset = fui::Insets{2, 0, 2, 0};
  }
  // Tabs are equal-width slots; when the labels no longer fit (many tabs, long translations) only a window of
  // them is laid out and it scrolls to keep the active tab in view.
  const auto side = static_cast<int16_t>(metrics.contentSidePadding);
  {
    int widest = 0;
    for (int i = 0; i < total; i++) {
      const int w = screen.target().measureText(tabProps.text.font, tabLabel(i), tabProps.text).width;
      if (w > widest) widest = w;
    }
    const int slotMin = widest + kTabLabelPad + tabProps.tabInset.left + tabProps.tabInset.right + tabProps.gap;
    // The drawn slots live inside the content rect (callers may reserve a
    // hint gutter in landscape), so capacity must be measured there too.
    const int slotsWidth = screen.contentRect().width - 2 * side;
    count = visibleTabCount(total, slotMin, slotsWidth);
    // A swipe-scrolled window stays put (even with the active tab out of view) until the active tab changes or a
    // button moves the selection.
    if (tabWindowManualFor >= 0 && tabWindowManualFor != activeTab()) tabWindowManualFor = -1;
    tabFirstVisible = tabWindowManualFor >= 0 ? tabwindow::clampFirst(tabFirstVisible, count, total)
                                              : scrollTabWindow(tabFirstVisible, count, total, activeTab());
    tabTotalCount = total;
    tabVisibleCount = count;
    tabSlotWidth = count > 0 ? slotsWidth / count : 0;
    first = tabFirstVisible;
  }
  for (int i = 0; i < count; i++) {
    const int tab = first + i;
    tabs[i].label = tabLabel(tab);
    tabs[i].value = static_cast<int16_t>(tab);
    tabs[i].selected = activeTab() == tab;
    tabs[i].indicator = tabIndicator(tab);
  }
  tabProps.tabs = tabs;
  tabProps.count = static_cast<uint16_t>(count);
  const int16_t tabLineHeight = screen.target().lineHeight(tabProps.text.font);
  const int16_t preferredTabHeight =
      mappedInput.hasTouch() ? TOUCH_TAB_BAR_HEIGHT : static_cast<int16_t>(metrics.tabBarHeight);
  const int16_t tabBand = preferredTabHeight > tabLineHeight + 10 ? preferredTabHeight : tabLineHeight + 10;

  if (tabPillMaxPad > 0) {
    // Cap each pill at its label plus this padding: the equal-width slots (and
    // so the tab positions) stay exactly where they were, only the pill stops
    // stretching across the whole slot. The SDK shrinks the pill to content
    // width and centers it in its slot when the horizontal contentInset is
    // nonzero.
    tabProps.contentInset.left = tabPillMaxPad;
    tabProps.contentInset.right = tabPillMaxPad;
  }

  // Legacy Lyra two-state treatment: with the selection on the tab band, the
  // band fills gray and the active tab is a solid pill; with the selection
  // down in the list, the band is plain and the active tab keeps a gray box
  // with an underline. The 1px rule under the band is always there, drawn
  // full-width below (not by tabBar, whose rect is inset for side padding).
  fui::StyleSet tabStyles;
  tabStyles.explicitlySet = true;
  tabStyles.normal.foreground = fui::Paint::solid(fui::Color::Black);
  if (tabsFocused) {
    tabStyles.selected.background = fui::Paint::solid(fui::Color::Black);
    tabStyles.selected.foreground = fui::Paint::solid(fui::Color::White);
    tabStyles.selected.radius = screen.theme().listRowRadius;
  } else if (metrics.tabPillFullSlot) {
    // Legacy RoundedRaff unfocused treatment: same pill, dimmed to dark gray,
    // text stays inverted; no underline.
    tabStyles.selected.background = fui::Paint::dither(fui::Color::DarkGray);
    tabStyles.selected.foreground = fui::Paint::solid(fui::Color::White);
    tabStyles.selected.radius = screen.theme().listRowRadius;
  } else {
    tabStyles.selected.background = fui::Paint::dither(fui::Color::LightGray);
    tabStyles.selected.foreground = fui::Paint::solid(fui::Color::Black);
    tabProps.selectedUnderline = 2;
  }
  // Focus/flash states keep the pill instead of falling back to an unset
  // (blank) style.
  tabStyles.focused = tabStyles.selected;
  tabStyles.active = tabStyles.selected;
  tabProps.tabStyles = tabStyles;
  const fui::Rect contentTabRect = screen.takeTop(tabBand);
  const fui::Rect frameRect = screen.frame().screen();
  tabBandTop = contentTabRect.y;
  tabBandBottom = contentTabRect.y + contentTabRect.height;
  const fui::Rect safeRect = screen.frame().safeRect();
  // The tab background reaches the display edges, but stops before the button labels.
  const fui::Rect tabRect{static_cast<int16_t>(contentTabRect.x - safeRect.x), contentTabRect.y,
                          static_cast<int16_t>(contentTabRect.width + frameRect.width - safeRect.width),
                          contentTabRect.height};
  // Focused band wash is the Lyra treatment; legacy RoundedRaff keeps the
  // band plain in both states.
  if (tabsFocused && !metrics.tabPillFullSlot) {
    screen.target().fill(tabRect, fui::Paint::dither(fui::Color::LightGray));
  }
  // Leave space on both sides of the tab labels and selection highlights.
  // Draw the line below the tabs across the full background width.
  const auto divider = static_cast<int16_t>(std::max(1, metrics.headerUnderlineSize));
  const fui::Rect slotsRect{static_cast<int16_t>(contentTabRect.x + side), tabRect.y,
                            static_cast<int16_t>(contentTabRect.width - 2 * side),
                            static_cast<int16_t>(tabRect.height - divider)};
  tabProps.divider = false;
  fui::tabBar(screen.frame(), slotsRect, tabProps);
  // Chevrons in the side padding mark tabs scrolled out of view.
  const auto midY = static_cast<int16_t>(tabRect.y + (tabRect.height - divider) / 2);
  const int16_t arm = side / 4 > 3 ? side / 4 : 3;
  if (first > 0) {
    const auto x = static_cast<int16_t>(contentTabRect.x + side / 2);
    screen.target().triangle(fui::Point{x, static_cast<int16_t>(midY - arm)},
                             fui::Point{x, static_cast<int16_t>(midY + arm)},
                             fui::Point{static_cast<int16_t>(x - arm), midY}, fui::Paint::solid(fui::Color::Black));
  }
  if (first + count < total) {
    const auto x = static_cast<int16_t>(contentTabRect.right() - side / 2);
    screen.target().triangle(fui::Point{x, static_cast<int16_t>(midY - arm)},
                             fui::Point{x, static_cast<int16_t>(midY + arm)},
                             fui::Point{static_cast<int16_t>(x + arm), midY}, fui::Paint::solid(fui::Color::Black));
  }
  screen.target().fill(fui::Rect{tabRect.x, static_cast<int16_t>(tabRect.bottom() - divider), tabRect.width, divider},
                       fui::Paint::solid(fui::Color::Black));
  screen.spacer(static_cast<int16_t>(metrics.verticalSpacing));
}
