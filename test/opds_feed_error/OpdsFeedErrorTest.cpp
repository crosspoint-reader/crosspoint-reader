#include <gtest/gtest.h>

#include "OpdsFeedError.h"
#include "OpdsTruncationNotice.h"

namespace {

TEST(OpdsFeedError, NoResponseIsUnreachable) {
  EXPECT_EQ(classifyFeedFailure(0), OpdsFeedError::Unreachable);
  EXPECT_EQ(classifyFeedFailure(-1), OpdsFeedError::Unreachable);
}

TEST(OpdsFeedError, OnlyUnauthorizedAsksForCredentials) {
  EXPECT_EQ(classifyFeedFailure(401), OpdsFeedError::Unauthorized);
  // A 403 is often a WAF or Cloudflare block, not a wrong password.
  EXPECT_EQ(classifyFeedFailure(403), OpdsFeedError::Other);
}

TEST(OpdsFeedError, UnauthorizedAfterRedirectIsNotAWrongPassword) {
  // The credentials were withheld from the redirected origin, so say so.
  EXPECT_EQ(classifyFeedFailure(401, true), OpdsFeedError::Redirected);
  EXPECT_EQ(classifyFeedFailure(401, false), OpdsFeedError::Unauthorized);
}

TEST(OpdsFeedError, RedirectOnlyChangesTheUnauthorizedMessage) {
  EXPECT_EQ(classifyFeedFailure(530, true), OpdsFeedError::ServerError);
  EXPECT_EQ(classifyFeedFailure(404, true), OpdsFeedError::Other);
  EXPECT_EQ(classifyFeedFailure(0, true), OpdsFeedError::Unreachable);
}

TEST(OpdsFeedError, EveryFiveHundredIsAServerError) {
  EXPECT_EQ(classifyFeedFailure(500), OpdsFeedError::ServerError);
  EXPECT_EQ(classifyFeedFailure(502), OpdsFeedError::ServerError);
  // Cloudflare answers 530 (error 1033) when the tunnel behind a host is down.
  EXPECT_EQ(classifyFeedFailure(530), OpdsFeedError::ServerError);
  EXPECT_EQ(classifyFeedFailure(599), OpdsFeedError::ServerError);
}

TEST(OpdsFeedError, OtherStatusesKeepTheGenericMessage) {
  EXPECT_EQ(classifyFeedFailure(200), OpdsFeedError::Other);  // body cut short after a good status line
  EXPECT_EQ(classifyFeedFailure(301), OpdsFeedError::Other);
  EXPECT_EQ(classifyFeedFailure(400), OpdsFeedError::Other);
  EXPECT_EQ(classifyFeedFailure(404), OpdsFeedError::Other);
  EXPECT_EQ(classifyFeedFailure(499), OpdsFeedError::Other);
}

TEST(OpdsTruncationNotice, ShowsCountOrGenericNoticeAndClearsOnRelease) {
  constexpr auto format = "Showing first %u of %u feed entries";
  constexpr auto generic = "Feed reached the display limit";
  char text[80];
  OpdsTruncationNotice notice{true, 62, 77};
  EXPECT_STREQ(notice.text(text, sizeof(text), format, generic), "Showing first 62 of 77 feed entries");
  EXPECT_STREQ(notice.text(text, 8, format, generic), generic);
  notice = {true, 62, 0};
  EXPECT_STREQ(notice.text(text, sizeof(text), format, generic), generic);
  notice = {false, 62, 77};
  EXPECT_EQ(notice.text(text, sizeof(text), format, generic), nullptr);
  notice = {true, 62, 77};
  notice.clear();
  EXPECT_EQ(notice.text(text, sizeof(text), format, generic), nullptr);
}

}  // namespace
