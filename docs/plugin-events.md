# Plugin events and the book metadata sidecar

Two firmware surfaces that let SD plugins react to what happens on the reader
and attach service data to books, while keeping all service knowledge out of
the firmware. They compose with the other plugin surfaces documented in
`sd-plugins.md`.

- **Events**: the firmware records a small whitelisted set of moments
  (a reading session ended, the device is going to sleep, ...) into a per-plugin
  queue on the SD card, and later replays them through HTTP request templates
  the plugin declared in its `device.json` — no browser, no plugin code
  running on the device.
- **The sidecar**: a small JSON file next to a book
  (`<book path>.meta.json`) where plugins record fields like a service book
  id at download time. Its fields ride along with KOSync progress uploads and
  are available to event handlers as substitution variables.

## Why delivery is deferred

Plugin event handlers need the network, and most events fire with WiFi down
(leaving a book, entering sleep). So `emit` only appends one JSON line to the
plugin's outbox (`<plugin dir>/events.jsonl`) — an SD append, nothing more —
and the queue is drained through the declared requests whenever the device is
already online: on any WiFi connection (the selection/auto-connect completion
in `WifiSelectionActivity`), when the File Transfer web server comes up in Join
Network mode, or on the way into sleep. Delivery is at-least-once and in order;
every queued line carries a unique `id` (a per-boot nonce plus a counter, so it
never repeats across queued events or reboots) — dedupe on `{event.id}`
server-side if it matters.

Event subscriptions need a plugin folder name of at most 23 bytes, with the
full folder path (root included) within 63 bytes; a plugin past either limit
is logged and not subscribed.

`sleep.enter` gets special timing: it exists to act before the chip powers
down (a fresh sleep image, a pre-sleep progress push), so the sleep path
actively brings WiFi up to deliver it at sleep entry instead of waiting for
the next online session. See "sleep.enter delivery" below.

## The event whitelist

