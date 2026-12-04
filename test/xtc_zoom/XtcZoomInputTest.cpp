// Test-first contract for the minimal XTC zoom control seam (Task 3).
//
// Proposed production API in src/activities/reader/XtcZoom.h:
//
//   enum class Action { None, EnterZoom, EnterRotation, ExitMode, ToggleRotation, PanLeft, PanRight, PanUp, PanDown };
//   enum class Button { Back, Confirm, FrontLeft, FrontRight };
//
//   struct ButtonEvent {
//     Button button;
//     bool pressed;       // press edge this frame
//     bool released;      // release edge this frame, after suppressed releases are dropped
//     bool longPress;     // one-shot threshold event from MappedInputManager::wasLongPressed
//     unsigned long heldMs;
//   };
//   struct Decision {
//     Action action;
//     bool consumed;         // caller stops before base Back/Confirm/page-turn handling
//     bool viewportChanged;  // caller requests a render; false at a pan boundary
//   };
//   struct ViewState { Mode mode; Rotation rotation; Viewport viewport; };
//
//   void reset(ViewState&);
//   void setPage(ViewState&, uint16_t imageWidth, uint16_t imageHeight,
//                uint16_t viewportWidth, uint16_t viewportHeight);
//   Decision classifyButton(Mode, const ButtonEvent&, unsigned long longPressMs, Mode entryMode = Mode::Zoom);
//   Decision handleButton(ViewState&, const ButtonEvent&, unsigned long longPressMs);
//
// classifyButton is the single pure source of Back/Confirm/front ownership: it
// receives only whether zoom is active, never reads or mutates the viewport,
// and leaves viewportChanged false. handleButton applies the classified action
// and reports viewportChanged from the actual mutation.
//
// This is deliberately not a general input framework. The seam contains only
// the four buttons XTC zoom owns and no page, progress, touch, tilt, power or
// Home policy. ReaderActivity remains the owner of side PageBack/PageForward,
// touch/tilt/power/home page turns, chapter selection and progress persistence.
// MappedInputManager/ActivityManager remain the owners of physical event
// semantics and the long-press suppressed-release latch. Production wires the
// seam as Back -> Button::Back, Confirm -> Button::Confirm, front Left ->
// Button::FrontLeft and front Right -> Button::FrontRight. Ask wasLongPressed()
// only for Confirm (entry) and for Back while zoom is active (exit). Do not ask
// it for front buttons or normal-mode Back: that one-shot call consumes the
// release and would suppress the shared reader's existing front skip / Back
// navigation behavior.

#include <XtcZoom.h>
#include <gtest/gtest.h>

#include <cstdint>

namespace {

using xtczoom::Action;
using xtczoom::Button;
using xtczoom::ButtonEvent;
using xtczoom::Decision;
using xtczoom::ViewState;

constexpr unsigned long kHoldMs = 700;

ViewState makePage(uint16_t imageWidth, uint16_t imageHeight, uint16_t viewportWidth, uint16_t viewportHeight) {
  ViewState state;
  xtczoom::setPage(state, imageWidth, imageHeight, viewportWidth, viewportHeight);
  return state;
}

ButtonEvent pressEdge(Button button) {
  return ButtonEvent{.button = button, .pressed = true, .released = false, .longPress = false, .heldMs = 0};
}

ButtonEvent shortRelease(Button button, unsigned long heldMs = 50) {
  return ButtonEvent{.button = button, .pressed = false, .released = true, .longPress = false, .heldMs = heldMs};
}

ButtonEvent longPress(Button button, unsigned long heldMs = kHoldMs) {
  return ButtonEvent{.button = button, .pressed = true, .released = false, .longPress = true, .heldMs = heldMs};
}

ButtonEvent longRelease(Button button, unsigned long heldMs = kHoldMs) {
  return ButtonEvent{.button = button, .pressed = false, .released = true, .longPress = false, .heldMs = heldMs};
}

Decision send(ViewState& state, const ButtonEvent& event) { return xtczoom::handleButton(state, event, kHoldMs); }

// Queries the pure ownership/action classifier without exposing the viewport.
Decision classify(const ViewState& state, const ButtonEvent& event) {
  return xtczoom::classifyButton(state.mode, event, kHoldMs);
}

void enterZoom(ViewState& state, uint16_t imageWidth = 100, uint16_t imageHeight = 100, uint16_t viewportWidth = 40,
               uint16_t viewportHeight = 40) {
  state = makePage(imageWidth, imageHeight, viewportWidth, viewportHeight);
  const Decision entered = send(state, longPress(Button::Confirm));
  ASSERT_EQ(entered.action, Action::EnterZoom);
  ASSERT_TRUE(entered.consumed);
  ASSERT_TRUE(entered.viewportChanged);
  ASSERT_EQ(state.mode, xtczoom::Mode::Zoom);
}

void expectOffsets(const ViewState& state, int64_t offsetX, int64_t offsetY) {
  EXPECT_EQ(state.viewport.offsetX, offsetX);
  EXPECT_EQ(state.viewport.offsetY, offsetY);
}

void expectViewUnchanged(const ViewState& state, const ViewState& before) {
  EXPECT_EQ(state.mode, before.mode);
  EXPECT_EQ(state.rotation, before.rotation);
  EXPECT_EQ(state.viewport.imageWidth, before.viewport.imageWidth);
  EXPECT_EQ(state.viewport.imageHeight, before.viewport.imageHeight);
  EXPECT_EQ(state.viewport.viewportWidth, before.viewport.viewportWidth);
  EXPECT_EQ(state.viewport.viewportHeight, before.viewport.viewportHeight);
  EXPECT_EQ(state.viewport.offsetX, before.viewport.offsetX);
  EXPECT_EQ(state.viewport.offsetY, before.viewport.offsetY);
  EXPECT_EQ(state.viewport.originX, before.viewport.originX);
  EXPECT_EQ(state.viewport.originY, before.viewport.originY);
}

}  // namespace

