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
  stubWriteRoom = SIZE_MAX;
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

// reader.progress: plugin a wants each chapter of its books, plugin b every 10
// points of its own. Only b's book is open.
void setupProgress() {
  setup({"a", "b"}, R"({"events":{"reader.progress":{"app":"app.bin","mode":"launch","require_meta":"a"}}})", "");
  Storage.files["/plugins/b/device.json"] =
      R"({"events":{"reader.progress":{"app":"app.bin","mode":"launch","every":10,"require_meta":"b"}}})";
  Storage.files["/plugins/a/app.bin"] = "a";
  Storage.files["/plugins/b/app.bin"] = "b";
  Storage.files["/books/b.epub.meta.json"] = R"({"b":"7"})";
  pluginevents::refreshSubscriptions();
}

// The book opens at its start and is read on to `progressBp`, past b's 10-point mark.
void readOn(const char* book, const int progressBp = 2000) {
  pluginevents::progressInterval(book);
  pluginevents::progressDue(0, 0, 0);
  ASSERT_TRUE(pluginevents::progressDue(0, 5, progressBp));
}

TEST(PluginEventProgress, PaceComesFromTheBooksOwnHandlers) {
  setupProgress();
  EXPECT_EQ(pluginevents::progressInterval("/books/b.epub"), 10);
  // A book both take: each chapter wins.
  Storage.files["/books/ab.epub.meta.json"] = R"({"a":"1","b":"2"})";
  EXPECT_EQ(pluginevents::progressInterval("/books/ab.epub"), 0);
  // Neither plugin's book.
  EXPECT_EQ(pluginevents::progressInterval("/books/other.epub"), -1);
}

TEST(PluginEventProgress, RetryQueuesTheSameEvent) {
  setupProgress();
  readOn("/books/b.epub");
  const pluginevents::BackgroundLaunch launch = pluginevents::appForProgress("/books/b.epub", "20", "21");
  EXPECT_EQ(launch.app, "/plugins/b/app.bin");
  const std::string first = Storage.files[launch.outbox];
  ASSERT_FALSE(first.empty());
  EXPECT_EQ(first, launch.line);
  const auto id = [](const std::string& line) {
    const size_t at = line.find("\"id\":\"") + 6;
    return line.substr(at, line.find('"', at) - at);
  };
  ASSERT_TRUE(launch.requeue());
  const std::string both = Storage.files[launch.outbox];
  ASSERT_EQ(both.size() > first.size(), true);
  const std::string again = both.substr(first.size());
  EXPECT_EQ(id(again), id(first));  // the app tells a retry by its id
  EXPECT_NE(again.find("\"percent\":\"20\""), std::string::npos);
  // a's queue got nothing: the book is not one of its.
  EXPECT_TRUE(Storage.files["/plugins/a/app-events.jsonl"].empty());
}

TEST(PluginEventProgress, ShortRetryAppendLeavesNoTornLine) {
  setupProgress();
  readOn("/books/b.epub");
  const pluginevents::BackgroundLaunch launch = pluginevents::appForProgress("/books/b.epub", "20", "21");
  ASSERT_EQ(launch.app, "/plugins/b/app.bin");
  const std::string first = Storage.files[launch.outbox];
  // The card fills part way through the retry's line.
  stubWriteRoom = 10;
  EXPECT_FALSE(launch.requeue());
  EXPECT_EQ(Storage.files[launch.outbox], first);
  // Room again: the next line starts on a line of its own.
  stubWriteRoom = SIZE_MAX;
  ASSERT_TRUE(launch.requeue());
  const std::string both = Storage.files[launch.outbox];
  ASSERT_GT(both.size(), first.size());
  EXPECT_EQ(both.compare(0, first.size(), first), 0);
  EXPECT_EQ(both.substr(first.size()).find('\n'), both.size() - first.size() - 1);
}

