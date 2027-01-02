#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

class GfxRenderer;
namespace PluginLocations {
struct Entry;
}

// Firmware event hooks for SD plugins.
//
// The firmware emits a small whitelisted set of events; a plugin's device.json
// subscribes by declaring an "events" section whose handlers are the same
// declarative request objects the catalog vocabulary uses:
//
//   "events": {
//     "reader.exit": {
//       "request": { "method": "POST", "url": "https://...", "headers": {...},
//                    "body": "{\"book\":\"{event.book}\",\"pct\":{event.percent}}" },
//       "toast": "Synced {event.book}"
//     },
//     "sleep.enter": {
//       "download": { "url": "https://.../daily.bmp", "dest": "/sleep.bmp" }
//     }
//   }
//
// A handler is a "request" (response discarded; an acknowledgement), a
// "download" (response streamed to `dest` on SD, e.g. a sleep image), or an
// "app" (a dessen app). An app handler declares "app": "<bin>" plus
//   "mode": "read"   — the event is queued to <plugin dir>/app-events.jsonl and
//                      the app reads/clears that file itself next time it runs
//                      (default); or
//   "mode": "launch" — same queue, and the event opens the app full-screen now.
//                      For "sleep.enter" it runs unseen once the sleep screen is
//                      up, with WiFi joined (takeSleepApp()).
// A "reader.end" app handler may also set "replaces": "end of book": reaching
// the last page then opens the app full-screen IN PLACE OF the firmware's
// end-of-book menu (implies launch). The app owns that screen and offers its
// own actions (it can launch another book or exit via syscalls). A plugin opens
// one binary: handlers naming another are not launched, and when they name a
// different one from this replacement, it is they that give way.
// App events never touch the network outbox, so drain() neither delivers nor
// deletes them.
// "reader.opening" is for app handlers that open the app only: it runs behind the
// first page, and may move the place. Any other handler wants reader.open.
// "reader.sync" and "reader.progress" are for launch-mode app handlers too. Both
// close the book for the app's memory and open it again when the app ends. The
// first takes Sync Progress over for its books. The second has an "every" of
// "chapter" (default) or 1 to 50 percentage points, and its app runs unseen
// (DessenAppActivity). WiFi is not joined for it: the app joins when it needs to.
// "require_meta": "<key>" queues an event for that handler only when the
// event's book ("book", or "path" for book.downloaded) has a sidecar with a
// non-empty value for the key.
//
// Execution is deferred: plugin handlers need the network, and events mostly
// fire with WiFi down (leaving the reader, entering sleep). emit() appends one
// JSON line to the plugin's SD outbox (<plugin dir>/events.jsonl) and costs
// nothing beyond that; drain() later replays queued events through the
// declared requests whenever the device is already online. Substitution in
// url/body/headers/toast: {token}, {cfg.KEY}, and the event's {event.*} vars.
//
// sleep.enter exists to act before the chip powers down (a fresh sleep image,
// a pre-sleep progress push), so subscribing implies "connect": true: the
// sleep path brings WiFi up to deliver it at sleep entry rather than waiting
// for the next online session. Delivery stays at-least-once — a failed
// sleep-time drain leaves the events queued for the next drain.
//
// Whitelist only: unknown names in a manifest are ignored with a log line, so
// manifests written against newer firmware degrade gracefully. Event names are
// a compatibility promise (semantic, not activity class names).
namespace pluginevents {

enum class Event : uint8_t {
  ReaderOpen,      // "reader.open"      vars: book
  ReaderExit,      // "reader.exit"      vars: book, percent, end_percent
  ReaderSession,   // "reader.session"   vars: book, document, active-session summary
  BookDownloaded,  // "book.downloaded"  vars: path, title, plugin
  SleepEnter,      // "sleep.enter"      vars: book, percent, end_percent when sleeping from a reader, else none
  ReaderEnd,       // "reader.end"       vars: book, percent, end_percent — fired once when the last page is reached
  ReaderOpening,   // "reader.opening"   vars: book — its first page is up; not when it only comes back
  ReaderSync,      // "reader.sync"      vars: book — Sync Progress was picked, for an app that does it
  ReaderProgress,  // "reader.progress"  vars: book, percent, end_percent — read on by "every"
  COUNT
};

struct Var {
  const char* key;    // name inside {event.*}, e.g. "book"
  const char* value;  // NUL-terminated UTF-8
};

// Re-reads every installed plugin's device.json "events" section into the
// static subscription table. Cheap relative to its callers (a handful of small
// SD reads); call at boot and whenever plugins may have changed (plugin list
// opened, web-server session ended).
void refreshSubscriptions();

// Same, reusing a scan the caller already made (the plugin picker's discovery
// pass) so the SD plugin roots are walked once per screen entry.
void refreshSubscriptions(const std::vector<PluginLocations::Entry>& discovered);

// True when at least one plugin subscribes to `e` (a few string compares).
bool anySubscriber(Event e);

// True when some plugin's "reader.end" handler is marked "replaces": "end of
// book" — the reader then launches that app at the last page instead of drawing
// the firmware end-of-book menu. Reflects the last refreshSubscriptions().
bool anyEndOfBookReplacer();

// Bit per Event the named plugin subscribes to (0 = none), for disclosing
// what leaves the device. Reflects the last refreshSubscriptions().
uint16_t subscriptionMask(const char* plugin);

// True when any queued event belongs to a handler marked "connect": true
// (sleep.enter subscriptions imply it; see above): the sleep path may then
// bring WiFi up, bounded, so delivery happens before the chip powers down
// (e.g. a fresh sleep image) instead of in the next online session.
bool wantsConnectAny();

// Appends the event to each subscribing plugin's outbox. No-op without
// subscribers. An outbox over the size cap is dropped wholesale first (the
// newest events carry the current state; stale ones are worthless by then).
// Returns true only when a "reader.end" "replaces": "end of book" handler
// actually fired (passed metadata filtering) and armed its launch — the caller
// uses this to take over the end-of-book screen, versus merely being subscribed.
bool emit(Event e, const Var* vars, size_t varCount);

// Replays queued events synchronously while WiFi is connected. maxEvents caps
// delivered lines; failures stay queued. Limits default to none (0 = off); all
// plugins share the operation count and the deadline, including auth mint and
// retry. Blocking SDK DNS/TCP connect can exceed the deadline.
// A non-null renderer shows the handler's toast after a successful request.
struct DrainLimits {
  size_t maxAttempts = 0;     // 0 disables the operation count limit
  uint32_t maxElapsedMs = 0;  // 0 disables the cooperative deadline
};
void drain(GfxRenderer* renderer, size_t maxEvents = 4, DrainLimits limits = {});

// Path to the app.bin a launch-mode handler ("mode": "launch") just armed, or
// "" if none. The UI loop calls this each tick and opens the app; one launch is
// buffered at a time, and sleep.enter never arms one (no UI then).
std::string takePendingLaunch();

// The same for a handler with "mode": "background", whose app runs behind whatever
// is on the screen once the reader has been left alone for a moment. The newest
// event wins. requeue() puts its event in the app's queue again, dated now, for a
// run that starts late or was interrupted.
// granted() asks the subscriptions as they are now: a launch that waited across
// a plugin update runs only while the manifest still has that event open the app.
struct BackgroundLaunch {
  std::string app;  // "" = none
  std::string outbox;
  std::string line;
  uint8_t tries = 0;
  Event event = Event::COUNT;
  bool requeue() const;
  bool granted() const;
};
BackgroundLaunch takeBackgroundLaunch();

// Path to the app a launch-mode "sleep.enter" handler armed, or "" if none. The
// sleep path takes it once the sleep screen is up and runs it without a screen.
std::string takeSleepApp();

// The app appForOpening(), appForSync() or appForProgress() would hand back for
// this book now (`e` is their event), without queueing anything: the caller
// checks that the run can start, then emits. "" = none (any other event too).
std::string callerApp(Event e, const char* book);

// Emits "reader.opening" once a book's first page is up. Returns the app to run
// behind it with its event, for a retry (an empty app: none). It never arms
// takePendingLaunch().
BackgroundLaunch appForOpening(const char* book);

// Emits "reader.sync". Returns the path of the app that syncs this book, or "".
// Only that app's queue gets the event: with none, Sync Progress stays KOReader's.
std::string appForSync(const char* book);

// The smallest "every" a "reader.progress" handler for this book asks for
// (ReadingMark), or -1 without one. Handlers whose "require_meta" the book does
// not have are left out, so this reads the book's sidecar: ask once per book,
// as it opens. It also notes those handlers for progressDue(), each counting
// from here.
int progressInterval(const char* book);

// True when the reading reached the next mark of at least one of the book's
// handlers, each by its own "every" (ReadingMark); ask on each new page. Those
// handlers, and only they, get the next appForProgress() and callerApp(ReaderProgress).
bool progressDue(int spine, int page, int progressBp);

// Emits "reader.progress" to the handlers progressDue() found due. Returns the app
// to run behind the page with its event, as appForOpening() does.
BackgroundLaunch appForProgress(const char* book, const char* percent, const char* endPercent);

}  // namespace pluginevents