// Normal mode must keep the shared reader's short Back and Confirm behavior:
// chapter selection and back navigation remain outside this seam.
TEST(XtcZoomInput, NormalShortBackAndConfirmAreNotConsumed) {
  ViewState state = makePage(100, 200, 100, 200);

  for (const Button button : {Button::Back, Button::Confirm}) {
    const Decision decision = send(state, shortRelease(button));

    EXPECT_EQ(decision.action, Action::None) << static_cast<int>(button);
    EXPECT_FALSE(decision.consumed) << static_cast<int>(button);
    EXPECT_FALSE(decision.viewportChanged) << static_cast<int>(button);
    EXPECT_EQ(state.mode, xtczoom::Mode::Normal);
  }
}

TEST(XtcZoomInput, NormalLongConfirmEntersTopLeftZoom) {
  ViewState state = makePage(100, 200, 100, 200);

  const Decision decision = send(state, longPress(Button::Confirm));

  EXPECT_EQ(decision.action, Action::EnterZoom);
  EXPECT_TRUE(decision.consumed);
  EXPECT_TRUE(decision.viewportChanged);
  ASSERT_EQ(state.mode, xtczoom::Mode::Zoom);
  expectOffsets(state, 0, 0);
}

TEST(XtcZoomInput, NormalLongBackDoesNotEnterZoom) {
  ViewState state = makePage(100, 200, 100, 200);

  const Decision decision = send(state, longPress(Button::Back));

  EXPECT_EQ(decision.action, Action::None);
  EXPECT_FALSE(decision.consumed);
  EXPECT_FALSE(decision.viewportChanged);
  EXPECT_EQ(state.mode, xtczoom::Mode::Normal);
}

// A long hold whose threshold frame was missed still arrives as a release with
// a long duration. It must toggle zoom, not open chapter selection.
TEST(XtcZoomInput, LongConfirmReleaseWithoutThresholdTogglesZoom) {
  ViewState state = makePage(100, 200, 100, 200);

  const Decision decision = send(state, longRelease(Button::Confirm));

  EXPECT_EQ(decision.action, Action::EnterZoom);
  EXPECT_TRUE(decision.consumed);
  EXPECT_TRUE(decision.viewportChanged);
  EXPECT_EQ(state.mode, xtczoom::Mode::Zoom);
}

// Same priority rule in zoom mode: a long release exits zoom and never pans.
TEST(XtcZoomInput, LongBackReleaseExitsZoomInsteadOfPanning) {
  ViewState state;
  enterZoom(state);

  const Decision decision = send(state, longRelease(Button::Back));

  EXPECT_EQ(decision.action, Action::ExitMode);
  EXPECT_TRUE(decision.consumed);
  EXPECT_TRUE(decision.viewportChanged);
  EXPECT_EQ(state.mode, xtczoom::Mode::Normal);
}