TEST(PluginEventProgress, EachHandlerKeepsItsOwnPace) {
  setupProgress();
  Storage.files["/books/ab.epub.meta.json"] = R"({"a":"1","b":"2"})";
  EXPECT_EQ(pluginevents::progressInterval("/books/ab.epub"), 0);
  EXPECT_FALSE(pluginevents::progressDue(0, 0, 0));  // where it opened
  // A new chapter, 5 points on: only a, which wants chapters, is told.
  ASSERT_TRUE(pluginevents::progressDue(1, 1, 500));
  EXPECT_EQ(pluginevents::callerApp(pluginevents::Event::ReaderProgress, "/books/ab.epub"), "/plugins/a/app.bin");
  EXPECT_EQ(pluginevents::appForProgress("/books/ab.epub", "5", "6").app, "/plugins/a/app.bin");
  EXPECT_FALSE(Storage.files["/plugins/a/app-events.jsonl"].empty());
  EXPECT_TRUE(Storage.files["/plugins/b/app-events.jsonl"].empty());
  // Past 10 points in the same chapter: only b.
  const std::string aQueue = Storage.files["/plugins/a/app-events.jsonl"];
  ASSERT_TRUE(pluginevents::progressDue(1, 5, 1100));
  EXPECT_EQ(pluginevents::callerApp(pluginevents::Event::ReaderProgress, "/books/ab.epub"), "/plugins/b/app.bin");
  EXPECT_EQ(pluginevents::appForProgress("/books/ab.epub", "11", "12").app, "/plugins/b/app.bin");
  EXPECT_EQ(Storage.files["/plugins/a/app-events.jsonl"], aQueue);
  EXPECT_NE(Storage.files["/plugins/b/app-events.jsonl"].find("\"percent\":\"11\""), std::string::npos);
  // Neither is due: nothing is handed out.
  EXPECT_FALSE(pluginevents::progressDue(1, 6, 1200));
  EXPECT_EQ(pluginevents::callerApp(pluginevents::Event::ReaderProgress, "/books/ab.epub"), "");
  EXPECT_TRUE(pluginevents::appForProgress("/books/ab.epub", "12", "13").app.empty());
  // Opened again, at an earlier chapter: each counts from the new place.
  pluginevents::progressInterval("/books/ab.epub");
  EXPECT_FALSE(pluginevents::progressDue(0, 3, 300));
  EXPECT_TRUE(pluginevents::progressDue(1, 1, 900));
  EXPECT_EQ(pluginevents::callerApp(pluginevents::Event::ReaderProgress, "/books/ab.epub"), "/plugins/a/app.bin");
}

// One plugin's manifest, its app binaries, and nothing armed from an earlier test.
void setupApps(const std::vector<std::string>& names, const std::string& deviceJson,
               const std::vector<std::string>& bins) {
  setup(names, deviceJson, "");
  for (const auto& name : names) {
    Storage.files.erase("/plugins/" + name + "/events.jsonl");
    for (const auto& bin : bins) Storage.files["/plugins/" + name + "/" + bin] = "bin";
  }
  pluginevents::refreshSubscriptions();
  pluginevents::takePendingLaunch();
  pluginevents::takeBackgroundLaunch();
  pluginevents::takeSleepApp();
}

const pluginevents::Var bookVars[] = {{"book", "/books/b.epub"}, {"percent", "40"}, {"end_percent", "41"}};

