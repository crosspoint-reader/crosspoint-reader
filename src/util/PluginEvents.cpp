#include "PluginEvents.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <Fnv1a.h>
#include <HalStorage.h>
#include <LibraryBuilder.h>
#include <Logging.h>
#include <esp_random.h>
#include <time.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "BookCacheUtils.h"
#include "PluginDrainBudget.h"
#include "PluginHttp.h"
#include "PluginLocations.h"
#include "ReadingMark.h"
#include "components/UITheme.h"
#include "network/ProtectedPaths.h"

namespace {

constexpr const char* EVENT_NAMES[] = {"reader.open",     "reader.exit", "reader.session",
                                       "book.downloaded", "sleep.enter", "reader.end",
                                       "reader.opening",  "reader.sync", "reader.progress"};
static_assert(sizeof(EVENT_NAMES) / sizeof(EVENT_NAMES[0]) == static_cast<size_t>(pluginevents::Event::COUNT),
              "event name table out of sync");

constexpr const char* OUTBOX_NAME = "/events.jsonl";
// A dessen-app handler ("app" in device.json) routes its events here instead of
// the network outbox: the app reads and clears this file itself next time it
// runs (read mode) or when the event launches it (launch mode). drain() only
// touches OUTBOX_NAME, so an app's queue is never delivered or deleted by it.
constexpr const char* APP_OUTBOX_NAME = "/app-events.jsonl";
// Drop-oldest wholesale: a plugin that is never drained must not grow a file
// forever, and by the time 4KB of events piled up the old ones describe stale
// state anyway.
constexpr size_t MAX_OUTBOX_BYTES = 4 * 1024;
constexpr size_t MAX_MANIFEST_SIZE = 8 * 1024;
constexpr size_t MAX_EVENT_LINE = 512;
// Event handler responses are acknowledgements, not content.
constexpr size_t MAX_EVENT_RESPONSE = 8 * 1024;

// Static subscription table: one slot per installed plugin that declares an
// "events" section. Rebuilt by refreshSubscriptions(); sized for a full
// plugin list screen, not a marketplace.
constexpr size_t MAX_EVENT_PLUGINS = 8;
struct Subscriber {
  char name[24] = {0};          // plugin folder name; "" = empty slot
  char dir[64] = {0};           // "<root>/<name>"
  uint16_t mask = 0;            // bit per Event
  uint16_t connectMask = 0;     // events whose handler declares "connect": true
  uint16_t appMask = 0;         // events whose handler routes to a dessen app ("app")
  uint16_t launchMask = 0;      // app events with "mode": "launch" (open the app now)
  uint16_t backgroundMask = 0;  // of those, "mode": "background" (run it behind the screen)
  bool replacesEob = false;     // reader.end handler marked "replaces": "end of book"
  uint8_t every = 0;            // reader.progress: percentage points, 0 = each chapter
  char launchBin[40] = {0};     // launch handler's declared "app" binary; "" = app.bin
  // Hash of each handler's "require_meta" key, 0 = unfiltered. A hash keeps
  // emit() free of manifest reads; a collision only queues an extra event.
  uint32_t metaKeyHash[static_cast<size_t>(pluginevents::Event::COUNT)] = {};
  // reader.progress in the open book (progressInterval()): whether the book is one
  // of this handler's, where it last fired, and whether its own "every" was just
  // reached (progressDue()). Each handler keeps its own pace.
  bool progressBook = false;
  bool progressDue = false;
  ReadingMark progressMark;
};
Subscriber subscribers[MAX_EVENT_PLUGINS];

// Armed by a launch-mode emit, consumed by the UI loop (ActivityManager), which
// opens the app. One launch is buffered: a second before the first is consumed
// wins, and the earlier app's events simply wait in its queue for a later run.
std::string pendingLaunchPath;
// The same for sleep.enter, which the sleep path consumes: leaving the reader on
// the way into sleep may arm the one above, and nothing opens that any more.
std::string sleepAppPath;
// The same for the events whose caller runs the app itself (callerRunsApp()).
std::string callerAppPath;
// The same for a "mode": "background" handler, with its event (takeBackgroundLaunch()).
pluginevents::BackgroundLaunch backgroundLaunch;
// The event behind callerAppPath, kept for a retry (appForOpening(), appForProgress()).
pluginevents::BackgroundLaunch callerLaunch;

bool opensApp(const char* mode) { return strcmp(mode, "launch") == 0 || strcmp(mode, "background") == 0; }

uint16_t eventBit(const pluginevents::Event e) { return static_cast<uint16_t>(1u << static_cast<uint8_t>(e)); }

// These only make sense for a launch-mode app: emit() hands it to its caller.
bool callerRunsApp(const pluginevents::Event e) {
  return e == pluginevents::Event::ReaderOpening || e == pluginevents::Event::ReaderSync ||
         e == pluginevents::Event::ReaderProgress;
}

// Whether emit() hands the event to this subscriber, its book's require_meta aside:
// "reader.progress" goes only to the handlers whose own "every" was just reached.
bool handsEvent(const Subscriber& sub, const pluginevents::Event e) {
  if (sub.name[0] == '\0' || !(sub.mask & eventBit(e))) return false;
  return e != pluginevents::Event::ReaderProgress || sub.progressDue;
}

int eventFromName(const char* name) {
  for (size_t i = 0; i < static_cast<size_t>(pluginevents::Event::COUNT); i++) {
    if (strcmp(EVENT_NAMES[i], name) == 0) return static_cast<int>(i);
  }
  return -1;
}

std::string outboxPath(const Subscriber& sub) { return std::string(sub.dir) + OUTBOX_NAME; }
std::string launchTarget(const Subscriber& sub) {
  return std::string(sub.dir) + "/" + (sub.launchBin[0] ? sub.launchBin : "app.bin");
}
std::string appOutboxPath(const Subscriber& sub) { return std::string(sub.dir) + APP_OUTBOX_NAME; }

// FNV-1a, never 0 (0 marks an unfiltered handler).
uint32_t metaKeyHash(const char* key) {
  const uint32_t hash = fnv1a::hash(key, strlen(key));
  return hash == 0 ? 1 : hash;
}

// The book an event is about: "book", or "path" for book.downloaded.
const char* eventBook(JsonVariantConst vars) {
  const char* book = vars["book"] | "";
  return book[0] != '\0' ? book : (vars["path"] | "");
}

// Whether a handler's "require_meta" (its key's hash, 0 = none) holds for the
// book. The sidecar is read on the first call that needs it and kept in `meta`.
bool bookHasMeta(const char* book, const uint32_t wanted, pluginhttp::Headers& meta, bool& loaded) {
  if (wanted == 0) return true;
  if (!loaded) {
    if (book[0] != '\0') pluginhttp::loadConfigFile(std::string(book) + ".meta.json", meta);
    loaded = true;
  }
  for (const auto& kv : meta) {
    if (!kv.second.empty() && metaKeyHash(kv.first.c_str()) == wanted) return true;
  }
  return false;
}

}  // namespace

