#include <HalStorage.h>
#include <SecureHttpClient.h>
#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "util/PluginEventAsset.h"
#include "util/PluginEvents.h"
#include "util/PluginLocations.h"

uint32_t millis() { return freeink::fakeNow; }
int sleepImageChanges = 0;
void sleepImageChanged(const char*) { ++sleepImageChanges; }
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

void le16(std::string& s, size_t at, uint16_t v) {
  s[at] = static_cast<char>(v);
  s[at + 1] = static_cast<char>(v >> 8);
}
void le32(std::string& s, size_t at, uint32_t v) {
  for (size_t i = 0; i < 4; ++i) s[at + i] = static_cast<char>(v >> (i * 8));
}
std::string bmp(unsigned char color = 0) {
  // 2x2, 24-bit BI_RGB; each row is 8 bytes including padding.
  std::string s(70, '\0');
  for (size_t i = 54; i < s.size(); ++i) s[i] = static_cast<char>(color);
  le16(s, 0, 0x4d42);
  le32(s, 2, 70);
  le32(s, 10, 54);
  le32(s, 14, 40);
  le32(s, 18, 2);
  le32(s, 22, 2);
  le16(s, 26, 1);
  le16(s, 28, 24);
  le32(s, 30, 0);
  le32(s, 34, 16);
  return s;
}
void reset() { Storage = StorageStub{}; }

const std::string old = bmp(1);
const std::string fresh = bmp(2);

TEST(PluginEventAsset, CommitReplacesWithCheckedBmp) {
  reset();
  Storage.files["/sleep.bmp"] = old;
  Storage.files["/sleep.bmp.part"] = fresh;
  EXPECT_TRUE(plugineventasset::validBmp("/sleep.bmp.part", 2, 2));
  EXPECT_FALSE(plugineventasset::validBmp("/sleep.bmp.part", 3, 2));
  EXPECT_TRUE(plugineventasset::commit("/sleep.bmp", 2, 2, 200));
  EXPECT_EQ(Storage.files["/sleep.bmp"], fresh);
  EXPECT_FALSE(Storage.exists("/sleep.bmp.bak"));
}

TEST(PluginEventAsset, IncompleteOrOversizedNeverReplaces) {
  // A complete-looking header with missing pixel rows must never replace old.
  for (const std::string& bad : {std::string("<html>bad</html>"), fresh.substr(0, 60),
                                 std::string(plugineventasset::MAX_EVENT_DOWNLOAD + 1, 'x')}) {
    reset();
    Storage.files["/sleep.bmp"] = old;
    Storage.files["/sleep.bmp.part"] = bad;
    EXPECT_FALSE(plugineventasset::commit("/sleep.bmp", 2, 2, 200));
    EXPECT_EQ(Storage.files["/sleep.bmp"], old);
  }
}

TEST(PluginEventAsset, ParserEdgeCasesAreRejected) {
  // Rejected before Bitmap reads beyond the DIB.
  for (const int edge : {0, 1, 2, 3, 4, 5}) {
    std::string bad = fresh;
    if (edge == 0) le32(bad, 22, 0x80000000u);   // negating INT32_MIN overflows
    if (edge == 1) le32(bad, 10, 54 + 256 * 4);  // pixel offset beyond file
    if (edge == 2) le32(bad, 14, 124);           // extended DIB not parsed by this caller
    if (edge == 3) le32(bad, 2, 69);             // declared BMP size differs from bytes
    if (edge == 4) {
      le16(bad, 28, 32);
      le32(bad, 30, 3);  // BI_BITFIELDS without parsed masks
    }
    if (edge == 5) le16(bad, 26, 2);  // planes must be 1
    reset();
    Storage.files["/sleep.bmp.part"] = bad;
    EXPECT_FALSE(plugineventasset::validBmp("/sleep.bmp.part", 2, 2)) << "edge " << edge;
  }
}