Event names are a compatibility promise: they are semantic ("a reading session
ended"), never internal activity names, and manifests can only bind to names
on this list. Unknown names are ignored with a log line, so a manifest written
against newer firmware degrades gracefully on older firmware.

| Event             | Fires when                                             | Variables                            |
| ----------------- | ------------------------------------------------------ | ------------------------------------ |
| `reader.open`     | A book is opened (EPUB/TXT/XTC)                        | `book` (SD path)                     |
| `reader.opening`  | A book was opened and its first page is up; dessen apps only, see "Checking a book as it opens" | `book` |
| `reader.sync`     | **Sync Progress** is picked in a book; dessen apps only, see "Syncing from the reader" | `book` |
| `reader.progress` | The book was read on by `every`; dessen apps only, see "Syncing from the reader" | `book`, `percent`, `end_percent` |
| `reader.exit`     | The reader is left (home, sleep, another activity)     | `book`, `percent`, `end_percent`     |
| `reader.session`  | An active-reading summary is flushed before sleep/exit | fields documented below              |
| `book.downloaded` | An on-device catalog download completed                | `path`, `title`, `plugin`            |
| `sleep.enter`     | The device begins entering deep sleep                  | `book`, `percent`, `end_percent` when sleeping out of a reader, else none |

`percent` and `end_percent` are whole-book progress, 0-100, sent as strings
like all event variables. In EPUB and TXT books, `percent` is measured at the
top of the visible page, so it can stay below 100 on the last page.
`end_percent` is measured at the bottom of the visible page, rounded down, and
is `100` only on the last page and on the end-of-book screen: a book is
finished when `end_percent` is `100`. In XTC books both values count the
visible page as read. `end_percent` is not related to `reader.session`'s
`end_progress_bp`, which is the progress when a reading session ended.

`sleep.enter` carries the reader snapshot because sleeping straight out of a
book is the common flow, and the reader's own `reader.exit` fires after the
sleep-time drain: binding a progress-sync handler to both events means the
current position is pushed on the sleep connection, not the next one.

### `reader.session` contract

All values are strings in the event's `vars` object:

| Variable | Meaning |
|---|---|
| `book` | SD path |
| `document` | binary KOSync partial-MD5, exactly 32 lowercase hex characters |
| `start_time` | Unix epoch at the start of the first counted dwell, from the clock chip (the status bar clock) while it holds a plausible date, else the trusted clock |
| `end_time` | compact active end, exactly `start_time + duration_seconds` |
| `duration_seconds` | sum of counted active dwell seconds |
| `start_progress_bp` | first counted whole-book progress, 0..10000 basis points |
| `end_progress_bp` | monotonic-clamped final progress, 0..10000 basis points |
| `progress_scale` | literal `10000` |

Only successful ordinary forward turns count. A displayed page contributes
when it remains visible for at least 2 seconds; one dwell is capped at 1800
seconds. Reverse turns, chapter skips, failed turns, and shorter displays are
excluded and re-anchor the timer. At least 10 active seconds and a valid
positive start time are required. EPUB retains basis-point precision; TXT/XTC
may report whole-percent steps. The file is hashed only for an emit-worthy
summary, and only when a subscriber exists or KOSync document matching is
set to Binary.

The firmware also appends every emit-worthy summary to its own history,
`/.crosspoint/reading_sessions.jsonl`, with or without a subscriber. That
history is what **Sync Progress** uploads to a CrossPoint Sync server. Its
`doc` field follows the KOSync document matching setting, so it can differ
from the binary `document` that plugins receive. Each line also stores the
book's SD path and title so the file can be read on its own; those two fields
are never uploaded.

`end_time` is deliberately not the wall-clock time of the last interaction.
Idle gaps are removed, so it always equals `start_time + duration_seconds` and
is greater than `start_time` for every emitted session. The envelope
`event.ts` remains the actual emission time.

The pre-sleep activity hook queues and resets this event immediately before
`sleep.enter` and the sleep drain. Normal reader teardown calls the same
idempotent flush as a fallback, so direct-from-reader sleep queues it exactly
once and can deliver it on that same sleep.

A generic consumer can expand one summary into two distinct points without
firmware knowing the destination schema:

```json
[
  {"time": "{event.start_time}", "progress_bp": "{event.start_progress_bp}", "duration": "{event.duration_seconds}"},
  {"time": "{event.end_time}", "progress_bp": "{event.end_progress_bp}", "duration": "0"}
]
```

The distinct compact timestamps avoid a uniqueness collision even when the
two progress values are equal. Preserve at-least-once delivery and deduplicate
replayed points by the consumer's natural document/time key.

## Declaring handlers in `device.json`

```json
"events": {
  "reader.exit": {
    "request": {
      "method": "POST",
      "url": "{cfg.server}/api/progress",
      "headers": { "Authorization": "Bearer {token}" },
      "body": "{\"book\":\"{event.book}\",\"pct\":{event.percent},\"id\":\"{meta.bookfusion_id}\",\"ts\":{event.ts}}"
    },
    "toast": "Synced {event.book}"
  },
  "sleep.enter": {
    "download": { "url": "{cfg.server}/daily.bmp", "dest": "/sleep.bmp" }
  }
}
```

One handler per event. A handler is either:

- **`request`** — `url`, `method` (default `POST`), `headers`, `body`. The
  response is an acknowledgement: any 2xx counts as delivered, the body is
  discarded (8KB cap).
- **`download`** — `url`, `method` (default `GET`), `headers`, `dest`. The
  response streams straight to `dest` on the SD card (1MB cap, never buffered
  in RAM). `dest` must be an absolute path without `..`. The example above
  fetches a fresh sleep image: the sleep-entry drain runs before the sleep
  screen renders, and the CUSTOM sleep mode reads `/sleep.bmp` first, so the
  fetched image appears on that very sleep. Downloading a book file (`.epub`,
  `.txt`, `.md`, `.xtc`) also marks the Library index stale, so the book
  appears the next time the Library opens. Hidden files and folders don't
  mark it.

Optional per handler:

- **`toast`** — a template shown as the standard popup after the request
  succeeds, when a screen is available (sleep entry, web-server session).
- **`require_meta`** — a sidecar key, e.g. `"require_meta": "bookfusion_id"`.
  The event is queued for this handler only when the event's book (`book`, or
  `path` for `book.downloaded`) has a metadata sidecar where that key holds a
  non-empty string or a whole number (decimals and `true`/`false` do not
  match). Other books' events are not queued at all, so they cost no outbox
  space, no request, and no WiFi bring-up at sleep. An event without a book
  (`sleep.enter` outside a reader) is not queued, and neither is one whose
  sidecar cannot be read. The sidecar is read when the event fires, so write
  it before the book is opened. A handler whose `require_meta` is not a
  string is ignored, so a wrong type cannot turn the filter off.
