#include <ArduinoJson.h>
#include <gtest/gtest.h>

#include <string>

#include "network/ChunkedReply.h"

// Compared as text: ArduinoJson also parses raw control characters, so a round trip would hide them.
TEST(ChunkedReply, EscapesControlCharacters) {
  WebServer server;
  ChunkedReply reply(server);
  ASSERT_TRUE(reply.begin());
  JsonDocument doc;
  doc["name"] = "a\x01\x1f\n\"\\z";
  serializeJson(doc, reply);
  reply.end();
  EXPECT_EQ(server.body, R"({"name":"a\u0001\u001f\n\"\\z"})");
}
