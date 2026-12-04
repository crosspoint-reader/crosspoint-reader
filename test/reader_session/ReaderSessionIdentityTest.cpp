// XTC page-identity contract for ReaderSession.
//
// Expected seam:
//   void ReaderSession::onRenderComplete(uint32_t monotonicMs, int64_t epoch,
//                                       int progressBp, uint32_t pageIdentity);
//
// The shared, identity-free onRenderComplete(monotonicMs, epoch, progressBp)
// entry point keeps the original EPUB behavior: every completed render starts
// a fresh dwell anchor. XTC passes the actual page index through the identity
// overload so a zoom-only redraw of the same page preserves the dwell anchor,
// while two different pages with the same rounded progress still count as two
// separate dwells.
#include <gtest/gtest.h>

#include "ReaderSession.h"

namespace {

// A zoom or pan redraw of the same page must not move the dwell anchor,
// otherwise the time spent reading that page before entering zoom is lost.
TEST(ReaderSessionIdentity, SamePageRedrawKeepsDwellAnchor) {
  ReaderSession session;
  session.onRenderComplete(0, 100, 500, 5);      // page 5 rendered at t=0
  session.onRenderComplete(60000, 160, 500, 5);  // zoom-only redraw of page 5
  session.noteTurn(true, true);                  // forward turn at t=65s
  session.onRenderComplete(65100, 165, 600, 6);  // page 6 rendered

  EXPECT_EQ(session.startTime(), 100);
  EXPECT_EQ(session.durationSeconds(), 65u);
  EXPECT_EQ(session.endTime(), 165);
  EXPECT_EQ(session.startProgressBp(), 500);
  EXPECT_EQ(session.endProgressBp(), 600);
  EXPECT_TRUE(session.isEmitWorthy());
}

// Two distinct XTC pages can share the same rounded percentage (for example
// pages 5 and 6 of a 1000-page book are both 0%). Actual page identity keeps
// the two dwells separate instead of folding them into one.
TEST(ReaderSessionIdentity, DistinctPageIdentitiesWithEqualRoundedProgressCountSeparately) {
  ReaderSession session;
  session.onRenderComplete(0, 100, 0, 5);     // page 5, rounded progress 0%
  session.onRenderComplete(2000, 102, 0, 5);  // zoom-only redraw
  session.noteTurn(true, true);
  session.onRenderComplete(7000, 107, 0, 6);  // page 6, same rounded progress
  session.onRenderComplete(9000, 109, 0, 6);  // zoom-only redraw
  session.noteTurn(true, true);
  session.onRenderComplete(14000, 114, 0, 7);  // page 7, same rounded progress

  EXPECT_EQ(session.durationSeconds(), 14u);
  EXPECT_EQ(session.startProgressBp(), 0);
  EXPECT_EQ(session.endProgressBp(), 0);
  EXPECT_TRUE(session.isEmitWorthy());
}

TEST(ReaderSessionIdentity, ForwardNavigationToSameRenderedIdentityCommitsDwellOnlyOnce) {
  ReaderSession session;
  session.onRenderComplete(0, 100, 500, 5);
  session.cancelPendingTurn();   // Remote Back, before rendering page 4.
  session.noteTurn(true, true);  // Local Forward returns to page 5 before rendering.
  session.onRenderComplete(10000, 110, 500, 5);
  EXPECT_EQ(session.durationSeconds(), 10u);
  session.noteTurn(true, true);
  session.onRenderComplete(15000, 115, 600, 6);
  EXPECT_EQ(session.durationSeconds(), 15u);
}

// A chapter return restarts the pending dwell: uncommitted reading before the
// menu is discarded, but totals from already completed turns stay committed.
TEST(ReaderSessionIdentity, RestartDropsUncommittedDwellButKeepsCommittedTotals) {
  ReaderSession session;
  session.onRenderComplete(0, 100, 500, 5);  // page 5 rendered at t=0
  session.noteTurn(true, true);
  session.onRenderComplete(10000, 110, 600, 6);  // page 6 render commits 10s

  session.restartDwell(50000, 150);  // chapter return after an uncommitted pause
  session.noteTurn(true, true);
  session.onRenderComplete(60000, 160, 700, 7);  // page 7 render adds 10s

  EXPECT_EQ(session.startTime(), 100);
  EXPECT_EQ(session.durationSeconds(), 20u);
  EXPECT_EQ(session.endTime(), 120);
  EXPECT_EQ(session.startProgressBp(), 500);
  EXPECT_EQ(session.endProgressBp(), 700);
}

// With no committed turn yet, a chapter return starts the first counted dwell
// at the trusted menu-close epoch, not at the earlier uncommitted render.
TEST(ReaderSessionIdentity, RestartStartsFirstDwellAtTrustedMenuClose) {
  ReaderSession session;
  session.onRenderComplete(0, 100, 500, 5);
  session.restartDwell(50000, 150);
  session.noteTurn(true, true);
  session.onRenderComplete(60000, 160, 600, 6);

  EXPECT_EQ(session.startTime(), 150);
  EXPECT_EQ(session.durationSeconds(), 10u);
  EXPECT_EQ(session.endTime(), 160);
}

// Reset must forget the previous page identity; otherwise the first render of
// a new reading session could be mistaken for a same-page redraw.
TEST(ReaderSessionIdentity, ResetClearsPreviousPageIdentity) {
  ReaderSession session;
  session.onRenderComplete(0, 100, 500, 5);
  session.reset();
  session.onRenderComplete(5000, 105, 600, 5);  // same identity as before reset
  session.noteTurn(true, true);
  session.onRenderComplete(10000, 110, 700, 6);

  EXPECT_EQ(session.durationSeconds(), 5u);
  EXPECT_EQ(session.startTime(), 105);
}

// The shared, identity-free entry point keeps the original EPUB semantics:
// every completed render starts a fresh dwell anchor. XTC opts into identity
// explicitly; EPUB is not asked to change.
TEST(ReaderSessionIdentity, LegacyRenderCompleteKeepsOriginalPerRenderAnchor) {
  ReaderSession session;
  session.onRenderComplete(0, 100, 500);
  session.onRenderComplete(60000, 160, 500);  // repeated redraw with no identity
  session.noteTurn(true, true);
  session.onRenderComplete(65100, 165, 600);

  EXPECT_EQ(session.durationSeconds(), 5u);
}

}  // namespace