TEST(PluginEventEndOfBook, ReplacementKeepsItsBinaryWhateverComesFirst) {
  // A handler for another binary, listed before the replacement.
  setupApps({"a"},
            R"({"events":{"reader.exit":{"app":"sync.bin","mode":"background"},)"
            R"("reader.end":{"app":"end.bin","replaces":"end of book"}}})",
            {"sync.bin", "end.bin"});
  EXPECT_TRUE(pluginevents::anyEndOfBookReplacer());
  EXPECT_TRUE(pluginevents::emit(pluginevents::Event::ReaderEnd, bookVars, 3));
  EXPECT_EQ(pluginevents::takePendingLaunch(), "/plugins/a/end.bin");
  // The other binary gives way: its event is queued for the app, and opens nothing.
  pluginevents::emit(pluginevents::Event::ReaderExit, bookVars, 3);
  EXPECT_TRUE(pluginevents::takeBackgroundLaunch().app.empty());
  EXPECT_NE(Storage.files["/plugins/a/app-events.jsonl"].find("reader.exit"), std::string::npos);
  // Listed after it, the same.
  Storage.files["/plugins/a/device.json"] = R"({"events":{"reader.end":{"app":"end.bin","replaces":"end of book"},)"
                                            R"("reader.exit":{"app":"sync.bin","mode":"background"}}})";
  pluginevents::refreshSubscriptions();
  EXPECT_TRUE(pluginevents::emit(pluginevents::Event::ReaderEnd, bookVars, 3));
  EXPECT_EQ(pluginevents::takePendingLaunch(), "/plugins/a/end.bin");
  pluginevents::emit(pluginevents::Event::ReaderExit, bookVars, 3);
  EXPECT_TRUE(pluginevents::takeBackgroundLaunch().app.empty());
}

TEST(PluginEventEndOfBook, SameBinaryStillLaunchesBoth) {
  setupApps({"a"},
            R"({"events":{"reader.exit":{"app":"app.bin","mode":"background"},)"
            R"("reader.end":{"app":"app.bin","replaces":"end of book"}}})",
            {"app.bin"});
  EXPECT_TRUE(pluginevents::emit(pluginevents::Event::ReaderEnd, bookVars, 3));
  EXPECT_EQ(pluginevents::takePendingLaunch(), "/plugins/a/app.bin");
  pluginevents::emit(pluginevents::Event::ReaderExit, bookVars, 3);
  EXPECT_EQ(pluginevents::takeBackgroundLaunch().app, "/plugins/a/app.bin");
}

TEST(PluginEventSync, OnlyTheAppThatSyncsIsTold) {
  setupApps({"a", "b"}, R"({"events":{"reader.sync":{"app":"app.bin","mode":"launch"}}})", {"app.bin"});
  EXPECT_EQ(pluginevents::appForSync("/books/b.epub"), "/plugins/a/app.bin");
  EXPECT_FALSE(Storage.files["/plugins/a/app-events.jsonl"].empty());
  EXPECT_FALSE(Storage.exists("/plugins/b/app-events.jsonl"));
}

TEST(PluginEventSync, MissingAppLeavesNothingQueued) {
  setupApps({"a", "b"}, R"({"events":{"reader.sync":{"app":"app.bin","mode":"launch"}}})", {});
  Storage.files["/plugins/b/app.bin"] = "bin";
  // a's binary is gone: b syncs, and a's queue gets nothing.
  EXPECT_EQ(pluginevents::appForSync("/books/b.epub"), "/plugins/b/app.bin");
  EXPECT_FALSE(Storage.exists("/plugins/a/app-events.jsonl"));
  Storage.files.erase("/plugins/b/app.bin");
  Storage.files.erase("/plugins/b/app-events.jsonl");
  // Neither: KOReader syncs, and no app finds the request later.
  EXPECT_EQ(pluginevents::appForSync("/books/b.epub"), "");
  EXPECT_FALSE(Storage.exists("/plugins/a/app-events.jsonl"));
  EXPECT_FALSE(Storage.exists("/plugins/b/app-events.jsonl"));
}

