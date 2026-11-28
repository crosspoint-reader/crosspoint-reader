#include "TabRing.h"

#include "HapticFeedback.h"
#include "MappedInputManager.h"

void TabRing::Host::ringActivateBottomTab(const HomeTab tab) { HomeTabBar::activate(tab, ringBottomTab()); }

bool TabRing::hasBottomBar(const Host& host) { return host.ringBottomTab() != HomeTab::Count && HomeTabBar::enabled(); }

void TabRing::focus(Host& host, const Focus target, const bool atEnd) {
  host.ringSetFocus(target, atEnd);
  if (host.ringHeaderButtonCount() > 0) host.ringSetHeaderButton(-1);
  host.ringChanged();
}

bool TabRing::stepHeaderButton(Host& host, const int direction) {
  const int buttons = host.ringHeaderButtonCount();
  const int at = host.ringHeaderButton();
  const int next = at + direction;
  if (buttons <= 0 || next < -1 || next >= buttons) return false;
  host.ringSetHeaderButton(next);
  host.ringChanged();
  return true;
}

// The stops in ring order, skipping any the screen does not have. Content without anything to
// stop on is skipped too, so an empty list does not swallow a key press.
void TabRing::step(Host& host, const int direction) {
  const bool tabs = hasTopTabs(host);
  const bool bar = hasBottomBar(host);
  const bool content = host.ringHasContent();
  const Focus from = host.ringFocus();
  if (from == Focus::TopTabs && stepHeaderButton(host, direction)) return;
  if (direction > 0) {
    if (from == Focus::TopTabs) {
      if (content) return focus(host, Focus::Content, false);
      if (bar) return focus(host, Focus::BottomBar, false);
      return;
    }
    if (from == Focus::BottomBar) {
      if (tabs) return focus(host, Focus::TopTabs, false);
      if (content) return focus(host, Focus::Content, false);
      return;
    }
    return leaveContent(host, direction);
  }
  if (from == Focus::BottomBar) {
    if (content) return focus(host, Focus::Content, true);
    if (tabs) return focus(host, Focus::TopTabs, false);
    return;
  }
  if (from == Focus::TopTabs) {
    if (bar) return focus(host, Focus::BottomBar, false);
    if (content) return focus(host, Focus::Content, true);
    return;
  }
  leaveContent(host, direction);
}

void TabRing::leaveContent(Host& host, const int direction) {
  const bool tabs = hasTopTabs(host);
  const bool bar = hasBottomBar(host);
  if (direction > 0) {
    if (bar) return focus(host, Focus::BottomBar, false);
    if (tabs) return focus(host, Focus::TopTabs, false);
    return focus(host, Focus::Content, false);  // nothing else on the ring: wrap
  }
  if (tabs) {
    focus(host, Focus::TopTabs, false);
    // Coming up from the content lands on the last header button, the stop next to it.
    const int buttons = host.ringHeaderButtonCount();
    if (buttons > 0) host.ringSetHeaderButton(buttons - 1);
    return;
  }
  if (bar) return focus(host, Focus::BottomBar, false);
  focus(host, Focus::Content, true);
}

void TabRing::confirmTopTabs(Host& host) {
  const int count = host.ringTopTabCount();
  if (count <= 0) return;
  const int active = host.ringActiveTopTab();
  if (active < count - 1) {
    host.ringSelectTopTab(active + 1);
    host.ringChanged();
    return;
  }
  // Past the last tab the ring carries on into the bar; without one it wraps to the first tab.
  if (hasBottomBar(host)) return focus(host, Focus::BottomBar, false);
  if (active != 0) host.ringSelectTopTab(0);
  host.ringChanged();
}

void TabRing::leaveBottomBar(Host& host) {
  // Back to the top of the ring: the first tab, not the one the cursor last left. Selecting may
  // switch to another screen (the Library's first view), which then opens on its tab band.
  if (hasTopTabs(host)) {
    if (host.ringActiveTopTab() != 0) host.ringSelectTopTab(0);
    return focus(host, Focus::TopTabs, false);
  }
  focus(host, host.ringHasContent() ? Focus::Content : Focus::BottomBar, false);
}

TabRing::Result TabRing::handleInput(Host& host, const MappedInputManager& input, const GfxRenderer& renderer) {
  using Button = MappedInputManager::Button;
  const bool bar = hasBottomBar(host);
  int& slot = host.ringBarSlot();

  if (bar) {
    bool tapped = false;
    const int hit = HomeTabBar::hitTest(input, renderer, tapped);
    if (hit >= 0) {
      if (tapped) {
        if (HomeTabBar::tabAt(hit) != host.ringBottomTab()) haptic_feedback::touchAction();
        host.ringActivateBottomTab(HomeTabBar::tabAt(hit));
      }
      return Result::Handled;
    }
  }

  const Focus at = host.ringFocus();
  // Left/Right are taken on the press: they double as Previous/Next, which the screens act on at
  // the press, so a release here would come after the cursor had already left the band. The
  // screen directions, not the raw keys: in a rotated layout the raw pair runs vertically and is
  // what the screens walk the ring with.
  const bool left = input.wasPressed(Button::ScreenLeft);
  const bool right = input.wasPressed(Button::ScreenRight);

  if (at == Focus::TopTabs) {
    const int count = host.ringTopTabCount();
    const int button = host.ringHeaderButton();
    if (button >= 0) {
      // Past the last button the key is left to the screen, where it may also mean Next.
      if ((left || right) && stepHeaderButton(host, right ? 1 : -1)) return Result::Handled;
      // On the release, so the screen it opens does not receive it as its own Confirm.
      if (input.wasPressed(Button::Confirm)) return Result::Handled;
      if (input.wasReleased(Button::Confirm)) {
        host.ringActivateHeaderButton(button);
        return Result::Handled;
      }
      return Result::None;
    }
    // Right past the last tab reaches the header buttons.
    if (right && host.ringActiveTopTab() >= count - 1 && stepHeaderButton(host, 1)) return Result::Handled;
    if ((left || right) && count > 1 && host.ringTopTabsLeftRightStep()) {
      host.ringSelectTopTab((host.ringActiveTopTab() + (right ? 1 : count - 1)) % count);
      host.ringChanged();
      return Result::Handled;
    }
    if (input.wasReleased(Button::Confirm)) {
      confirmTopTabs(host);
      return Result::Handled;
    }
    return Result::None;
  }

  if (!bar) return Result::None;

  if (at == Focus::Content && !(host.ringContentLeftRightToBar() && (left || right))) return Result::None;

  // A Left/Right from the content steps from the tab you are in, so the cursor lands next to
  // where you already are rather than at an end.
  const int own = HomeTabBar::slotOf(host.ringBottomTab());
  if (left || right) {
    if (at != Focus::BottomBar) host.ringSetFocus(Focus::BottomBar, false);
    const int n = HomeTabBar::count();
    slot = (slot + (right ? 1 : n - 1)) % n;
    host.ringChanged();
    return Result::BarStepped;
  }
  if (input.wasReleased(Button::Confirm)) {
    if (slot == own) {
      leaveBottomBar(host);
    } else {
      host.ringActivateBottomTab(HomeTabBar::tabAt(slot));
    }
    return Result::Handled;
  }
  return Result::None;
}