TEST(PluginEventAsset, CommitNeedsStatus200) {
  reset();
  Storage.files["/sleep.bmp"] = old;
  Storage.files["/sleep.bmp.part"] = fresh;
  for (const int status : {204, 206, 404, -1}) {
    EXPECT_FALSE(plugineventasset::commit("/sleep.bmp", 2, 2, status));
    EXPECT_EQ(Storage.files["/sleep.bmp"], old);
  }
}

TEST(PluginEventAsset, FailedRenameKeepsLastGood) {
  for (const int fault : {0, 1}) {
    reset();
    Storage.files["/sleep.bmp"] = old;
    Storage.files["/sleep.bmp.part"] = fresh;
    Storage.failRenameFrom = fault == 0 ? "/sleep.bmp" : "/sleep.bmp.part";
    EXPECT_FALSE(plugineventasset::commit("/sleep.bmp", 2, 2, 200));
    EXPECT_EQ(Storage.files["/sleep.bmp"], old);
  }
  // A failed rollback leaves last-good at dest.bak, recovered later.
  reset();
  Storage.files["/sleep.bmp"] = old;
  Storage.files["/sleep.bmp.part"] = fresh;
  Storage.failRenameFrom = "/sleep.bmp.part";
  Storage.failRenameTo = "/sleep.bmp";
  EXPECT_FALSE(plugineventasset::commit("/sleep.bmp", 2, 2, 200));
  EXPECT_EQ(Storage.files["/sleep.bmp.bak"], old);
  Storage.failRenameFrom.clear();
  Storage.failRenameTo.clear();
  EXPECT_TRUE(plugineventasset::recover("/sleep.bmp"));
  EXPECT_EQ(Storage.files["/sleep.bmp"], old);
}

TEST(PluginEventAsset, RecoverResolvesBackup) {
  // Backup only.
  reset();
  Storage.files["/sleep.bmp.bak"] = old;
  Storage.files["/sleep.bmp.part"] = "bad";
  EXPECT_TRUE(plugineventasset::recover("/sleep.bmp"));
  EXPECT_EQ(Storage.files["/sleep.bmp"], old);
  // Valid dest wins over a stale backup.
  reset();
  Storage.files["/sleep.bmp"] = fresh;
  Storage.files["/sleep.bmp.bak"] = old;
  EXPECT_TRUE(plugineventasset::recover("/sleep.bmp"));
  EXPECT_EQ(Storage.files["/sleep.bmp"], fresh);
  EXPECT_FALSE(Storage.exists("/sleep.bmp.bak"));
  // Corrupt dest is replaced by a good backup.
  reset();
  Storage.files["/sleep.bmp"] = "bad";
  Storage.files["/sleep.bmp.bak"] = old;
  EXPECT_TRUE(plugineventasset::recover("/sleep.bmp"));
  EXPECT_EQ(Storage.files["/sleep.bmp"], old);
}

TEST(PluginEventAsset, MissingDestRestoresAnyBackup) {
  // The backup is the previous dest, possibly a user image outside the checked
  // profile (here a 124-byte DIB); it must not block later drains.
  std::string userImage = old;
  le32(userImage, 14, 124);
  reset();
  Storage.files["/sleep.bmp.bak"] = userImage;
  EXPECT_TRUE(plugineventasset::recover("/sleep.bmp"));
  EXPECT_EQ(Storage.files["/sleep.bmp"], userImage);
  EXPECT_FALSE(Storage.exists("/sleep.bmp.bak"));
}

TEST(PluginEventAsset, UnreadableDestKeepsBothFiles) {
  // An unreadable dest is not proof of corruption.
  reset();
  Storage.files["/sleep.bmp"] = fresh;
  Storage.files["/sleep.bmp.bak"] = old;
  Storage.failOpen = "/sleep.bmp";
  EXPECT_FALSE(plugineventasset::recover("/sleep.bmp"));
  EXPECT_EQ(Storage.files["/sleep.bmp"], fresh);
  EXPECT_EQ(Storage.files["/sleep.bmp.bak"], old);
  Storage.failOpen.clear();
  EXPECT_TRUE(plugineventasset::recover("/sleep.bmp"));
  EXPECT_EQ(Storage.files["/sleep.bmp"], fresh);
  EXPECT_FALSE(Storage.exists("/sleep.bmp.bak"));

  reset();
  Storage.files["/sleep.bmp"] = fresh;
  Storage.files["/sleep.bmp.bak"] = old;
  Storage.failRead = "/sleep.bmp";
  EXPECT_FALSE(plugineventasset::recover("/sleep.bmp"));
  EXPECT_EQ(Storage.files["/sleep.bmp"], fresh);
  EXPECT_EQ(Storage.files["/sleep.bmp.bak"], old);
}

