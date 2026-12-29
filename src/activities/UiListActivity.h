#pragma once

#include <BoardConfig.h>

#include <atomic>

#include "activities/Activity.h"
#include "components/UiAppHost.h"
#include "util/ButtonNavigator.h"

// Base for activities hosting a single FreeInkUI list screen. UiAppHost owns
// the app-hosting protocol (render target, FreeInkApp, uiReady handshake);
// this base layers the list protocol on top: the touch-routing / swipe-scroll
// / button-navigation loop (swipes scroll the viewport without moving the
// selection; buttons move the selection and pull the viewport along via
// fui::ListNav), and the render skeleton (chrome, app, footer). Subclasses
// supply the data: item count, screen content, and what activating a row does.
//
// Screens that are not a single list (sliders, tab layouts, state machines)
// should NOT derive from this — they use UiAppHost directly.
class UiListActivity : public Activity, protected UiAppHost {
 public:
  void onEnter() override;
  void loop() override;
  void render(RenderLock&&) override;

 protected:
  // Base-owned row action; subclass-registered actions start at ACTION_USER.
  static constexpr freeink::ui::ActionId ACTION_ROW = 1;
  static constexpr freeink::ui::ActionId ACTION_SWIPE_DELETE = 2;
  static constexpr freeink::ui::ActionId ACTION_USER = 3;
  // Page footer chevron; the value is -1 for the previous page, 1 for the next.
  // Kept clear of the subclass actions counting up from ACTION_USER.
  static constexpr freeink::ui::ActionId ACTION_PAGE = 0xFF00;

  UiListActivity(const char* name, GfxRenderer& renderer, MappedInputManager& mappedInput,
                 bool wantsTouchLongPress = false);

  // --- subclass contract -----------------------------------------------------
  // Current number of list rows (re-read every loop pass; may change).
  virtual int listCount() const = 0;
  // Build the screen: content margin, items, makeListProps() (call
  // syncListViewport right before screen.list). Runs on the render task via the
  // base trampoline.
  virtual void buildScreen(UiScreen& screen) = 0;
  // Activate a row (touch tap or Confirm on the selection). Handlers that
  // leave this screen should call app.clearTapFlash() so a lingering flash
  // can't gray an unrelated element on the next render.
  virtual void activateIndex(int index) = 0;
  // Touch long-press on a row; only fires when the subclass opted in via the
  // wantsTouchLongPress constructor flag (rows must also carry InputLongPress).
  virtual void onRowLongPress(int index) {}
#if FREEINK_CAP_TOUCH
  virtual bool canSwipeDelete(int index) const { return false; }
  virtual void swipeDelete(int index) {}
  void configureSwipeDelete(UiScreen& screen, freeink::ui::ListProps& props);
  void closeSwipeDelete();
#endif
  // The selection/viewport state the loop, sync, and row dispatch operate on.
  // Default is the single `nav` member; UiTabListActivity redirects it to the
  // active tab's per-tab state.
  virtual freeink::ui::ListNav& activeNav() { return nav; }
  // Bounds-checked ACTION_ROW dispatch. Default: selection follows the tapped
  // row, then long-press/activate. UiTabListActivity remaps row -> ring.
  virtual void onRowAction(const freeink::ui::ActionEvent& event);
  // The button-navigation tail of loop(): press steps the selection, hold
  // jumps by page. UiTabListActivity replaces it with the ring walk.
  virtual void navigateButtons();
  // First hook in loop(); return true when the pass is consumed (popups, extra
  // buttons, gestures). Runs before the base button handling.
  virtual bool handleCustomInput() { return false; }
  // Back/Confirm handling; override wholesale for press/release or hold
  // variants. Return true when a button consumed the pass.
  virtual bool handleButtons();
  virtual void onBackButton() { finish(); }
  // Header band, drawn before the app renders. Default paints GUI.drawHeader
  // with headerTitle(); override either for custom chrome.
  virtual const char* headerTitle() const { return nullptr; }
  virtual void drawChrome();
  // Whether an overflowing list gets the theme's page footer. Screens with a
  // bar of their own at the bottom keep the scroll indicator instead.
  virtual bool usesPageFooter() const { return true; }
  // Button hints, drawn after the app renders. Default: Back/Select/Up/Down.
  virtual void drawFooter();

  // --- helpers ---------------------------------------------------------------
  // Measure visibleRows for the screen band, apply follow-on-build, clamp the
  // viewport, and write selection/viewport into props. Call from buildScreen
  // right before screen.list(props).
  // SDK resolves fonts, content padding and touch minimum before measuring.
  // selectionOffset reserves leading ring entries such as the tab bar.
  void syncListViewport(UiScreen& screen, freeink::ui::ListProps& props, int selectionOffset = 0);
  // Move the selection to index and pull the viewport to it.
  void moveSelectionTo(int index);

  // --- shared state ----------------------------------------------------------
  // Selection + viewport (selected/top/visibleRows/followOnBuild). Access via
  // activeNav() in shared code; `nav` is the single-list default storage.
  freeink::ui::ListNav nav;
  ButtonNavigator buttonNavigator;

 private:
  static void screenTrampoline(UiScreen& screen, void* user);
  static void rowActionTrampoline(const freeink::ui::ActionEvent& event, void* user);
  static void pageActionTrampoline(const freeink::ui::ActionEvent& event, void* user);
  // Applies the theme's compact text and switches to a list before it is measured.
  void applyListTheme(UiScreen& screen, freeink::ui::ListProps& props) const;
  // Takes the footer band when the theme has one and the rows do not all fit.
  void reservePageFooter(UiScreen& screen, freeink::ui::ListProps& props);
  void drawReservedPageFooter(UiScreen& screen);
  // Rows a page step moves by. Safe to call from the input task.
  int pageStepRows();
  // Render task only: the footer band of the screen being built, empty without one.
  freeink::ui::Rect pageFooter{};
  // Rows on a full page. The last page can draw fewer, and paging must not
  // shrink to that. Written by the render task, read by input; 0 without a footer.
  std::atomic<int> footerPageRows{0};
  int footerRowCount = 0;
  // Named apart from UiAppHost::routeTouch so the host overload stays visible
  // (not name-hidden) to subclasses with extra touch surfaces.
  bool routeListTouch();
#if FREEINK_CAP_TOUCH
  static void swipeDeleteTrampoline(const freeink::ui::ActionEvent& event, void* user);
  bool handleSwipeDeleteInput();
  std::atomic<int16_t> revealedIndex{-1};
  freeink::ui::ListRevealAction swipeReveal{};
#endif

  const bool wantsTouchLongPress;
};