// The long-press flag wins even when the release edge is visible in the same
// frame, so one gesture can never both toggle zoom and pan/select.
TEST(XtcZoomInput, SimultaneousLongPressAndReleaseProducesOneLongAction) {
  ViewState state = makePage(100, 100, 40, 40);

  const Decision decision = xtczoom::handleButton(
      state,
      ButtonEvent{.button = Button::Confirm, .pressed = true, .released = true, .longPress = true, .heldMs = kHoldMs},
      kHoldMs);

  EXPECT_EQ(decision.action, Action::EnterZoom);
  EXPECT_TRUE(decision.consumed);
  EXPECT_EQ(state.mode, xtczoom::Mode::Zoom);
}

TEST(XtcZoomInput, LongThresholdBoundarySeparatesShortAndLong) {
  ViewState normal = makePage(100, 100, 40, 40);
  EXPECT_EQ(send(normal, shortRelease(Button::Confirm, kHoldMs - 1)).action, Action::None);
  EXPECT_EQ(normal.mode, xtczoom::Mode::Normal);
  EXPECT_EQ(send(normal, shortRelease(Button::Confirm, kHoldMs)).action, Action::EnterZoom);
  EXPECT_EQ(normal.mode, xtczoom::Mode::Zoom);

  ViewState zoomed;
  enterZoom(zoomed);
  EXPECT_EQ(send(zoomed, shortRelease(Button::Back, kHoldMs - 1)).action, Action::PanLeft);
  EXPECT_EQ(zoomed.mode, xtczoom::Mode::Zoom);
  EXPECT_EQ(send(zoomed, shortRelease(Button::Back, kHoldMs)).action, Action::ExitMode);
  EXPECT_EQ(zoomed.mode, xtczoom::Mode::Normal);
}

TEST(XtcZoomInput, ShortBackAndConfirmWrapInRowOrder) {
  ViewState state;
  enterZoom(state, 40, 40, 40, 40);
  ASSERT_EQ(state.viewport.offsetX, 0);

  const Decision right = send(state, shortRelease(Button::Confirm));
  EXPECT_EQ(right.action, Action::PanRight);
  EXPECT_TRUE(right.consumed);
  EXPECT_TRUE(right.viewportChanged);
  EXPECT_EQ(state.viewport.offsetX, 20);

  const Decision rightAgain = send(state, shortRelease(Button::Confirm));
  EXPECT_EQ(rightAgain.action, Action::PanRight);
  EXPECT_TRUE(rightAgain.viewportChanged);
  expectOffsets(state, 40, 0);

  const Decision wrap = send(state, shortRelease(Button::Confirm));
  EXPECT_EQ(wrap.action, Action::PanRight);
  expectOffsets(state, 0, 20);

  const Decision left = send(state, shortRelease(Button::Back));
  EXPECT_EQ(left.action, Action::PanLeft);
  EXPECT_TRUE(left.consumed);
  EXPECT_TRUE(left.viewportChanged);
  expectOffsets(state, 40, 0);
}

TEST(XtcZoomInput, FrontLeftAndRightPanVerticallyOnlyInZoom) {
  ViewState normal = makePage(100, 100, 40, 40);
  for (const Button button : {Button::FrontLeft, Button::FrontRight}) {
    const Decision decision = send(normal, shortRelease(button));
    EXPECT_EQ(decision.action, Action::None) << static_cast<int>(button);
    EXPECT_FALSE(decision.consumed) << static_cast<int>(button);
    EXPECT_FALSE(decision.viewportChanged) << static_cast<int>(button);
  }

  ViewState state;
  enterZoom(state, 40, 40, 40, 40);
  ASSERT_EQ(state.viewport.offsetY, 0);

  const Decision down = send(state, shortRelease(Button::FrontRight));
  EXPECT_EQ(down.action, Action::PanDown);
  EXPECT_TRUE(down.consumed);
  EXPECT_TRUE(down.viewportChanged);
  EXPECT_EQ(state.viewport.offsetY, 20);

  const Decision up = send(state, shortRelease(Button::FrontLeft));
  EXPECT_EQ(up.action, Action::PanUp);
  EXPECT_TRUE(up.consumed);
  EXPECT_TRUE(up.viewportChanged);
  EXPECT_EQ(state.viewport.offsetY, 0);
}