TEST(PluginEventAsset, InvalidDestIsReplacedByBackup) {
  // A dest outside the checked profile (planes) is replaced by a valid backup.
  std::string planes = fresh;
  le16(planes, 26, 2);
  reset();
  Storage.files["/sleep.bmp"] = planes;
  Storage.files["/sleep.bmp.bak"] = old;
  EXPECT_TRUE(plugineventasset::recover("/sleep.bmp"));
  EXPECT_EQ(Storage.files["/sleep.bmp"], old);
  EXPECT_FALSE(Storage.exists("/sleep.bmp.bak"));
}

TEST(PluginEventAsset, FailedRemovalKeepsOnlyBackup) {
  reset();
  Storage.files["/sleep.bmp"] = "bad";
  Storage.files["/sleep.bmp.bak"] = old;
  Storage.failRemove = "/sleep.bmp";
  EXPECT_FALSE(plugineventasset::recover("/sleep.bmp"));
  EXPECT_EQ(Storage.files["/sleep.bmp.bak"], old);
}

// Delivery through the real manifest parser, drain and HTTP helpers.
const std::string queued = R"({"e":"sleep.enter","id":"test","ts":1,"vars":{}})"
                           "\n";
const char* queuePath = "/plugins/fixture/events.jsonl";
const std::string checked = R"(,"format":"bmp","width":2,"height":2)";

void setupDownload(const std::string& fields, int status, const std::string& body) {
  reset();
  PluginLocations::entries = {{"fixture", "/plugins/fixture", false, true, false}};
  Storage.files["/plugins/fixture/device.json"] =
      R"({"events":{"sleep.enter":{"download":{"url":"https://fixture.invalid/frame","dest":"/sleep.bmp")" + fields +
      "}}}}";
  Storage.files[queuePath] = queued;
  Storage.files["/sleep.bmp"] = old;
  pluginevents::refreshSubscriptions();
  freeink::fakeNow = 0;
  SecureHttpClient::sends = 0;
  SecureHttpClient::sent.clear();
  SecureHttpClient::replies = {{status, body, 0}};
  sleepImageChanges = 0;
}
void setReply(int status, const std::string& body) {
  SecureHttpClient::replies.resize(SecureHttpClient::sends);
  SecureHttpClient::replies.push_back({status, body, 0});
}
void expectQueued(const std::string& fields, int status, const std::string& body, size_t sends) {
  SCOPED_TRACE(fields + " status " + std::to_string(status));
  setupDownload(fields, status, body);
  pluginevents::drain(nullptr, 4);
  EXPECT_EQ(Storage.files[queuePath], queued);
  EXPECT_EQ(Storage.files["/sleep.bmp"], old);
  EXPECT_EQ(SecureHttpClient::sends, sends);
  EXPECT_FALSE(Storage.exists("/sleep.bmp.part"));
  EXPECT_EQ(sleepImageChanges, 0);
}
// The handler is ignored at load, like a download without dest: its event is dropped.
void expectDropped(const std::string& fields) {
  SCOPED_TRACE(fields);
  setupDownload(fields, 200, fresh);
  pluginevents::drain(nullptr, 4);
  EXPECT_FALSE(Storage.exists(queuePath));
  EXPECT_EQ(Storage.files["/sleep.bmp"], old);
  EXPECT_EQ(SecureHttpClient::sends, 0u);
  EXPECT_EQ(sleepImageChanges, 0);
}