- **`connect`** — normally the drain only runs when the device is already
  online. `"connect": true` opts a handler into WiFi bring-up at **sleep entry
  only**. Subscribing to `sleep.enter` sets that opt-in for you, so a
  `sleep.enter` handler never needs the key (it is still accepted, and ignored
  as redundant). Other events must declare it explicitly.

## Running an app behind the screen

`"mode": "background"` runs the app like `"launch"`, but shows nothing: the page
or Home stays on the panel, and the app takes the screen only when it waits for
input (`dsn_wait_event`), to ask something.

```json
"events": {
  "reader.exit": { "app": "app.bin", "mode": "background", "require_meta": "bookfusion_id" }
}
```

- What the app drew last goes up as it starts to wait, so draw only the
  question, and no progress messages.
- A button ends the run at once, or as soon as the request under way is done,
  and then does what it does on the screen behind. A run ended this way is
  tried up to three times in all, so an app must leave its files usable at any
  step.
- It is left out below 20% battery, when memory is short, and for half an hour
  after a run found no network. It has 60 seconds. Opening another screen ends it.
- For `reader.exit` and others that can fire anywhere, it waits until Home, the
  Library or the file browser was left alone for 2 seconds. The newest event wins.
  An event that had to wait is queued a second time with the same `id` and the
  time of the run as `ts`.

## Checking a book as it opens

`reader.opening` runs an app behind the first page, in EPUB books. It takes
nothing but an app, and always in the background (`"launch"` means the same):

```json
"events": {
  "reader.opening": { "app": "app.bin", "mode": "background", "require_meta": "bookfusion_id" }
}
```

The reader saves the place and closes the book to make room, and opens it again
at the place then on the card, so the app can move it. If the app showed nothing
and left the place alone, the page is not redrawn. Unlike `reader.open` it does
not fire when the reader comes back by itself, after a sync or a restart for
memory; it does on a wake into a book.

## Syncing from the reader

Two events let a plugin sync the open book without the reader leaving it. Both
take nothing but a dessen app, in EPUB books:

```json
"events": {
  "reader.sync": { "app": "app.bin", "mode": "launch", "require_meta": "bookfusion_id" },
  "reader.progress": { "app": "app.bin", "mode": "background", "every": "chapter", "require_meta": "bookfusion_id" }
}
```

For either, the reader saves the place, closes the book to make room, runs the
app, and opens the book again at the place then on the card, so the app can
move it. `reader.exit` does not fire, and neither does `reader.opening` when the
book comes back. The event goes in the app's queue only once the app is sure to
run: when it cannot start (short of memory, or the place could not be saved),
nothing is queued, for these and for `reader.opening`.

**`reader.sync`** takes over **Sync Progress** in the reader menu (and a button
set to it) for the books it matches; any other book goes to the KOReader server
as before. Only the app that takes it gets the event in its queue: a second
plugin that matches the book gets nothing, and with its app missing the book goes
to the KOReader server and nothing is queued. The app has the screen, as if opened from Home. If it used WiFi, the device restarts straight into the book.

**`reader.progress`** fires as the book is read on. `"every"` is `"chapter"`
(the default), or whole-book percentage points from 1 to 50.