// The default front-button setting turns pages on press. In zoom the press must
// be consumed before detectPageTurn, without panning; the release is the pan.
TEST(XtcZoomInput, FrontPressInZoomIsConsumedWithoutPagingOrPanning) {
  ViewState zoomed;
  enterZoom(zoomed);
  const int64_t offsetY = zoomed.viewport.offsetY;

  for (const Button button : {Button::FrontLeft, Button::FrontRight}) {
    const Decision decision = send(zoomed, pressEdge(button));
    EXPECT_EQ(decision.action, Action::None) << static_cast<int>(button);
    EXPECT_TRUE(decision.consumed) << static_cast<int>(button);
    EXPECT_FALSE(decision.viewportChanged) << static_cast<int>(button);
    EXPECT_EQ(zoomed.mode, xtczoom::Mode::Zoom);
    EXPECT_EQ(zoomed.viewport.offsetY, offsetY);
  }

  ViewState normal = makePage(100, 100, 40, 40);
  for (const Button button : {Button::FrontLeft, Button::FrontRight}) {
    const Decision decision = send(normal, pressEdge(button));
    EXPECT_EQ(decision.action, Action::None) << static_cast<int>(button);
    EXPECT_FALSE(decision.consumed) << static_cast<int>(button);
    EXPECT_FALSE(decision.viewportChanged) << static_cast<int>(button);
  }
}

TEST(XtcZoomInput, LongBackAndConfirmExitMode) {
  for (const Button button : {Button::Back, Button::Confirm}) {
    ViewState state;
    enterZoom(state);

    const Decision decision = send(state, longPress(button));

    EXPECT_EQ(decision.action, Action::ExitMode) << static_cast<int>(button);
    EXPECT_TRUE(decision.consumed) << static_cast<int>(button);
    EXPECT_TRUE(decision.viewportChanged) << static_cast<int>(button);
    EXPECT_EQ(state.mode, xtczoom::Mode::Normal) << static_cast<int>(button);
  }
}

TEST(XtcZoomInput, ImageThatFitsDoesNotRequestPanRefresh) {
  // The scaled 10x10 image is smaller than this viewport on both axes.
  ViewState state;
  enterZoom(state, 10, 10, 100, 100);
  const int64_t offsetX = state.viewport.offsetX;
  const int64_t offsetY = state.viewport.offsetY;

  for (const Button button : {Button::Back, Button::Confirm, Button::FrontLeft, Button::FrontRight}) {
    const Decision decision = send(state, shortRelease(button));
    EXPECT_NE(decision.action, Action::None) << static_cast<int>(button);
    EXPECT_TRUE(decision.consumed) << static_cast<int>(button);
    EXPECT_FALSE(decision.viewportChanged) << static_cast<int>(button);
    EXPECT_EQ(state.viewport.offsetX, offsetX);
    EXPECT_EQ(state.viewport.offsetY, offsetY);
  }
}

TEST(XtcZoomInput, EveryNavigationButtonWrapsAndKeepsZoomActive) {
  struct ButtonCase {
    Button button;
    Action action;
    int32_t xs[9];
    int32_t ys[9];
  };
  const ButtonCase cases[] = {
      {Button::Confirm, Action::PanRight, {20, 40, 0, 20, 40, 0, 20, 40, 0}, {0, 0, 20, 20, 20, 40, 40, 40, 0}},
      {Button::Back, Action::PanLeft, {40, 20, 0, 40, 20, 0, 40, 20, 0}, {40, 40, 40, 20, 20, 20, 0, 0, 0}},
      {Button::FrontRight, Action::PanDown, {0, 0, 20, 20, 20, 40, 40, 40, 0}, {20, 40, 0, 20, 40, 0, 20, 40, 0}},
      {Button::FrontLeft, Action::PanUp, {40, 40, 40, 20, 20, 20, 0, 0, 0}, {40, 20, 0, 40, 20, 0, 40, 20, 0}},
  };
  for (const auto& test : cases) {
    ViewState state;
    enterZoom(state, 40, 40, 40, 40);
    for (int step = 0; step < 9; ++step) {
      const Decision decision = send(state, shortRelease(test.button));
      EXPECT_EQ(decision.action, test.action);
      EXPECT_TRUE(decision.consumed);
      EXPECT_TRUE(decision.viewportChanged);
      expectOffsets(state, test.xs[step], test.ys[step]);
      EXPECT_EQ(state.mode, xtczoom::Mode::Zoom);
    }
  }
}