TEST(PluginEventDownload, InvalidFormatDropsHandler) {
  for (const std::string format : {"null", "true", "42", "{}", "[]", "\"\"", "\"png\""}) {
    expectDropped(",\"format\":" + format + ",\"width\":2,\"height\":2");
  }
}

TEST(PluginEventDownload, InvalidDimensionsDropHandler) {
  for (const std::string value : {"null", "true", "\"2\"", "2.5", "0", "-2", "2147483648", "{}", "[]"}) {
    expectDropped(",\"format\":\"bmp\",\"width\":" + value + ",\"height\":2");
    expectDropped(",\"format\":\"bmp\",\"width\":2,\"height\":" + value);
  }
  for (const std::string fields : {R"(,"format":"bmp")", R"(,"format":"bmp","width":2049,"height":2)",
                                   R"(,"format":"bmp","width":2,"height":3073)"}) {
    expectDropped(fields);
  }
}

TEST(PluginEventDownload, InvalidHandlerDoesNotBlockOtherEvents) {
  reset();
  PluginLocations::entries = {{"fixture", "/plugins/fixture", false, true, false}};
  Storage.files["/plugins/fixture/device.json"] =
      R"({"events":{"sleep.enter":{"download":{"url":"https://fixture.invalid/frame","dest":"/sleep.bmp","format":"png"}},)"
      R"("reader.exit":{"request":{"url":"https://fixture.invalid/ack"}}}})";
  const std::string exitLine = R"({"e":"reader.exit","id":"exit","ts":2,"vars":{}})"
                               "\n";
  Storage.files[queuePath] = queued + exitLine + queued;
  Storage.files["/sleep.bmp"] = old;
  pluginevents::refreshSubscriptions();
  SecureHttpClient::sends = 0;
  SecureHttpClient::sent.clear();
  SecureHttpClient::replies = {{200, "", 0}};
  pluginevents::drain(nullptr, 4);
  EXPECT_FALSE(Storage.exists(queuePath));
  EXPECT_EQ(SecureHttpClient::sends, 1u);
  ASSERT_EQ(SecureHttpClient::sent.size(), 1u);
  EXPECT_EQ(SecureHttpClient::sent[0].url, "https://fixture.invalid/ack");
  EXPECT_EQ(Storage.files["/sleep.bmp"], old);
}

TEST(PluginEventDownload, BadContentOrStatusStaysQueued) {
  expectQueued(checked, 200, "<html>error</html>", 1);
  expectQueued(checked, 200, fresh.substr(0, 60), 1);
  for (const int status : {206, 304, 401, 500, -1}) expectQueued(checked, status, fresh, 1);
  expectQueued(R"(,"format":"bmp","width":3,"height":2)", 200, fresh, 1);
}

TEST(PluginEventDownload, NoContentIsDeliveredAndKeepsImage) {
  setupDownload(checked, 204, "");
  pluginevents::drain(nullptr, 4);
  EXPECT_FALSE(Storage.exists(queuePath));
  EXPECT_EQ(Storage.files["/sleep.bmp"], old);
  EXPECT_FALSE(Storage.exists("/sleep.bmp.part"));
  EXPECT_EQ(SecureHttpClient::sends, 1u);
  EXPECT_EQ(sleepImageChanges, 0);
}

TEST(PluginEventDownload, CheckedBmpReplacesImage) {
  setupDownload(checked, 200, fresh);
  pluginevents::drain(nullptr, 4);
  EXPECT_FALSE(Storage.exists(queuePath));
  EXPECT_EQ(Storage.files["/sleep.bmp"], fresh);
  EXPECT_EQ(SecureHttpClient::sends, 1u);
  EXPECT_EQ(sleepImageChanges, 1);
}

TEST(PluginEventDownload, NoFormatKeepsGenericBehavior) {
  // Even with unrelated malformed dimensions.
  for (const int status : {200, 206, 299}) {
    setupDownload(R"(,"width":"bad","height":false)", status, "generic body");
    pluginevents::drain(nullptr, 4);
    EXPECT_FALSE(Storage.exists(queuePath)) << status;
    EXPECT_EQ(Storage.files["/sleep.bmp"], "generic body") << status;
  }
  expectQueued("", 500, "error", 1);
}