TEST(PluginEventSync, AskingWhichAppQueuesNothing) {
  setupApps({"a", "b"}, R"({"events":{"reader.sync":{"app":"app.bin","mode":"launch"}}})", {});
  Storage.files["/plugins/b/app.bin"] = "bin";
  // The app the emit would pick, a's binary being gone.
  EXPECT_EQ(pluginevents::callerApp(pluginevents::Event::ReaderSync, "/books/b.epub"), "/plugins/b/app.bin");
  EXPECT_FALSE(Storage.exists("/plugins/a/app-events.jsonl"));
  EXPECT_FALSE(Storage.exists("/plugins/b/app-events.jsonl"));
  EXPECT_EQ(pluginevents::appForSync("/books/b.epub"), "/plugins/b/app.bin");
  // Only events whose caller runs the app.
  EXPECT_EQ(pluginevents::callerApp(pluginevents::Event::ReaderExit, "/books/b.epub"), "");
  Storage.files.erase("/plugins/b/app.bin");
  EXPECT_EQ(pluginevents::callerApp(pluginevents::Event::ReaderSync, "/books/b.epub"), "");
}

TEST(PluginEventProgress, AskingWhichAppFollowsTheBooksHandlers) {
  setupProgress();
  readOn("/books/b.epub");
  EXPECT_EQ(pluginevents::callerApp(pluginevents::Event::ReaderProgress, "/books/b.epub"), "/plugins/b/app.bin");
  EXPECT_EQ(pluginevents::callerApp(pluginevents::Event::ReaderProgress, "/books/other.epub"), "");
  EXPECT_EQ(pluginevents::callerApp(pluginevents::Event::ReaderOpening, "/books/b.epub"), "");
  EXPECT_TRUE(Storage.files["/plugins/a/app-events.jsonl"].empty());
  EXPECT_TRUE(Storage.files["/plugins/b/app-events.jsonl"].empty());
}

TEST(PluginEventGrant, WaitingLaunchNeedsTheManifestAsItIsNow) {
  setupApps({"a"}, R"({"events":{"reader.exit":{"app":"app.bin","mode":"background"}}})", {"app.bin"});
  pluginevents::emit(pluginevents::Event::ReaderExit, bookVars, 3);
  const pluginevents::BackgroundLaunch launch = pluginevents::takeBackgroundLaunch();
  ASSERT_EQ(launch.app, "/plugins/a/app.bin");
  EXPECT_TRUE(launch.granted());
  // Updated in place: the handler is gone, the binary stays.
  Storage.files["/plugins/a/device.json"] = R"({"events":{"reader.open":{"request":{"url":"https://x.test/"}}}})";
  pluginevents::refreshSubscriptions();
  EXPECT_FALSE(launch.granted());
  // Still there, but no longer behind the screen.
  Storage.files["/plugins/a/device.json"] = R"({"events":{"reader.exit":{"app":"app.bin","mode":"read"}}})";
  pluginevents::refreshSubscriptions();
  EXPECT_FALSE(launch.granted());
  Storage.files["/plugins/a/device.json"] = R"({"events":{"reader.exit":{"app":"app.bin","mode":"launch"}}})";
  pluginevents::refreshSubscriptions();
  EXPECT_FALSE(launch.granted());
  // Now another binary.
  Storage.files["/plugins/a/device.json"] = R"({"events":{"reader.exit":{"app":"new.bin","mode":"background"}}})";
  pluginevents::refreshSubscriptions();
  EXPECT_FALSE(launch.granted());
  Storage.files["/plugins/a/device.json"] = R"({"events":{"reader.exit":{"app":"app.bin","mode":"background"}}})";
  pluginevents::refreshSubscriptions();
  EXPECT_TRUE(launch.granted());
  EXPECT_FALSE(pluginevents::BackgroundLaunch{}.granted());
}

TEST(PluginEventGrant, ReadersRetryNeedsTheManifestToo) {
  setupProgress();
  readOn("/books/b.epub");
  const pluginevents::BackgroundLaunch launch = pluginevents::appForProgress("/books/b.epub", "20", "21");
  ASSERT_EQ(launch.app, "/plugins/b/app.bin");
  EXPECT_TRUE(launch.granted());
  Storage.files["/plugins/b/device.json"] = R"({"events":{}})";
  pluginevents::refreshSubscriptions();
  EXPECT_FALSE(launch.granted());
}

}  // namespace
