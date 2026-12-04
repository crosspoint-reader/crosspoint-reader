#include <gtest/gtest.h>

#include "ReaderSession.h"
#include "XtcZoomBuild.h"

template <typename Session>
constexpr bool HAS_ZOOM_ACCOUNTING = requires(Session& session) {
  session.onRenderComplete(0, 0, 0, 0);
  session.restartDwell(0, 0);
  session.cancelPendingTurn();
};

TEST(ReaderSessionProfile, ZoomAccountingExistsOnlyOnSupportedBuilds) {
  EXPECT_EQ(HAS_ZOOM_ACCOUNTING<ReaderSession>, XTC_ZOOM_SUPPORTED != 0);
}