TEST(PluginEventDownload, DeliveredPrefixLeavesRestQueued) {
  setupDownload(checked, 200, fresh);
  Storage.files[queuePath] += queued;
  pluginevents::drain(nullptr, 1);
  EXPECT_EQ(Storage.files[queuePath], queued);
  EXPECT_EQ(SecureHttpClient::sends, 1u);
}

TEST(PluginEventDownload, BackupIsRecoveredBeforeFailedRequest) {
  setupDownload(checked, 500, "error");
  Storage.files.erase("/sleep.bmp");
  Storage.files["/sleep.bmp.bak"] = old;
  pluginevents::drain(nullptr, 4);
  EXPECT_EQ(Storage.files["/sleep.bmp"], old);
  EXPECT_FALSE(Storage.exists("/sleep.bmp.bak"));
  EXPECT_EQ(Storage.files[queuePath], queued);
}

TEST(PluginEventDownload, FailedSwapPreservesLastGood) {
  // Failed park, failed install, and failed rollback.
  for (const int fault : {0, 1, 2}) {
    SCOPED_TRACE(fault);
    setupDownload(checked, 200, fresh);
    Storage.failRenameFrom = fault == 0 ? "/sleep.bmp" : "/sleep.bmp.part";
    if (fault == 2) Storage.failRenameTo = "/sleep.bmp";
    pluginevents::drain(nullptr, 4);
    EXPECT_EQ(Storage.files[queuePath], queued);
    EXPECT_FALSE(Storage.exists("/sleep.bmp.part"));
    EXPECT_EQ(Storage.files[fault == 2 ? "/sleep.bmp.bak" : "/sleep.bmp"], old);
    Storage.failRenameFrom.clear();
    Storage.failRenameTo.clear();
    setReply(500, "error");
    pluginevents::drain(nullptr, 4);
    EXPECT_EQ(Storage.files["/sleep.bmp"], old);
  }
}

TEST(PluginEventDownload, FailedStaleBackupRemovalBlocksRequest) {
  setupDownload(checked, 200, fresh);
  Storage.files["/sleep.bmp.bak"] = bmp(3);
  Storage.failRemove = "/sleep.bmp.bak";
  pluginevents::drain(nullptr, 4);
  EXPECT_EQ(SecureHttpClient::sends, 0u);
  EXPECT_EQ(Storage.files["/sleep.bmp"], old);
  EXPECT_EQ(Storage.files["/sleep.bmp.bak"], bmp(3));
  EXPECT_EQ(Storage.files[queuePath], queued);
}

TEST(PluginEventDownload, FailedCleanupIsFinishedNextDrain) {
  setupDownload(checked, 200, fresh);
  Storage.failRemove = "/sleep.bmp.bak";
  pluginevents::drain(nullptr, 4);
  EXPECT_FALSE(Storage.exists(queuePath));
  EXPECT_EQ(Storage.files["/sleep.bmp"], fresh);
  EXPECT_EQ(Storage.files["/sleep.bmp.bak"], old);
  Storage.failRemove.clear();
  Storage.files[queuePath] = queued;
  setReply(500, "error");
  pluginevents::drain(nullptr, 4);
  EXPECT_FALSE(Storage.exists("/sleep.bmp.bak"));
  EXPECT_EQ(Storage.files["/sleep.bmp"], fresh);
}

TEST(PluginEventDownload, UnreadableNewerDestBlocksRequest) {
  setupDownload(checked, 500, "error");
  Storage.files["/sleep.bmp"] = fresh;
  Storage.files["/sleep.bmp.bak"] = old;
  Storage.failOpen = "/sleep.bmp";
  pluginevents::drain(nullptr, 4);
  EXPECT_EQ(SecureHttpClient::sends, 0u);
  EXPECT_EQ(Storage.files["/sleep.bmp"], fresh);
  EXPECT_EQ(Storage.files["/sleep.bmp.bak"], old);
  EXPECT_EQ(Storage.files[queuePath], queued);
}

}  // namespace
