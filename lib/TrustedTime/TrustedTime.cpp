#include "TrustedTime.h"

#include <Arduino.h>
#include <Logging.h>
#include <Preferences.h>
#include <esp_sntp.h>

#include <cstdio>
#include <cstdlib>
#include <ctime>

namespace trustedtime {

namespace {

// Below this the clock was obviously never set (2025-01-01 UTC).
constexpr int64_t MIN_VALID_EPOCH = 1735689600LL;
// Above this a value is a fault, not a date (2100-01-01 UTC). Every supported
// RTC chip stops at 2099, so anything past this is a dead battery or a corrupt read --
// and the floor never lowers again, so adopting one would lock every real clock
// out from then on.
constexpr int64_t MAX_VALID_EPOCH = 4102444800LL;
// How far ahead of the persisted floor an RTC may read. A chip whose calendar is
// a year past what we have already trusted is faulty rather than right, and the
// days either side cover a long power-off: past this the clock stays on the
// floor until SNTP answers.
constexpr int64_t MAX_RTC_LEAD_SECS = 31536000LL;
// NVS wear guard: only rewrite the floor when it moved by at least this much.
constexpr int64_t MIN_ADVANCE_SECS = 60;

constexpr const char* PREFS_NAMESPACE = "cptime";
constexpr const char* PREFS_KEY = "floor";

// Latest time this boot has seen (or restored from NVS). trustedNow() never
// reports earlier, so a backward clock step (a bad SNTP answer, a manual set)
// cannot reopen an expired loan. Updated from the SNTP callback's lwIP task as
// well as the main task; 64-bit atomics are not lock-free on the C3.
int64_t ramFloor = 0;
portMUX_TYPE ramFloorLock = portMUX_INITIALIZER_UNLOCKED;

// The clock and millis() when they were last known to agree: init(), then each sync. Between syncs
// time() moves with millis(), so a sync's step is what it moved the clock beyond the elapsed time.
// Written from the SNTP callback's lwIP task, read from the main task.
int64_t anchorEpoch = 0;
unsigned long anchorMs = 0;
int64_t correction = 0;  // sum of this boot's sync steps
portMUX_TYPE syncLock = portMUX_INITIALIZER_UNLOCKED;

void setAnchor(const int64_t epoch, const unsigned long ms) {
  portENTER_CRITICAL(&syncLock);
  anchorEpoch = epoch;
  anchorMs = ms;
  portEXIT_CRITICAL(&syncLock);
}

// Raises the in-RAM floor to `value` if higher; returns the resulting floor.
int64_t raiseFloor(const int64_t value) {
  portENTER_CRITICAL(&ramFloorLock);
  if (value > ramFloor) ramFloor = value;
  const int64_t floor = ramFloor;
  portEXIT_CRITICAL(&ramFloorLock);
  return floor;
}

int64_t readFloor() {
  Preferences prefs;
  if (!prefs.begin(PREFS_NAMESPACE, /*readOnly=*/true)) return 0;
  const int64_t value = prefs.getLong64(PREFS_KEY, 0);
  prefs.end();
  return value;
}

void writeFloor(const int64_t value) {
  Preferences prefs;
  if (!prefs.begin(PREFS_NAMESPACE, /*readOnly=*/false)) return;
  prefs.putLong64(PREFS_KEY, value);
  prefs.end();
}

// SNTP sync callback (lwIP task context; Preferences/NVS is mutex-guarded).
void onTimeSynced(struct timeval* tv) {
  // The time SNTP set; the clock may be slewed after this in smooth mode, which nothing here enables.
  const int64_t now = tv ? static_cast<int64_t>(tv->tv_sec) : static_cast<int64_t>(time(nullptr));
  const unsigned long ms = millis();
  portENTER_CRITICAL(&syncLock);
  // A clock that was never set has no step worth recording: nothing was stamped with it.
  if (anchorEpoch >= MIN_VALID_EPOCH) correction += now - (anchorEpoch + static_cast<int64_t>((ms - anchorMs) / 1000));
  anchorEpoch = now;
  anchorMs = ms;
  portEXIT_CRITICAL(&syncLock);
  note();
}

void configureSntp() {
  // SNTP uses UTC epochs regardless of the display timezone. Copy TZ before
  // configTzTime replaces the environment entry, as HalClock::syncFromNTP does.
  const char* currentTz = getenv("TZ");
  char timezone[64];
  snprintf(timezone, sizeof(timezone), "%s", currentTz ? currentTz : "UTC0");
  configTzTime(timezone, "pool.ntp.org");
}

}  // namespace

void init() {
  sntp_set_time_sync_notification_cb(&onTimeSynced);
  const int64_t floor = readFloor();
  if (floor >= MIN_VALID_EPOCH) {
    raiseFloor(floor);
    // Only a cold boot, which reset the clock, resumes from the floor, so time keeps
    // moving forward across power cycles instead of restarting at epoch 0. A clock
    // that is already set stays as it is even when behind the floor: one deep sleep
    // kept may carry an SNTP correction made before the sleep, and an adopted RTC
    // reading is the chip's own time. trustedNow() still never reports earlier than
    // the floor.
    if (static_cast<int64_t>(time(nullptr)) < MIN_VALID_EPOCH) {
      timeval tv = {static_cast<time_t>(floor), 0};
      settimeofday(&tv, nullptr);
      LOG_DBG("TIME", "Clock restored to persisted floor");
    }
  }
  setAnchor(static_cast<int64_t>(time(nullptr)), millis());
}

void note() {
  const int64_t now = static_cast<int64_t>(time(nullptr));
  if (now < MIN_VALID_EPOCH) return;
  raiseFloor(now);
  if (now - readFloor() >= MIN_ADVANCE_SECS) writeFloor(now);
}

void adopt(const int64_t epoch) {
  // Out of range: leave the clock and the floor exactly as they are.
  if (epoch < MIN_VALID_EPOCH || epoch > MAX_VALID_EPOCH) return;
  // Compared against the persisted floor, not the in-RAM one: boot calls this
  // before init(), so the in-RAM floor is still empty and the persisted value is
  // the only record of a time this device has already lived through.
  const int64_t stored = readFloor();
  if (stored >= MIN_VALID_EPOCH && epoch - stored > MAX_RTC_LEAD_SECS) return;
  // Deep sleep keeps the system clock, so a wake arrives with a live clock and
  // an empty floor while the RTC may be the older reading: whichever is newer
  // wins, and only inside the supported window.
  const int64_t now = static_cast<int64_t>(time(nullptr));
  const bool nowPlausible = now >= MIN_VALID_EPOCH && now <= MAX_VALID_EPOCH;
  const int64_t candidate = nowPlausible && now > epoch ? now : epoch;
  if (candidate < raiseFloor(0)) return;  // never rewind below a time we already trust
  raiseFloor(candidate);
  timeval tv = {static_cast<time_t>(candidate), 0};
  settimeofday(&tv, nullptr);
  if (candidate - readFloor() >= MIN_ADVANCE_SECS) writeFloor(candidate);
}

void startSync() {
  if (esp_sntp_enabled()) return;  // running; the sync callback handles the rest
  configureSntp();
}

bool syncNow(const uint32_t timeoutMs) {
  // configureSntp() (configTzTime) restarts SNTP if already running.
  configureSntp();
  const unsigned long deadline = millis() + timeoutMs;
  while (sntp_get_sync_status() != SNTP_SYNC_STATUS_COMPLETED && static_cast<long>(deadline - millis()) > 0) {
    delay(100);
  }
  const bool synced = sntp_get_sync_status() == SNTP_SYNC_STATUS_COMPLETED;
  if (synced) note();
  return synced;
}

int64_t trustedNow() {
  const int64_t now = static_cast<int64_t>(time(nullptr));
  // Never earlier than a time already seen; 0 while neither is trustworthy.
  const int64_t floor = raiseFloor(now >= MIN_VALID_EPOCH ? now : 0);
  return floor >= MIN_VALID_EPOCH ? floor : 0;
}

bool plausible(const int64_t epoch) { return epoch >= MIN_VALID_EPOCH && epoch <= MAX_VALID_EPOCH; }

int64_t systemNow() {
  const int64_t now = static_cast<int64_t>(time(nullptr));
  return plausible(now) ? now : 0;
}

int64_t syncCorrection() {
  portENTER_CRITICAL(&syncLock);
  const int64_t value = correction;
  portEXIT_CRITICAL(&syncLock);
  return value;
}

bool syncedClock(int64_t& now, int64_t& sum) {
  // Both from the anchor, under the lock the sync callback takes, so a sync cannot land between them.
  portENTER_CRITICAL(&syncLock);
  now = anchorEpoch + static_cast<int64_t>((millis() - anchorMs) / 1000);
  sum = correction;
  portEXIT_CRITICAL(&syncLock);
  return plausible(now);
}

}  // namespace trustedtime
