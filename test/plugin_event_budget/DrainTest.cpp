#include <HalStorage.h>
#include <SecureHttpClient.h>
#include <gtest/gtest.h>

#include <string>
#include <string_view>
#include <vector>

#include "util/PluginEvents.h"
#include "util/PluginHttp.h"
#include "util/PluginLocations.h"

uint32_t millis() { return freeink::fakeNow; }
void sleepImageChanged(const char*) {}
namespace library {
bool isLibraryBookFile(std::string_view) { return false; }
bool markLibraryIndexDirty() { return true; }
}  // namespace library
namespace PluginLocations {
std::vector<Entry> entries;
std::vector<Entry> scanPlugins() { return entries; }
std::string findPluginDir(const char*) { return {}; }
}  // namespace PluginLocations

namespace {

using freeink::SecureHttpClient;

const std::string line = R"({"e":"sleep.enter","id":"stable-1","ts":1,"vars":{}})"
                         "\n";
const std::string second = R"({"e":"sleep.enter","id":"stable-2","ts":2,"vars":{}})"
                           "\n";
const std::string manifest = R"({"events":{"sleep.enter":{"request":{"url":"https://example.test/frame"}}}})";
const std::string grant =
    R"({"token":{"file":"token.json"},"auth":{"type":"password","request":{"url":"https://example.test/auth"}},"events":{"sleep.enter":{"request":{"url":"https://example.test/frame"}}}})";
const std::string download =
    R"({"events":{"sleep.enter":{"download":{"url":"https://example.test/frame","dest":"/frame.dat"}}}})";

void setup(const std::vector<std::string>& names, const std::string& deviceJson, const std::string& outbox) {
  Storage.files.clear();
  PluginLocations::entries.clear();
  freeink::fakeNow = 0;
  SecureHttpClient::sends = 0;
  SecureHttpClient::sent.clear();
  SecureHttpClient::beginDelayMs = 0;
  SecureHttpClient::aborted = false;
  for (const auto& name : names) {
    const std::string dir = "/plugins/" + name;
    PluginLocations::entries.push_back({name, dir, false, true, false});
    Storage.files[dir + "/device.json"] = deviceJson;
    Storage.files[dir + "/events.jsonl"] = outbox;
  }
  pluginevents::refreshSubscriptions();
}

TEST(PluginDrainBudget, FailedAttemptCountsAndKeepsQueue) {
  setup({"a", "b"}, manifest, line + line);
  SecureHttpClient::replies = {{500, "", 1000}, {200, "", 1000}, {200, "", 1000}};
  pluginevents::drain(nullptr, 4, {3, 5000});
  EXPECT_EQ(SecureHttpClient::sends, 3u);
  EXPECT_EQ(Storage.files["/plugins/a/events.jsonl"], line + line);
  EXPECT_FALSE(Storage.exists("/plugins/b/events.jsonl"));
}

TEST(PluginDrainBudget, AttemptCapStopsLaterPlugins) {
  setup({"a", "b"}, manifest, line + line + line);
  SecureHttpClient::replies = {{200, "", 1000}, {200, "", 1000}, {200, "", 1000}, {200, "", 1000}};
  pluginevents::drain(nullptr, 4, {3, 5000});
  EXPECT_EQ(SecureHttpClient::sends, 3u);
  EXPECT_FALSE(Storage.exists("/plugins/a/events.jsonl"));
  EXPECT_EQ(Storage.files["/plugins/b/events.jsonl"], line + line + line);
}

TEST(PluginDrainBudget, AuthMintAndRetryUseSlots) {
  setup({"a"}, grant, line + second);
  Storage.files["/plugins/a/token.json"] = R"({"token":"old"})";
  SecureHttpClient::replies = {
      {401, "", 1000}, {200, R"({"access_token":"new"})", 1000}, {200, "", 1000}, {200, "", 1000}};
  pluginevents::drain(nullptr, 4, {3, 5000});
  EXPECT_EQ(SecureHttpClient::sends, 3u);
  EXPECT_EQ(Storage.files["/plugins/a/events.jsonl"], second);
  EXPECT_EQ(Storage.files["/plugins/a/token.json"], R"({"token":"new"})");
}

TEST(PluginDrainBudget, DeadlineDuringResponseStopsAuthAndRetry) {
  setup({"a"}, grant, line);
  SecureHttpClient::replies = {{401, "", 5000}, {200, "", 0}};
  pluginevents::drain(nullptr, 4, {3, 5000});
  EXPECT_EQ(SecureHttpClient::sends, 1u);
  EXPECT_EQ(Storage.files["/plugins/a/events.jsonl"], line);
}

TEST(PluginDrainBudget, AttemptLimitWithoutDeadline) {
  setup({"a"}, manifest, line + line + line);
  SecureHttpClient::replies = {{200, "", 1000}, {200, "", 1000}, {200, "", 1000}};
  pluginevents::drain(nullptr, 4, {2, 0});
  EXPECT_EQ(SecureHttpClient::sends, 2u);
  EXPECT_EQ(Storage.files["/plugins/a/events.jsonl"], line);
}

TEST(PluginDrainBudget, DeadlineWithoutAttemptLimit) {
  setup({"a"}, manifest, line + line + line);
  SecureHttpClient::replies = {{200, "", 2000}, {200, "", 3000}, {200, "", 0}};
  pluginevents::drain(nullptr, 4, {0, 5000});
  EXPECT_EQ(SecureHttpClient::sends, 2u);
  EXPECT_EQ(Storage.files["/plugins/a/events.jsonl"], line + line);
}

TEST(PluginDrainBudget, DefaultLimitsKeepOnlyLineCap) {
  setup({"a"}, manifest, line + line + line);
  SecureHttpClient::replies = {{200, "", 6000}, {200, "", 6000}, {200, "", 6000}};
  pluginevents::drain(nullptr, 4);
  EXPECT_EQ(SecureHttpClient::sends, 3u);
  EXPECT_FALSE(Storage.exists("/plugins/a/events.jsonl"));
}

TEST(PluginDrainBudget, FailureKeepsOrder) {
  setup({"a"}, manifest, line + second + line);
  SecureHttpClient::replies = {{200, "", 1}, {500, "", 1}};
  pluginevents::drain(nullptr, 4, {4, 5000});
  EXPECT_EQ(SecureHttpClient::sends, 2u);
  EXPECT_EQ(Storage.files["/plugins/a/events.jsonl"], second + line);
}

TEST(PluginDrainBudget, TransportFailureCostsSlot) {
  setup({"a", "b"}, manifest, line + second);
  SecureHttpClient::replies = {{-1, "", 0}, {200, "", 0}};
  pluginevents::drain(nullptr, 4, {1, 5000});
  EXPECT_EQ(SecureHttpClient::sends, 1u);
  EXPECT_EQ(Storage.files["/plugins/a/events.jsonl"], line + second);
  EXPECT_EQ(Storage.files["/plugins/b/events.jsonl"], line + second);
}

TEST(PluginDrainBudget, DeadlineDuringMintKeepsOldToken) {
  setup({"a"}, grant, line);
  Storage.files["/plugins/a/token.json"] = R"({"token":"old"})";
  SecureHttpClient::replies = {{401, "", 1000}, {200, R"({"access_token":"new"})", 4000}, {200, "", 0}};
  pluginevents::drain(nullptr, 4, {4, 5000});
  EXPECT_EQ(SecureHttpClient::sends, 2u);
  EXPECT_EQ(Storage.files["/plugins/a/events.jsonl"], line);
  EXPECT_EQ(Storage.files["/plugins/a/token.json"], R"({"token":"old"})");
}

TEST(PluginDrainBudget, AuthNeedsFreeSlots) {
  for (const size_t limit : {1, 2}) {
    setup({"a"}, grant, line);
    SecureHttpClient::replies = {{403, "", 1}, {200, R"({"access_token":"new"})", 1}, {200, "", 1}};
    pluginevents::drain(nullptr, 4, {limit, 5000});
    EXPECT_EQ(SecureHttpClient::sends, limit);
    EXPECT_EQ(Storage.files["/plugins/a/events.jsonl"], line);
  }
}

TEST(PluginDrainBudget, FailedMintStopsRetry) {
  setup({"a"}, grant, line);
  SecureHttpClient::replies = {{401, "", 1}, {500, "", 1}, {200, "", 1}};
  pluginevents::drain(nullptr, 4, {4, 5000});
  EXPECT_EQ(SecureHttpClient::sends, 2u);
  EXPECT_EQ(Storage.files["/plugins/a/events.jsonl"], line);
}

// The server may have acted on a request whose response was lost; the replay
// must carry the same event ID so the server can deduplicate.
TEST(PluginDrainBudget, ReplayAfterLostResponseKeepsId) {
  const std::string echo =
      R"({"events":{"sleep.enter":{"request":{"url":"https://example.test/{event.id}","body":"{event.id}"}}}})";
  setup({"a"}, echo, line);
  SecureHttpClient::replies = {{-1, "", 1}};
  pluginevents::drain(nullptr, 4, {4, 5000});
  EXPECT_EQ(Storage.files["/plugins/a/events.jsonl"], line);
  SecureHttpClient::replies.push_back({200, "", 1});
  pluginevents::drain(nullptr, 4, {4, 5000});
  ASSERT_EQ(SecureHttpClient::sent.size(), 2u);
  EXPECT_EQ(SecureHttpClient::sent[0].url, "https://example.test/stable-1");
  EXPECT_EQ(SecureHttpClient::sent[1].body, SecureHttpClient::sent[0].body);
  EXPECT_FALSE(Storage.exists("/plugins/a/events.jsonl"));
}

TEST(PluginDrainBudget, CancelDuringDownloadKeepsPreviousFile) {
  setup({"a"}, download, line);
  Storage.files["/frame.dat"] = "previous bytes";
  SecureHttpClient::replies = {{200, "partial replacement", 5000}};
  pluginevents::drain(nullptr, 4, {4, 5000});
  EXPECT_EQ(Storage.files["/frame.dat"], "previous bytes");
  EXPECT_FALSE(Storage.exists("/frame.dat.part"));
  EXPECT_FALSE(Storage.exists("/frame.dat.bak"));
  EXPECT_EQ(Storage.files["/plugins/a/events.jsonl"], line);
}

TEST(PluginDrainBudget, CancelDuringResponseBodyKeepsQueue) {
  setup({"a"}, manifest, line);
  SecureHttpClient::replies = {{200, "acknowledged", 5000}};
  pluginevents::drain(nullptr, 4, {4, 5000});
  EXPECT_EQ(SecureHttpClient::sends, 1u);
  EXPECT_EQ(Storage.files["/plugins/a/events.jsonl"], line);
}

TEST(PluginDrainBudget, CompletedDownloadIsKeptAfterDeadline) {
  setup({"a"}, download, line);
  Storage.files["/frame.dat"] = "previous bytes";
  SecureHttpClient::replies = {{200, "replacement", 1, 5000, false}};
  pluginevents::drain(nullptr, 4, {4, 5000});
  EXPECT_EQ(Storage.files["/frame.dat"], "replacement");
  EXPECT_FALSE(Storage.exists("/frame.dat.part"));
  EXPECT_FALSE(Storage.exists("/plugins/a/events.jsonl"));
}

TEST(PluginDrainBudget, CompletedRequestIsKeptAfterDeadline) {
  setup({"a"}, manifest, line + second);
  SecureHttpClient::replies = {{200, "", 1, 5000, false}, {200, "", 1}};
  pluginevents::drain(nullptr, 4, {4, 5000});
  EXPECT_EQ(SecureHttpClient::sends, 1u);
  EXPECT_EQ(Storage.files["/plugins/a/events.jsonl"], second);
}

TEST(PluginDrainBudget, DownloadOnLastSlotCommits) {
  setup({"a"}, download, line);
  Storage.files["/frame.dat"] = "previous bytes";
  SecureHttpClient::replies = {{200, "replacement", 1}};
  pluginevents::drain(nullptr, 4, {1, 5000});
  EXPECT_EQ(Storage.files["/frame.dat"], "replacement");
  EXPECT_FALSE(Storage.exists("/plugins/a/events.jsonl"));
}

TEST(PluginDrainBudget, LineCapIndependentOfAttempts) {
  setup({"a"}, manifest, line + second);
  SecureHttpClient::replies = {{200, "", 1}, {200, "", 1}};
  pluginevents::drain(nullptr, 1);
  EXPECT_EQ(SecureHttpClient::sends, 1u);
  EXPECT_EQ(Storage.files["/plugins/a/events.jsonl"], second);
}

TEST(PluginDrainBudget, ElapsedTimeSurvivesMillisWrap) {
  setup({"a"}, manifest, line + second);
  freeink::fakeNow = UINT32_MAX - 1000;
  SecureHttpClient::replies = {{200, "", 4000}, {200, "", 1000}};
  pluginevents::drain(nullptr, 4, {0, 5000});
  EXPECT_EQ(SecureHttpClient::sends, 2u);
  EXPECT_EQ(Storage.files["/plugins/a/events.jsonl"], second);
}

TEST(PluginHttpAbort, CancelBeforeSendStartsNoTransport) {
  setup({}, manifest, "");
  String response;
  const pluginhttp::Headers headers;
  EXPECT_EQ(pluginhttp::request(nullptr, "https://example.test/", "GET", "", headers, response, 1024, nullptr,
                                [] { return true; }),
            -1);
  EXPECT_EQ(pluginhttp::requestToFile(nullptr, "https://example.test/", "GET", "", headers, "/new.part", 1024,
                                      [] { return true; }),
            -1);
  SecureHttpClient::beginDelayMs = 5000;
  EXPECT_EQ(pluginhttp::request(nullptr, "https://example.test/", "GET", "", headers, response, 1024, nullptr,
                                [] { return freeink::fakeNow >= 5000; }),
            -1);
  freeink::fakeNow = 0;
  EXPECT_EQ(pluginhttp::requestToFile(nullptr, "https://example.test/", "GET", "", headers, "/new.part", 1024,
                                      [] { return freeink::fakeNow >= 5000; }),
            -1);
  EXPECT_EQ(SecureHttpClient::sends, 0u);
  EXPECT_FALSE(Storage.exists("/new.part"));
}

}  // namespace