// Forward and backward page turns both keep zoom enabled and restart at the
// top-left corner, including mixed page sizes. Page changes remain
// ReaderActivity's job.
TEST(XtcZoomInput, PageTurnsInBothDirectionsKeepZoomAtTopLeft) {
  ViewState state;
  enterZoom(state);
  expectOffsets(state, 0, 0);

  xtczoom::setPage(state, 20, 30, 40, 40);
  EXPECT_EQ(state.mode, xtczoom::Mode::Zoom);
  expectOffsets(state, 0, 0);

  xtczoom::setPage(state, 100, 100, 40, 40);
  EXPECT_EQ(state.mode, xtczoom::Mode::Zoom);
  expectOffsets(state, 0, 0);
}

// The end-of-book menu replaces the page render, but returning to the last page
// goes through the same page-load path and still has zoom enabled.
TEST(XtcZoomInput, EndOfBookReturnStartsAtTopLeft) {
  ViewState state;
  enterZoom(state);

  xtczoom::setPage(state, 50, 100, 40, 40);

  EXPECT_EQ(state.mode, xtczoom::Mode::Zoom);
  expectOffsets(state, 0, 0);
}

// An orientation/layout change while zoomed recomputes a top-left viewport for
// the new panel geometry instead of keeping an invalid offset.
TEST(XtcZoomInput, LayoutChangeRecomputesViewport) {
  ViewState state;
  enterZoom(state);
  expectOffsets(state, 0, 0);

  xtczoom::setPage(state, 100, 100, 80, 80);

  EXPECT_EQ(state.mode, xtczoom::Mode::Zoom);
  expectOffsets(state, 0, 0);
}

TEST(XtcZoomInput, ResetClearsZoomForReaderOrDocumentExit) {
  ViewState state;
  enterZoom(state);

  xtczoom::reset(state);

  EXPECT_EQ(state.mode, xtczoom::Mode::Normal);
  const Decision decision = send(state, shortRelease(Button::Back));
  EXPECT_EQ(decision.action, Action::None);
  EXPECT_FALSE(decision.consumed);
}

// The seam has no page or progress field: panning only moves offsets and never
// changes the page geometry or page identity owned by ReaderActivity.
TEST(XtcZoomInput, PanChangesOnlyOffsetsNotPageGeometry) {
  ViewState state;
  enterZoom(state);
  const uint16_t imageWidth = state.viewport.imageWidth;
  const uint16_t imageHeight = state.viewport.imageHeight;
  const uint16_t viewportWidth = state.viewport.viewportWidth;
  const uint16_t viewportHeight = state.viewport.viewportHeight;

  for (const Button button : {Button::Back, Button::Confirm, Button::FrontLeft, Button::FrontRight}) {
    const Decision decision = send(state, shortRelease(button));
    EXPECT_NE(decision.action, Action::None) << static_cast<int>(button);
    EXPECT_EQ(state.viewport.imageWidth, imageWidth);
    EXPECT_EQ(state.viewport.imageHeight, imageHeight);
    EXPECT_EQ(state.viewport.viewportWidth, viewportWidth);
    EXPECT_EQ(state.viewport.viewportHeight, viewportHeight);
  }
}

// --- classifyButton: the single source of zoom button ownership -----------------

// Normal-mode Back and Confirm stay with the shared reader: chapter selection
// and back navigation are not owned by zoom.
TEST(XtcZoomInput, ClassifierNormalShortBackAndConfirmAreUnconsumed) {
  const ViewState state = makePage(100, 200, 100, 200);
  const struct {
    Button button;
    ButtonEvent event;
  } cases[] = {
      {Button::Back, shortRelease(Button::Back)},
      {Button::Confirm, shortRelease(Button::Confirm)},
  };

  for (const auto& c : cases) {
    SCOPED_TRACE(static_cast<int>(c.button));
    const ViewState before = state;
    const Decision decision = classify(state, c.event);

    EXPECT_EQ(decision.action, Action::None);
    EXPECT_FALSE(decision.consumed);
    EXPECT_FALSE(decision.viewportChanged);
    expectViewUnchanged(state, before);
  }
}