- A chapter counts from its second page, since the first is often only passed
  on the way to another. Going back, and catching up again, does not count.
- Each handler keeps its own pace, counted from where the book opened: when two
  plugins take a book, one each chapter and one every 10 points, each is told
  only at its own marks. When both are due on the same page, both get the event
  and the first plugin's app runs.
- It waits until a page has been up for 2 seconds, and is passed over while
  pages turn by themselves, in a footnote, while a Bluetooth page turner is
  connected, and on the end-of-book screen.
- The app runs in the background (see above), behind the page.

## sleep.enter delivery

At sleep entry the device drains queued events for any opted-in handler that has
something queued, not only handlers subscribed to `sleep.enter`. So a
`reader.session` handler that declares `"connect": true` is delivered on the same
sleep that ends the reading turn.

If WiFi is not already up, the device brings it up for the drain: with battery at
least 20% and a saved network in range (the last-connected one is preferred;
with several saved networks a scan picks one), it shows a popup, joins with a
10-second deadline, drains, and proceeds to sleep. Both
sleep paths use a per-drain budget shared across plugins: four caller HTTP
operations and a 15-second **cooperative** window measured from the start of
the drain, after joining.
A delivery request, password-token mint after 401/403, and its retry consume
three operations; failed operations count too. SDK-internal connection retries,
TLS fallback, redirects and handshakes are not counted separately. The existing
cap of four delivered lines is independent of the operation budget. The web
server and WiFi-selection drains retain their existing delivered-line limit.

The SDK polls cancellation during HTTP waits and TLS handshakes, but its blocking
DNS/TCP connect can exceed this window. WiFi join and SD I/O also have no hard
bound from the drain. These settings do not guarantee wall-clock latency or
energy use. Cancellation while a request is waiting or transferring fails that
response, and a download does not replace the existing file. A response that
completed is kept, even if the window expires right after it; the SD commit can
also run past the window.
File contents are not validated by this budget.

### Running an app at sleep

A handler can name a dessen app in place of a request:

```json
"events": {
  "sleep.enter": { "app": "app.bin", "mode": "launch", "require_meta": "bookfusion_id" }
}
```

The app then runs once, without a screen, after the sleep screen is up. Use it
where a fixed request is not enough: a sync that has to ask the server before it
overwrites a place, for example. The event is in the app's `app-events.jsonl`
(with the `reader.exit` that follows it, if the plugin takes that too), so the
app can tell this run from one its user started.

- Nothing it draws is shown. Where it would wait for input (`dsn_wait_event`) it
  is ended, and text input is cancelled. `dsn_open_book` and the like do nothing.
- WiFi is joined first, under the same rules as above. If it cannot be, the app
  does not run and the event waits in its queue.
- It has 30 seconds, looked at between steps: a request under way completes.
- One app runs per sleep. A second plugin's event waits in its own queue.
- It does not run on a Picco on USB power, as sync on sleep does not.

### Failure and retry

A failed join, low battery or a failed delivery leaves queued events for a later
drain. Delivery remains at-least-once: a remote effect can precede cancellation
of its local acknowledgement, so servers should deduplicate by `{event.id}`.
A handler whose action only made sense for one sleep should tolerate or ignore
a late retry, for example by checking `{event.ts}`. Plugins keep their scan
order; earlier backlogs or repeated failures can consume the budget on every
drain and indefinitely defer later plugins. The budget provides no fairness or
eventual-delivery guarantee.

Auth reuses the catalog vocabulary from the same `device.json`: `{token}` is
read from the declared token file. On a 401/403, a `"password"`-type auth section
mints a fresh token and retries once if the shared budget permits each operation.

## Substitution variables

Templates in `url`, `headers`, `body`, `dest`, and `toast` substitute:

| Variable       | Source                                                          |
| -------------- | --------------------------------------------------------------- |
| `{token}`      | The plugin's token file (see `device.json` `token` section)      |
| `{cfg.KEY}`    | The plugin's flat config file (`config` section)                 |
| `{event.NAME}` | The event's variables (see the whitelist table)                  |
| `{event.ts}`   | Unix time when the event fired; 0 if the clock was never set     |
| `{event.id}`   | Unique event id, stable across delivery retries (dedupe key)     |
| `{meta.KEY}`   | The book's metadata sidecar, for events that carry a `book` (or `path`, for `book.downloaded`) |

Values are inserted as they are. Before a request is sent, spaces, control
characters, and non-ASCII bytes in its URL are percent-encoded; `&`, `?`, `#`,
`+` and `/` inside a value are not, and events have no `_enc` forms.

Unmatched variables substitute as nothing was replaced (the literal `{...}`
text is sent), so servers should tolerate or reject malformed values.

## The book metadata sidecar

Convention: a flat JSON file next to the book, `<book path>.meta.json`:

```json
{ "bookfusion_id": "36835", "source": "bookfusion" }
```

**Writers.** Anything that can already write small SD files:

- the on-device catalog's `sidecar` mechanism (`device.json` download section)
  at download time,
- browser-side plugin JS via `POST /api/plugin-fs`,
- a computer, by hand — it is just a file.

**Namespace your keys.** All plugins share one sidecar per book and the last
writer of a key wins. Use `bookfusion_id`, not `id`.

**Consumers.**

1. **KOSync progress uploads.** When *Send book metadata* is enabled in the
   KOSync settings, the sidecar's fields are merged verbatim into the
   `metadata` object of every progress upload (the reserved keys `filename`,
   `title`, `authors` cannot be overridden). Third-party KOSync servers ignore
   unknown fields; a custom sync server can route progress to a service using
   e.g. `metadata.bookfusion_id` — the firmware never learns what any key
   means.
2. **Event handlers**, via `{meta.*}` as above.
3. **Handler filters**, via `require_meta` (see above).

Fields are flat strings, numbers, or booleans with a 2KB read cap. KOSync
uploads carry them with their JSON types; `{meta.*}` templates see strings
and whole numbers as text, and decimals and booleans as empty. Null and
nested values are ignored. Structured service data
belongs on the service's server, keyed by the id in the sidecar.

## Delivery semantics and limits

- At-least-once, in order per plugin. The drain stops at the first failed
  delivery so a later event never overtakes an earlier one; delivered events
  are removed, the rest wait for the next drain.
- A corrupt queue line, or a line whose event no longer has a handler, counts
  as delivered — a manifest edit cannot wedge the queue.
- The subscription table is rebuilt at boot, when the Plugins setting is
  changed, each time Home → Plugins opens, after an on-device catalog
  installs a bundle, and when a File Transfer session ends. Leaving USB
  Drive reboots the device, so a plugin added or removed mid-session is
  picked up without a manual restart.

| Limit                          | Value                          |
| ------------------------------ | ------------------------------ |
| Outbox size                    | 4KB per plugin, then dropped wholesale (newest events describe current state; stale ones are worthless by then) |
| Event line                     | 512 bytes                      |
| Request response               | 8KB (discarded)                |
| Download                       | 1MB, streamed to SD            |
| Subscribed plugins             | 8                              |
| Delivered lines per drain      | 4 (remaining lines stay queued) |
| Sleep drain HTTP operations    | 4, including failed requests, auth mint and retry |
| Sleep drain elapsed window     | 15 seconds, cooperative; DNS/TCP can exceed it |
| Sidecar / config / token files | 2KB each                       |

## Worked example: hands-free progress sync

A sync plugin writes a service id to the sidecar when it fetches a book, and
binds a request to `reader.session` with `"connect": true`. The user reads
offline for a week and
presses sleep: the device queues the event with the current percent, joins the
saved network for a few seconds, POSTs
the compact active-session summary to the plugin's server, shows
"Synced", and goes to sleep. Nothing was tapped, no browser was involved, and
the firmware contains no mention of the service.
