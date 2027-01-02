#include <gtest/gtest.h>

#include "SerialCommand.h"
#include "SerialLineBuffer.h"

namespace {

using namespace serial_command;

TEST(SerialCommand, TheNameEndsAtASpaceOrColon) {
  auto cmd = split("PING");
  EXPECT_EQ(cmd.name, "PING");
  EXPECT_EQ(cmd.arg, "");

  cmd = split("TAP 0.5 0.25 100");
  EXPECT_EQ(cmd.name, "TAP");
  EXPECT_EQ(cmd.arg, "0.5 0.25 100");

  cmd = split("OPEN /a:b.epub");
  EXPECT_EQ(cmd.name, "OPEN");
  EXPECT_EQ(cmd.arg, "/a:b.epub");

  cmd = split("");
  EXPECT_EQ(cmd.name, "");
  EXPECT_EQ(cmd.arg, "");
}

TEST(SerialCommand, AnArgumentAfterAColonKeepsItsLeadingSpaces) {
  const auto cmd = split("WIFI: my net:pass word\r");
  EXPECT_EQ(cmd.name, "WIFI");  // so a refusal never echoes the password
  EXPECT_EQ(cmd.arg, " my net:pass word");
}

TEST(SerialCommand, TerminalLineEndingsAndPaddingAreIgnored) {
  EXPECT_EQ(split("PING\r").name, "PING");
  EXPECT_EQ(split("  STATE  \r\n").name, "STATE");
  EXPECT_EQ(split("  STATE  \r\n").arg, "");
  EXPECT_EQ(split("CLICK   CONFIRM\r").arg, "CONFIRM");
}

TEST(SerialCommand, ClickNamesEachRemoteButton) {
  RemoteButton button = RemoteButton::None;
  EXPECT_TRUE(parseClick("CONFIRM", button));
  EXPECT_EQ(button, RemoteButton::Confirm);
  EXPECT_TRUE(parseClick("BACK", button));
  EXPECT_EQ(button, RemoteButton::Back);
  EXPECT_TRUE(parseClick("NEXT", button));
  EXPECT_EQ(button, RemoteButton::Next);
  EXPECT_TRUE(parseClick("PREV", button));
  EXPECT_EQ(button, RemoteButton::Previous);

  EXPECT_FALSE(parseClick("", button));
  EXPECT_FALSE(parseClick("confirm", button));
  EXPECT_FALSE(parseClick("UP", button));
}

TEST(SerialCommand, TurnTakesADirectionAndOptionalChapter) {
  bool forward = false;
  bool chapter = true;
  EXPECT_TRUE(parseTurn("NEXT", forward, chapter));
  EXPECT_TRUE(forward);
  EXPECT_FALSE(chapter);

  EXPECT_TRUE(parseTurn("PREV  CHAPTER", forward, chapter));
  EXPECT_FALSE(forward);
  EXPECT_TRUE(chapter);

  EXPECT_FALSE(parseTurn("", forward, chapter));
  EXPECT_FALSE(parseTurn("CHAPTER", forward, chapter));
  EXPECT_FALSE(parseTurn("NEXT PAGE", forward, chapter));
}

TEST(SerialCommand, OpenKeepsThePathWholeAndAcceptsCold) {
  std::string_view path;
  bool cold = true;
  EXPECT_TRUE(parseOpen("/Books/A Long Title.epub", path, cold));
  EXPECT_FALSE(cold);
  EXPECT_EQ(path, "/Books/A Long Title.epub");

  EXPECT_TRUE(parseOpen("COLD  /a.epub", path, cold));
  EXPECT_TRUE(cold);
  EXPECT_EQ(path, "/a.epub");
}

TEST(SerialCommand, OpenNeedsAnAbsolutePath) {
  std::string_view path;
  bool cold = false;
  EXPECT_FALSE(parseOpen("", path, cold));
  EXPECT_FALSE(parseOpen("COLD", path, cold));
  EXPECT_FALSE(parseOpen("a.epub", path, cold));
  // A relative path that happens to start with the keyword is still relative.
  EXPECT_FALSE(parseOpen("COLDbook.epub", path, cold));
}

TEST(SerialCommand, RestartTargets) {
  SerialRestartTarget target = SerialRestartTarget::Reader;
  EXPECT_TRUE(parseRestart("", target));
  EXPECT_EQ(target, SerialRestartTarget::Boot);
  EXPECT_TRUE(parseRestart("HOME", target));
  EXPECT_EQ(target, SerialRestartTarget::Home);
  EXPECT_TRUE(parseRestart("READER", target));
  EXPECT_EQ(target, SerialRestartTarget::Reader);
  EXPECT_FALSE(parseRestart("NOW", target));
}

bool feedAll(SerialLineBuffer<16>& buffer, std::string_view bytes) {
  bool ended = false;
  for (const char byte : bytes) ended = buffer.feed(byte);
  return ended;
}

TEST(SerialLineBuffer, ALineEndsOnlyAtItsLineEnding) {
  SerialLineBuffer<16> buffer;
  EXPECT_FALSE(feedAll(buffer, "CMD:PI"));
  EXPECT_FALSE(feedAll(buffer, "NG"));
  EXPECT_TRUE(feedAll(buffer, "\n"));
  EXPECT_EQ(buffer.line(), "CMD:PING");
  EXPECT_FALSE(buffer.overflowed());
}

TEST(SerialLineBuffer, TheNextLineStartsClean) {
  SerialLineBuffer<16> buffer;
  ASSERT_TRUE(feedAll(buffer, "CMD:STATE\r"));  // some terminals send CR alone
  EXPECT_EQ(buffer.line(), "CMD:STATE");
  ASSERT_TRUE(feedAll(buffer, "\n"));  // the LF of a CRLF ends an empty line
  EXPECT_EQ(buffer.line(), "");
  ASSERT_TRUE(feedAll(buffer, "CMD:HOME\n"));
  EXPECT_EQ(buffer.line(), "CMD:HOME");
  ASSERT_TRUE(feedAll(buffer, "\n"));
  EXPECT_EQ(buffer.line(), "");
}

TEST(SerialLineBuffer, ALongLineKeepsItsStartAndIsFlagged) {
  SerialLineBuffer<16> buffer;
  ASSERT_TRUE(feedAll(buffer, "CMD:OPEN /a/very/long/path.epub\n"));
  EXPECT_TRUE(buffer.overflowed());
  EXPECT_EQ(buffer.line(), "CMD:OPEN /a/very");
  EXPECT_EQ(split(buffer.line().substr(4)).name, "OPEN");

  ASSERT_TRUE(feedAll(buffer, "CMD:PING\n"));
  EXPECT_FALSE(buffer.overflowed());
  EXPECT_EQ(buffer.line(), "CMD:PING");
}

}  // namespace