// Only Confirm enters zoom; normal-mode Back, long or short, remains unowned.
TEST(XtcZoomInput, ClassifierNormalLongConfirmEntersAndLongBackStaysUnowned) {
  const ViewState state = makePage(100, 200, 100, 200);
  const struct {
    Button button;
    ButtonEvent event;
    Action action;
    bool consumed;
  } cases[] = {
      {Button::Confirm, longPress(Button::Confirm), Action::EnterZoom, true},
      // A released long hold whose threshold frame was missed still enters.
      {Button::Confirm, longRelease(Button::Confirm), Action::EnterZoom, true},
      {Button::Back, longPress(Button::Back), Action::None, false},
      {Button::Back, longRelease(Button::Back), Action::None, false},
  };

  for (const auto& c : cases) {
    SCOPED_TRACE(static_cast<int>(c.button));
    const Decision decision = classify(state, c.event);

    EXPECT_EQ(decision.action, c.action);
    EXPECT_EQ(decision.consumed, c.consumed);
    EXPECT_FALSE(decision.viewportChanged);
  }
}

// While zoomed, a long Back or Confirm is owned and exits, including a release
// whose threshold frame was missed.
TEST(XtcZoomInput, ClassifierZoomedLongBackAndConfirmExit) {
  ViewState state;
  enterZoom(state);
  const ViewState before = state;
  const struct {
    Button button;
    ButtonEvent event;
  } cases[] = {
      {Button::Back, longPress(Button::Back)},
      {Button::Confirm, longPress(Button::Confirm)},
      {Button::Back, longRelease(Button::Back)},
      {Button::Confirm, longRelease(Button::Confirm)},
  };

  for (const auto& c : cases) {
    SCOPED_TRACE(static_cast<int>(c.button));
    const Decision decision = classify(state, c.event);

    EXPECT_EQ(decision.action, Action::ExitMode);
    EXPECT_TRUE(decision.consumed);
    EXPECT_FALSE(decision.viewportChanged);
    expectViewUnchanged(state, before);
  }
}

// Zoomed short Back and Confirm pan horizontally on release.
TEST(XtcZoomInput, ClassifierZoomedShortBackAndConfirmPanHorizontally) {
  ViewState state;
  enterZoom(state);
  const ViewState before = state;
  const struct {
    Button button;
    Action action;
  } cases[] = {
      {Button::Back, Action::PanLeft},
      {Button::Confirm, Action::PanRight},
  };

  for (const auto& c : cases) {
    SCOPED_TRACE(static_cast<int>(c.button));
    const Decision decision = classify(state, shortRelease(c.button));

    EXPECT_EQ(decision.action, c.action);
    EXPECT_TRUE(decision.consumed);
    EXPECT_FALSE(decision.viewportChanged);
    expectViewUnchanged(state, before);
  }
}

// Zoom owns the front press (so the default press-to-page-turn cannot leak)
// and pans vertically on its release.
TEST(XtcZoomInput, ClassifierZoomedFrontPressIsOwnedAndReleasePansVertically) {
  ViewState state;
  enterZoom(state);
  const ViewState before = state;
  const struct {
    Button button;
    ButtonEvent event;
    Action action;
    bool consumed;
  } cases[] = {
      {Button::FrontLeft, pressEdge(Button::FrontLeft), Action::None, true},
      {Button::FrontRight, pressEdge(Button::FrontRight), Action::None, true},
      {Button::FrontLeft, shortRelease(Button::FrontLeft), Action::PanUp, true},
      {Button::FrontRight, shortRelease(Button::FrontRight), Action::PanDown, true},
  };

  for (const auto& c : cases) {
    SCOPED_TRACE(static_cast<int>(c.button));
    const Decision decision = classify(state, c.event);

    EXPECT_EQ(decision.action, c.action);
    EXPECT_EQ(decision.consumed, c.consumed);
    EXPECT_FALSE(decision.viewportChanged);
    expectViewUnchanged(state, before);
  }
}

// A pan at the edge is still a zoom-owned control, but applying it must report
// no viewport change so the activity can skip a pointless e-ink refresh.
TEST(XtcZoomInput, ClassifierBoundaryPanIsConsumedWithoutRedraw) {
  // The scaled 10x10 image is smaller than this viewport on both axes.
  ViewState state;
  enterZoom(state, 10, 10, 100, 100);
  const ViewState before = state;

  const struct {
    Button button;
    Action action;
  } cases[] = {
      {Button::Back, Action::PanLeft},
      {Button::Confirm, Action::PanRight},
      {Button::FrontLeft, Action::PanUp},
      {Button::FrontRight, Action::PanDown},
  };

  for (const auto& c : cases) {
    SCOPED_TRACE(static_cast<int>(c.button));
    const ButtonEvent event = shortRelease(c.button);

    const Decision classified = classify(state, event);
    EXPECT_EQ(classified.action, c.action);
    EXPECT_TRUE(classified.consumed);
    EXPECT_FALSE(classified.viewportChanged);
    expectViewUnchanged(state, before);

    const Decision applied = send(state, event);
    EXPECT_EQ(applied.action, c.action);
    EXPECT_TRUE(applied.consumed);
    EXPECT_FALSE(applied.viewportChanged);
    expectViewUnchanged(state, before);
  }
}