namespace pluginevents {

void refreshSubscriptions() { refreshSubscriptions(PluginLocations::scanPlugins()); }

void refreshSubscriptions(const std::vector<PluginLocations::Entry>& discovered) {
  for (auto& sub : subscribers) sub = Subscriber{};

  size_t slot = 0;
  for (const auto& entry : discovered) {
    if (!entry.hasDevice) continue;
    if (slot >= MAX_EVENT_PLUGINS) {
      LOG_ERR("PEVT", "subscription table full; ignoring %s", entry.name.c_str());
      break;
    }
    // The fixed-size table cannot hold these: a truncated name or folder would
    // point emit() and drain() at a different outbox than the plugin's own.
    if (entry.name.size() >= sizeof(Subscriber::name) || entry.dir.size() >= sizeof(Subscriber::dir)) {
      LOG_ERR("PEVT", "plugin name/path too long for events; ignoring %s", entry.name.c_str());
      continue;
    }
    std::string raw;
    if (!Storage.readFileToString("PEVT", entry.dir + "/device.json", MAX_MANIFEST_SIZE, raw)) continue;
    // Filtered parse: only the events section, so a big manifest costs a few
    // hundred bytes here instead of a full document.
    JsonDocument filter;
    filter["events"] = true;
    JsonDocument doc;
    if (deserializeJson(doc, raw, DeserializationOption::Filter(filter)) != DeserializationError::Ok) continue;
    uint16_t mask = 0;
    uint16_t connectMask = 0;
    uint16_t appMask = 0;
    uint16_t launchMask = 0;
    uint16_t backgroundMask = 0;
    bool replacesEob = false;
    uint8_t every = 0;
    char launchBin[40] = {0};  // last launch handler's "app" binary (bare filename)
    uint32_t metaHashes[static_cast<size_t>(Event::COUNT)] = {};
    for (JsonPairConst kv : doc["events"].as<JsonObjectConst>()) {
      const int e = eventFromName(kv.key().c_str());
      if (e < 0) {
        LOG_DBG("PEVT", "%s: unknown event '%s' ignored", entry.name.c_str(), kv.key().c_str());
        continue;
      }
      // A filter that is not a string must not fall back to "every book".
      JsonVariantConst requireMeta = kv.value()["require_meta"];
      if (!requireMeta.isNull() && !requireMeta.is<const char*>()) {
        LOG_ERR("PEVT", "%s: %s require_meta is not a string; handler ignored", entry.name.c_str(), kv.key().c_str());
        continue;
      }
      if (callerRunsApp(static_cast<Event>(e)) &&
          (!kv.value()["app"].is<const char*>() || !opensApp(kv.value()["mode"] | "read"))) {
        LOG_ERR("PEVT", "%s: %s needs an app to open; handler ignored", entry.name.c_str(), kv.key().c_str());
        continue;
      }
      if (e == static_cast<int>(Event::ReaderProgress)) {
        const int points = kv.value()["every"] | 0;
        every = static_cast<uint8_t>(points < 0 ? 0 : points > 50 ? 50 : points);
      }
      mask |= static_cast<uint16_t>(1u << e);
      // "app": "<bin>" routes the event to a dessen app's own queue (read mode)
      // or launches it (launch mode) instead of a network request/download.
      if (kv.value()["app"].is<const char*>()) {
        appMask |= static_cast<uint16_t>(1u << e);
        const bool replaceEob =
            e == static_cast<int>(Event::ReaderEnd) && strcmp(kv.value()["replaces"] | "", "end of book") == 0;
        // Replacing the EOB screen means opening the app at the last page, so it
        // implies launch mode even if the manifest omits it.
        if (replaceEob || opensApp(kv.value()["mode"] | "read")) {
          // Honour the declared binary; keep it a bare in-dir filename so it can
          // not traverse out of the plugin.
          const char* bin = kv.value()["app"] | "";
          const bool bare = bin[0] && !strpbrk(bin, "/\\") && strcmp(bin, ".") && strcmp(bin, "..") &&
                            strlen(bin) < sizeof(launchBin);
          const char* want = bare ? bin : "";
          // One launch binary per plugin (saves a per-event table): a handler
          // naming a different one is not launched instead of opening the wrong app.
          // The end-of-book replacement keeps it whatever comes first in the
          // manifest: the launches of the other binary give way to it.
          if (launchMask && strcmp(want, launchBin) != 0 && replaceEob) {
            LOG_ERR("PEVT", "%s: end of book launches a second binary; other launches ignored", entry.name.c_str());
            launchMask = 0;
            backgroundMask = 0;
          }
          if (launchMask && strcmp(want, launchBin) != 0) {
            LOG_ERR("PEVT", "%s: %s launches a second binary; launch ignored", entry.name.c_str(), kv.key().c_str());
          } else {
            launchMask |= static_cast<uint16_t>(1u << e);
            strncpy(launchBin, want, sizeof(launchBin) - 1);
            if (replaceEob)
              replacesEob = true;
            else if (strcmp(kv.value()["mode"] | "read", "background") == 0)
              backgroundMask |= static_cast<uint16_t>(1u << e);
          }
        }
      }
      if (kv.value()["connect"] | false) connectMask |= static_cast<uint16_t>(1u << e);
      const char* requiredMeta = requireMeta | "";
      if (requiredMeta[0] != '\0') metaHashes[e] = metaKeyHash(requiredMeta);
    }
    // sleep.enter exists to act before the chip powers down (sleep image,
    // pre-sleep sync), so subscribing implies "connect": true; requiring the
    // flag would make the common case silently defer to the next session.
    if (mask & eventBit(Event::SleepEnter)) connectMask |= eventBit(Event::SleepEnter);
    if (mask == 0) continue;
    Subscriber& sub = subscribers[slot++];
    // Lengths checked above, so these copy whole strings.
    strncpy(sub.name, entry.name.c_str(), sizeof(sub.name) - 1);
    strncpy(sub.dir, entry.dir.c_str(), sizeof(sub.dir) - 1);
    sub.mask = mask;
    sub.connectMask = connectMask;
    sub.appMask = appMask;
    sub.launchMask = launchMask;
    sub.backgroundMask = backgroundMask;
    sub.replacesEob = replacesEob;
    sub.every = every;
    memcpy(sub.launchBin, launchBin, sizeof(launchBin));
    memcpy(sub.metaKeyHash, metaHashes, sizeof(metaHashes));
    LOG_DBG("PEVT", "%s subscribes mask=0x%03x", sub.name, sub.mask);
  }
}

bool anySubscriber(const Event e) {
  for (const auto& sub : subscribers) {
    if (sub.name[0] != '\0' && (sub.mask & eventBit(e))) return true;
  }
  return false;
}

bool anyEndOfBookReplacer() {
  for (const auto& sub : subscribers) {
    if (sub.name[0] != '\0' && sub.replacesEob) return true;
  }
  return false;
}

uint16_t subscriptionMask(const char* plugin) {
  for (const auto& sub : subscribers) {
    if (sub.name[0] != '\0' && strcmp(sub.name, plugin) == 0) return sub.mask;
  }
  return 0;
}

bool wantsConnectAny() {
  for (const auto& sub : subscribers) {
    if (sub.name[0] == '\0' || sub.connectMask == 0) continue;
    std::string raw;
    if (!Storage.readFileToString("PEVT", outboxPath(sub), MAX_OUTBOX_BYTES + MAX_EVENT_LINE, raw)) continue;
    for (size_t i = 0; i < static_cast<size_t>(Event::COUNT); i++) {
      if (!(sub.connectMask & eventBit(static_cast<Event>(i)))) continue;
      char eventField[48];
      snprintf(eventField, sizeof(eventField), "\"e\":\"%s\"", EVENT_NAMES[i]);
      if (raw.find(eventField) != std::string::npos) return true;
    }
  }
  return false;
}

bool emit(const Event e, const Var* vars, const size_t varCount) {
  if (!anySubscriber(e)) return false;

  // One line: {"e":"reader.exit","id":"3fa9c21b-7","ts":1734212345,"vars":{"book":"...","percent":"74"}}
  JsonDocument doc;
  doc["e"] = EVENT_NAMES[static_cast<size_t>(e)];
  // Unique id for server-side dedupe of at-least-once delivery: a per-boot
  // nonce plus an in-session counter, unique across queued events and reboots
  // without an SD read-modify-write per event. ts alone repeats (1-second
  // resolution, and 0 whenever the clock was never set).
  static const uint32_t bootNonce = esp_random();
  static uint32_t seq = 0;
  char id[24];
  snprintf(id, sizeof(id), "%08lx-%lu", static_cast<unsigned long>(bootNonce), static_cast<unsigned long>(++seq));
  doc["id"] = id;
  // Best-effort unix time: 0 when the clock was never set (no RTC, no NTP yet).
  doc["ts"] = static_cast<long long>(time(nullptr));
  JsonObject varsObj = doc["vars"].to<JsonObject>();
  for (size_t i = 0; i < varCount; i++) {
    varsObj[vars[i].key] = vars[i].value;
  }
  std::string line;
  line.reserve(160);
  serializeJson(doc, line);
  line += '\n';
  if (line.size() > MAX_EVENT_LINE) {
    LOG_ERR("PEVT", "event line too large (%u); dropped", static_cast<unsigned>(line.size()));
    return false;
  }

  // The book's sidecar, read once and shared by every filtered handler.
  const char* book = eventBook(doc["vars"]);
  pluginhttp::Headers meta;
  bool metaLoaded = false;
  bool armedReplacer = false;  // a "replaces: end of book" handler actually fired and launched
  for (const auto& sub : subscribers) {
    if (!handsEvent(sub, e)) continue;
    const uint32_t wanted = sub.metaKeyHash[static_cast<size_t>(e)];
    // Filtered at queue time, so other books' events take no outbox space
    // and never make the sleep path bring WiFi up.
    if (!bookHasMeta(book, wanted, meta, metaLoaded)) continue;
    // Launch mode: once the event is in the app's queue, the UI loop is asked to
    // open the app. First wins.
    std::string& launchPath = e == Event::SleepEnter ? sleepAppPath
                              : callerRunsApp(e)     ? callerAppPath
                                                     : pendingLaunchPath;
    const bool inBackground = !callerRunsApp(e) && e != Event::SleepEnter && (sub.backgroundMask & eventBit(e));
    std::string target;
    if ((sub.launchMask & eventBit(e)) && (inBackground || launchPath.empty())) {
      target = launchTarget(sub);
      // A missing binary must not take the handoff: the event stays queued, but
      // the firmware's own end-of-book handling runs.
      if (!Storage.exists(target.c_str())) {
        LOG_ERR("PEVT", "%s: launch target %s missing", sub.name, target.c_str());
        target.clear();
      }
    }
    // Sync Progress is handed to one app, and only that app is told: another
    // plugin's app, or KOReader's sync when no app takes it, would leave a
    // request behind for a later run.
    if (e == Event::ReaderSync && target.empty()) continue;
    const std::string path = (sub.appMask & eventBit(e)) ? appOutboxPath(sub) : outboxPath(sub);
    HalFile file = Storage.open(path.c_str(), O_WRONLY | O_CREAT | O_APPEND);
    if (!file || !file.isOpen()) {
      LOG_ERR("PEVT", "%s: outbox open failed", sub.name);
      continue;
    }
    if (file.fileSize() > MAX_OUTBOX_BYTES) {
      // Drop-oldest wholesale (see MAX_OUTBOX_BYTES).
      file.close();  // explicit: remove follows on the same path
      Storage.remove(path.c_str());
      file = Storage.open(path.c_str(), O_WRONLY | O_CREAT | O_APPEND);
      if (!file || !file.isOpen()) continue;
      LOG_DBG("PEVT", "%s: outbox over cap, dropped", sub.name);
    }
    const uint64_t before = file.fileSize64();
    const bool appended = file.write(reinterpret_cast<const uint8_t*>(line.data()), line.size()) == line.size();
    if (!appended) {
      // A torn line would glue the next event onto it and the drain would drop
      // both as corrupt: cut back to the last complete line, losing only this one.
      LOG_ERR("PEVT", "%s: short outbox append; event dropped", sub.name);
      file.truncate(before);
    }
    file.flush();
    // Only once the append actually landed: a rolled-back short write would open
    // the app with no event to read.
    if (!appended || target.empty()) continue;
    if (inBackground) {
      backgroundLaunch = {std::move(target), path, line, 0, e};
      continue;
    }
    if (callerRunsApp(e)) callerLaunch = {target, path, line, 0, e};
    launchPath = std::move(target);
    // An EOB replacement really took the handoff (replacesEob is a plugin-wide
    // flag, so also require this to be the reader.end event).
    if (sub.replacesEob && e == Event::ReaderEnd) armedReplacer = true;
  }
  return armedReplacer;
}

std::string takePendingLaunch() {
  std::string p;
  p.swap(pendingLaunchPath);
  return p;
}

BackgroundLaunch takeBackgroundLaunch() { return std::exchange(backgroundLaunch, {}); }

bool BackgroundLaunch::requeue() const {
  JsonDocument doc;
  if (deserializeJson(doc, line) != DeserializationError::Ok) return false;
  doc["ts"] = static_cast<long long>(time(nullptr));
  std::string again;
  again.reserve(line.size() + 4);
  serializeJson(doc, again);
  again += '\n';
  HalFile file = Storage.open(outbox.c_str(), O_WRONLY | O_CREAT | O_APPEND);
  if (!file || !file.isOpen()) return false;
  const uint64_t before = file.fileSize64();
  const bool appended = file.write(reinterpret_cast<const uint8_t*>(again.data()), again.size()) == again.size();
  if (!appended) {
    // As in emit(): a torn line would glue the next event onto it.
    LOG_ERR("PEVT", "short app queue append; retry dropped");
    file.truncate(before);
  }
  file.close();
  return appended;
}

bool BackgroundLaunch::granted() const {
  if (app.empty() || event == Event::COUNT) return false;
  const uint16_t bit = eventBit(event);
  for (const auto& sub : subscribers) {
    if (sub.name[0] == '\0' || !(sub.launchMask & bit)) continue;
    // One that runs behind the screen has to still be a background handler.
    if (!callerRunsApp(event) && !(sub.backgroundMask & bit)) continue;
    if (launchTarget(sub) == app) return true;
  }
  return false;
}

std::string takeSleepApp() {
  std::string p;
  p.swap(sleepAppPath);
  return p;
}

namespace {
BackgroundLaunch appFor(const Event e, const Var* vars, const size_t varCount) {
  callerLaunch = {};
  emit(e, vars, varCount);
  callerAppPath.clear();
  BackgroundLaunch launch;
  std::swap(launch, callerLaunch);
  return launch;
}
}  // namespace

std::string callerApp(const Event e, const char* book) {
  if (!callerRunsApp(e)) return {};
  const uint16_t bit = eventBit(e);
  pluginhttp::Headers meta;
  bool metaLoaded = false;
  // emit()'s choice: the first launch handler for the book whose binary is there.
  for (const auto& sub : subscribers) {
    if (!handsEvent(sub, e) || !(sub.launchMask & bit)) continue;
    if (!bookHasMeta(book, sub.metaKeyHash[static_cast<size_t>(e)], meta, metaLoaded)) continue;
    std::string target = launchTarget(sub);
    if (Storage.exists(target.c_str())) return target;
  }
  return {};
}

BackgroundLaunch appForOpening(const char* book) {
  const Var vars[] = {{"book", book}};
  return appFor(Event::ReaderOpening, vars, 1);
}

std::string appForSync(const char* book) {
  const Var vars[] = {{"book", book}};
  return appFor(Event::ReaderSync, vars, 1).app;
}

int progressInterval(const char* book) {
  int interval = -1;
  pluginhttp::Headers meta;
  bool metaLoaded = false;
  for (auto& sub : subscribers) {
    // The book was opened: every handler counts from here.
    sub.progressBook = false;
    sub.progressDue = false;
    sub.progressMark = ReadingMark{};
    if (sub.name[0] == '\0' || !(sub.launchMask & eventBit(Event::ReaderProgress))) continue;
    // Only the handlers that take this book's events set its pace.
    if (!bookHasMeta(book, sub.metaKeyHash[static_cast<size_t>(Event::ReaderProgress)], meta, metaLoaded)) continue;
    sub.progressBook = true;
    // Each chapter wins over percentage points: 0 is the smallest.
    if (interval < 0 || sub.every < interval) interval = sub.every;
  }
  return interval;
}

bool progressDue(const int spine, const int page, const int progressBp) {
  bool due = false;
  for (auto& sub : subscribers) {
    sub.progressDue = sub.progressBook && sub.progressMark.due(sub.every, spine, page, progressBp);
    due = due || sub.progressDue;
  }
  return due;
}

BackgroundLaunch appForProgress(const char* book, const char* percent, const char* endPercent) {
  const Var vars[] = {{"book", book}, {"percent", percent}, {"end_percent", endPercent}};
  BackgroundLaunch launch = appFor(Event::ReaderProgress, vars, 3);
  for (auto& sub : subscribers) sub.progressDue = false;  // told once
  return launch;
}

namespace {

// The manifest subset a drain needs: the handlers plus the token/config/auth
// vocabulary shared with the catalog browser.
struct DrainManifest {
  std::string tokenFile, tokenPath, configFile;
  std::string authType, authTokenPath;
  pluginhttp::RequestSpec authReq;
  struct Handler {
    int event = -1;
    pluginhttp::RequestSpec req;
    std::string toast;
    // "download" variant: the response streams to `dest` on SD (e.g. a fresh
    // sleep image) instead of being read as an acknowledgement.
    std::string dest;
    bool isDownload() const { return !dest.empty(); }
  };
  std::vector<Handler> handlers;
  bool hasPasswordGrant() const { return authType == "password" && !authReq.url.empty(); }
};

// False only when device.json cannot be read or parsed; a manifest that parses
// but declares no runnable handlers returns true with out.handlers empty.
bool loadDrainManifest(const Subscriber& sub, DrainManifest& out) {
  std::string raw;
  if (!Storage.readFileToString("PEVT", std::string(sub.dir) + "/device.json", MAX_MANIFEST_SIZE, raw)) return false;
  // Filtered parse: the drain runs at the heap-worst moments (sleep entry,
  // web session), so only the sections it reads are materialized.
  JsonDocument filter;
  filter["token"] = true;
  filter["config"] = true;
  filter["auth"] = true;
  filter["events"] = true;
  JsonDocument doc;
  if (deserializeJson(doc, raw, DeserializationOption::Filter(filter)) != DeserializationError::Ok) return false;

  out.tokenFile = pluginhttp::inPluginDir(sub.dir, doc["token"]["file"] | "");
  out.tokenPath = doc["token"]["path"] | "token";
  out.configFile = pluginhttp::inPluginDir(sub.dir, doc["config"]["file"] | "");
  JsonVariantConst auth = doc["auth"];
  out.authType = auth["type"] | "device_code";
  pluginhttp::readRequest(auth["request"], "POST", out.authReq);
  out.authTokenPath = auth["token_path"] | "access_token";

  out.handlers.reserve(2);
  for (JsonPairConst kv : doc["events"].as<JsonObjectConst>()) {
    const int e = eventFromName(kv.key().c_str());
    if (e < 0) continue;
    DrainManifest::Handler h;
    h.event = e;
    JsonVariantConst dl = kv.value()["download"];
    if (dl["url"].as<const char*>()) {
      pluginhttp::readRequest(dl, "GET", h.req);
      h.dest = dl["dest"] | "";
      if (h.dest.empty()) continue;  // a download without a destination is meaningless
    } else {
      pluginhttp::readRequest(kv.value()["request"], "POST", h.req);
    }
    h.toast = kv.value()["toast"] | "";
    if (!h.req.url.empty()) out.handlers.push_back(std::move(h));
  }
  return true;
}

// {token}, {cfg.*}, {meta.*}, and {event.*} from the queued line's vars
// object. `config` and `meta` hold pre-built patterns ("{cfg.KEY}" /
// "{meta.KEY}") so the keys are not re-concatenated for every template.
std::string drainSubstituted(std::string tpl, const std::string& token, const pluginhttp::Headers& config,
                             const pluginhttp::Headers& meta, JsonVariantConst vars, const long long ts,
                             const char* id) {
  pluginhttp::substituteAll(tpl, "{token}", token);
  for (const auto& kv : config) pluginhttp::substituteAll(tpl, kv.first.c_str(), kv.second);
  for (const auto& kv : meta) pluginhttp::substituteAll(tpl, kv.first.c_str(), kv.second);
  char tsBuf[16];
  snprintf(tsBuf, sizeof(tsBuf), "%lld", ts);
  pluginhttp::substituteAll(tpl, "{event.ts}", tsBuf);
  pluginhttp::substituteAll(tpl, "{event.id}", id);
  for (JsonPairConst kv : vars.as<JsonObjectConst>()) {
    pluginhttp::substituteAll(tpl, (std::string("{event.") + kv.key().c_str() + "}").c_str(),
                              pluginhttp::variantToString(kv.value()));
  }
  return tpl;
}

// Replays one queued line. True = delivered (drop the line); false = transport
// or auth failure (keep it for the next drain). A line with no matching
// handler counts as delivered so a manifest edit can't wedge the queue.
// `token` is shared across the drain: a 401-minted refresh persists to the
// remaining lines instead of re-minting per line.
bool deliverLine(const DrainManifest& mf, const std::string& lineText, std::string& token,
                 const pluginhttp::Headers& config, GfxRenderer* renderer, DrainBudget& budget) {
  JsonDocument doc;
  if (deserializeJson(doc, lineText) != DeserializationError::Ok) return true;  // corrupt line: drop
  const int e = eventFromName(doc["e"] | "");
  const DrainManifest::Handler* handler = nullptr;
  for (const auto& h : mf.handlers) {
    if (h.event == e) {
      handler = &h;
      break;
    }
  }
  if (!handler) return true;

  JsonVariantConst vars = doc["vars"];
  const long long ts = doc["ts"] | 0LL;
  // Lines queued by pre-id firmware substitute {event.id} as empty.
  const char* id = doc["id"] | "";

  // Book-scoped events expose the book's plugin sidecar ("<book>.meta.json",
  // flat fields written at download time) as {meta.*} variables, e.g. a
  // service book id for a sync handler.
  pluginhttp::Headers meta;
  const char* book = eventBook(vars);
  if (book[0] != '\0') {
    pluginhttp::loadConfigFile(std::string(book) + ".meta.json", meta);
    for (auto& kv : meta) kv.first = "{meta." + kv.first + "}";
  }

  // The final allowed operation may finish; count exhaustion only blocks starts.
  const std::function<bool()> shouldAbort = budget.hasDeadline()
                                                ? std::function<bool()>([&budget] { return !budget.timeAvailable(); })
                                                : std::function<bool()>{};
  const auto run = [&](const std::string& tok) {
    pluginhttp::Headers headers;
    headers.reserve(handler->req.headers.size());
    for (const auto& h : handler->req.headers) {
      headers.emplace_back(h.first, drainSubstituted(h.second, tok, config, meta, vars, ts, id));
    }
    if (handler->isDownload()) {
      const std::string dest = drainSubstituted(handler->dest, tok, config, meta, vars, ts, id);
      // Substituted fields must not climb out of the tree or land on a
      // credential store (same guard as the catalog sidecar writer).
      if (!protectedpaths::isPluginPath(dest)) {
        LOG_ERR("PEVT", "unsafe download dest rejected: %s", dest.c_str());
        return 200;  // treat as delivered: retrying can never fix the manifest
      }
      // Generous for images (a 4-bit 800x480 BMP is ~192KB), still bounded.
      constexpr size_t MAX_EVENT_DOWNLOAD = 1024 * 1024;
      // Stream to a sibling temp and swap it in only on a clean 2xx, so a
      // 404/500 error body can never replace an existing dest (e.g. /sleep.bmp).
      const std::string tmp = dest + ".part";
      if (!budget.beginAttempt()) return -1;
      const int st = pluginhttp::requestToFile(
          nullptr, drainSubstituted(handler->req.url, tok, config, meta, vars, ts, id), handler->req.method,
          drainSubstituted(handler->req.body, tok, config, meta, vars, ts, id), headers, tmp.c_str(),
          MAX_EVENT_DOWNLOAD, shouldAbort);
      if (st >= 200 && st < 300) {
        // rename won't overwrite an existing file, so park the old dest as a
        // backup and restore it if the swap fails: a failed commit must not
        // lose both the old file and the fresh download. -1 (local failure,
        // same convention as pluginhttp) keeps the line queued for retry.
        const std::string bak = dest + ".bak";
        Storage.remove(bak.c_str());
        const bool hadDest = Storage.exists(dest.c_str());
        if (hadDest && !Storage.rename(dest.c_str(), bak.c_str())) {
          Storage.remove(tmp.c_str());
          return -1;
        }
        if (!Storage.rename(tmp.c_str(), dest.c_str())) {
          Storage.remove(tmp.c_str());
          if (hadDest && !Storage.rename(bak.c_str(), dest.c_str())) {
            LOG_ERR("PEVT", "restore of %s failed", dest.c_str());
          }
          return -1;
        }
        Storage.remove(bak.c_str());
        sleepImageChanged(dest.c_str());
        if (library::isLibraryBookFile(dest)) library::markLibraryIndexDirty();
      } else {
        Storage.remove(tmp.c_str());
      }
      return st;
    }
    if (!budget.beginAttempt()) return -1;
    String response;
    return pluginhttp::request(nullptr, drainSubstituted(handler->req.url, tok, config, meta, vars, ts, id),
                               handler->req.method,
                               drainSubstituted(handler->req.body, tok, config, meta, vars, ts, id), headers, response,
                               MAX_EVENT_RESPONSE, nullptr, shouldAbort);
  };

  int status = run(token);
  // A password-grant token expires; on 401/403 mint a fresh one and retry once.
  if ((status == 401 || status == 403) && mf.hasPasswordGrant() && budget.beginAttempt()) {
    std::string minted;
    // Same template vocabulary as the delivery request (e.g. a {cfg.*} client
    // secret in an auth header).
    pluginhttp::Headers authHeaders;
    authHeaders.reserve(mf.authReq.headers.size());
    for (const auto& h : mf.authReq.headers) {
      authHeaders.emplace_back(h.first, drainSubstituted(h.second, token, config, meta, vars, ts, id));
    }
    if (pluginhttp::mintPasswordToken(nullptr, drainSubstituted(mf.authReq.url, token, config, meta, vars, ts, id),
                                      mf.authReq.method,
                                      drainSubstituted(mf.authReq.body, token, config, meta, vars, ts, id), authHeaders,
                                      mf.authTokenPath, minted, shouldAbort)) {
      pluginhttp::saveTokenToFile(mf.tokenFile, mf.tokenPath, minted);
      token = minted;
      status = run(token);
    }
  }
  if (status < 200 || status >= 300) return false;

  if (renderer && !handler->toast.empty()) {
    GUI.drawPopup(*renderer, drainSubstituted(handler->toast, token, config, meta, vars, ts, id).c_str());
  }
  return true;
}

}  // namespace

void drain(GfxRenderer* renderer, const size_t maxEvents, const DrainLimits limits) {
  size_t remainingEvents = maxEvents;
  DrainBudget budget(limits.maxAttempts, limits.maxElapsedMs,
                     []() -> uint32_t { return static_cast<uint32_t>(millis()); });
  for (const auto& sub : subscribers) {
    if (remainingEvents == 0 || !budget.available()) break;
    if (sub.name[0] == '\0') continue;
    const std::string path = outboxPath(sub);
    if (!Storage.exists(path.c_str())) continue;

    std::string raw;
    if (!Storage.readFileToString("PEVT", path, MAX_OUTBOX_BYTES + MAX_EVENT_LINE, raw)) continue;

    DrainManifest mf;
    // Unreadable or malformed right now (SD fault, a half-written manifest):
    // keep the queue for the next drain.
    if (!loadDrainManifest(sub, mf)) continue;
    if (mf.handlers.empty()) {
      // Subscribed but no runnable handlers (JS-only consumer, or manifest
      // edited away): the queue would never advance, so clear it.
      Storage.remove(path.c_str());
      continue;
    }
    std::string token;
    pluginhttp::Headers config;
    pluginhttp::loadTokenFromFile(mf.tokenFile, mf.tokenPath, token);
    pluginhttp::loadConfigFile(mf.configFile, config);
    // Pre-build the substitution patterns (see drainSubstituted).
    for (auto& kv : config) kv.first = "{cfg." + kv.first + "}";

    // Walk lines; stop at the first failure so order is preserved.
    size_t pos = 0;
    bool stalled = false;
    while (pos < raw.size() && remainingEvents > 0 && budget.available() && !stalled) {
      size_t nl = raw.find('\n', pos);
      if (nl == std::string::npos) nl = raw.size();
      const std::string lineText = raw.substr(pos, nl - pos);
      if (!lineText.empty()) {
        if (deliverLine(mf, lineText, token, config, renderer, budget)) {
          remainingEvents--;
        } else {
          stalled = true;
          break;
        }
      }
      pos = nl + 1;
    }

    if (pos >= raw.size() && !stalled) {
      Storage.remove(path.c_str());
    } else if (pos > 0) {
      // Rewrite the unprocessed tail so delivered events are not replayed.
      // writeFile keeps the old outbox if the rewrite fails: replaying delivered
      // events beats losing undelivered ones.
      if (!Storage.writeFile(path.c_str(), String(raw.c_str() + pos))) {
        LOG_ERR("PEVT", "%s: outbox rewrite failed", sub.name);
      }
    }
    LOG_DBG("PEVT", "%s: drained (stalled=%d)", sub.name, stalled);
  }
}

}  // namespace pluginevents