// Classification must be pure for every owned edge and for both normal and
// zoomed state: entry, exit, pans and front edges never touch the viewport.
TEST(XtcZoomInput, ClassifierNeverMutatesTheView) {
  const ViewState normal = makePage(100, 200, 100, 200);
  ViewState zoomed;
  enterZoom(zoomed);

  const struct {
    Button button;
    ButtonEvent event;
  } cases[] = {
      {Button::Confirm, longPress(Button::Confirm)},     {Button::Back, longRelease(Button::Back)},
      {Button::Back, shortRelease(Button::Back)},        {Button::Confirm, shortRelease(Button::Confirm)},
      {Button::FrontLeft, pressEdge(Button::FrontLeft)}, {Button::FrontRight, shortRelease(Button::FrontRight)},
  };

  for (const auto& c : cases) {
    SCOPED_TRACE(static_cast<int>(c.button));

    const ViewState normalBefore = normal;
    const Decision normalDecision = classify(normal, c.event);
    EXPECT_FALSE(normalDecision.viewportChanged);
    expectViewUnchanged(normal, normalBefore);

    const ViewState zoomedBefore = zoomed;
    const Decision zoomedDecision = classify(zoomed, c.event);
    EXPECT_FALSE(zoomedDecision.viewportChanged);
    expectViewUnchanged(zoomed, zoomedBefore);
  }
}

TEST(XtcZoomInput, ClassifierUsesExplicitEntryModeAndDefaultsToZoom) {
  const ButtonEvent event = longPress(Button::Confirm);

  const Decision defaultEntry = xtczoom::classifyButton(xtczoom::Mode::Normal, event, kHoldMs);
  EXPECT_EQ(defaultEntry.action, Action::EnterZoom);
  EXPECT_TRUE(defaultEntry.consumed);

  const Decision rotationEntry =
      xtczoom::classifyButton(xtczoom::Mode::Normal, event, kHoldMs, xtczoom::Mode::Rotation);
  EXPECT_EQ(rotationEntry.action, Action::EnterRotation);
  EXPECT_TRUE(rotationEntry.consumed);
}

TEST(XtcZoomInput, ClassifierAllowsOnlyOneActiveModeAndLongGestureExitsIt) {
  const Decision exitZoom = xtczoom::classifyButton(
      xtczoom::Mode::Zoom,
      ButtonEvent{.button = Button::Confirm, .pressed = true, .released = true, .longPress = true, .heldMs = kHoldMs},
      kHoldMs, xtczoom::Mode::Rotation);
  EXPECT_EQ(exitZoom.action, Action::ExitMode);
  EXPECT_TRUE(exitZoom.consumed);

  const Decision exitRotation = xtczoom::classifyButton(xtczoom::Mode::Rotation, longRelease(Button::Back), kHoldMs);
  EXPECT_EQ(exitRotation.action, Action::ExitMode);
  EXPECT_TRUE(exitRotation.consumed);
}

TEST(XtcZoomInput, RotationShortBackAndConfirmToggleLandscapeDirection) {
  for (const Button button : {Button::Back, Button::Confirm}) {
    const Decision decision = xtczoom::classifyButton(xtczoom::Mode::Rotation, shortRelease(button), kHoldMs);
    EXPECT_EQ(decision.action, Action::ToggleRotation) << static_cast<int>(button);
    EXPECT_TRUE(decision.consumed) << static_cast<int>(button);
    EXPECT_FALSE(decision.viewportChanged) << static_cast<int>(button);
  }
}

TEST(XtcZoomInput, RotationEntryToggleAndExitUseOneModeState) {
  ViewState state = makePage(480, 800, 800, 480);

  const Decision entered = xtczoom::handleButton(state, longPress(Button::Confirm), kHoldMs, xtczoom::Mode::Rotation);
  EXPECT_EQ(entered.action, Action::EnterRotation);
  EXPECT_EQ(state.mode, xtczoom::Mode::Rotation);
  EXPECT_EQ(state.rotation, xtczoom::Rotation::CounterClockwise);

  state.viewport.offsetY = 333;
  const Decision inverted = send(state, shortRelease(Button::Confirm));
  EXPECT_EQ(inverted.action, Action::ToggleRotation);
  EXPECT_EQ(state.mode, xtczoom::Mode::Rotation);
  EXPECT_EQ(state.rotation, xtczoom::Rotation::Clockwise);
  EXPECT_EQ(state.viewport.offsetY, 0);

  const Decision restored = send(state, shortRelease(Button::Back));
  EXPECT_EQ(restored.action, Action::ToggleRotation);
  EXPECT_EQ(state.mode, xtczoom::Mode::Rotation);
  EXPECT_EQ(state.rotation, xtczoom::Rotation::CounterClockwise);

  const Decision exited = send(state, longPress(Button::Back));
  EXPECT_EQ(exited.action, Action::ExitMode);
  EXPECT_EQ(state.mode, xtczoom::Mode::Normal);
}

TEST(XtcZoomInput, RotationFrontButtonsPanVerticallyAndNormalBackStaysUnowned) {
  const Decision up = xtczoom::classifyButton(xtczoom::Mode::Rotation, shortRelease(Button::FrontLeft), kHoldMs);
  EXPECT_EQ(up.action, Action::PanUp);
  EXPECT_TRUE(up.consumed);
  const Decision down = xtczoom::classifyButton(xtczoom::Mode::Rotation, shortRelease(Button::FrontRight), kHoldMs);
  EXPECT_EQ(down.action, Action::PanDown);
  EXPECT_TRUE(down.consumed);

  const Decision normalBack = xtczoom::classifyButton(xtczoom::Mode::Normal, shortRelease(Button::Back), kHoldMs);
  EXPECT_EQ(normalBack.action, Action::None);
  EXPECT_FALSE(normalBack.consumed);
}

TEST(XtcZoomInput, RotationHandlerUsesFitWidthAndPreservesPanBoundaryResults) {
  ViewState state;
  state.mode = xtczoom::Mode::Rotation;
  state.viewport = xtczoom::fitWidth(480, 800, 800, 480);

  const Decision firstDown = send(state, shortRelease(Button::FrontRight));
  EXPECT_EQ(firstDown.action, Action::PanDown);
  EXPECT_EQ(firstDown.panResult, xtczoom::PanResult::Moved);
  EXPECT_TRUE(firstDown.consumed);
  EXPECT_TRUE(firstDown.viewportChanged);
  expectOffsets(state, 0, 240);

  EXPECT_EQ(send(state, shortRelease(Button::FrontRight)).panResult, xtczoom::PanResult::Moved);
  expectOffsets(state, 0, 480);
  EXPECT_EQ(send(state, shortRelease(Button::FrontRight)).panResult, xtczoom::PanResult::Moved);
  expectOffsets(state, 0, 720);

  const Decision lastDown = send(state, shortRelease(Button::FrontRight));
  EXPECT_EQ(lastDown.panResult, xtczoom::PanResult::Moved);
  expectOffsets(state, 0, 854);

  const Decision nextPage = send(state, shortRelease(Button::FrontRight));
  EXPECT_EQ(nextPage.panResult, xtczoom::PanResult::NextPage);
  EXPECT_TRUE(nextPage.consumed);
  EXPECT_FALSE(nextPage.viewportChanged);
  expectOffsets(state, 0, 854);

  const Decision firstUp = send(state, shortRelease(Button::FrontLeft));
  EXPECT_EQ(firstUp.action, Action::PanUp);
  EXPECT_EQ(firstUp.panResult, xtczoom::PanResult::Moved);
  expectOffsets(state, 0, 720);

  EXPECT_EQ(send(state, shortRelease(Button::FrontLeft)).panResult, xtczoom::PanResult::Moved);
  expectOffsets(state, 0, 480);
  EXPECT_EQ(send(state, shortRelease(Button::FrontLeft)).panResult, xtczoom::PanResult::Moved);
  expectOffsets(state, 0, 240);
  const Decision top = send(state, shortRelease(Button::FrontLeft));
  EXPECT_EQ(top.panResult, xtczoom::PanResult::Moved);
  expectOffsets(state, 0, 0);

  const Decision previousPage = send(state, shortRelease(Button::FrontLeft));
  EXPECT_EQ(previousPage.panResult, xtczoom::PanResult::PreviousPage);
  EXPECT_TRUE(previousPage.consumed);
  EXPECT_FALSE(previousPage.viewportChanged);
  expectOffsets(state, 0, 0);
}
