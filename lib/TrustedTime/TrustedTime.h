#pragma once

#include <cstdint>

// A monotonic floor under the system clock, for loan-expiry enforcement.
//
// The ESP32-C3 keeps time through deep sleep but loses it on power-off, so a
// cold boot starts near epoch 0 and a date-based check would never fire
// offline. Two things lift the clock off that: a battery-backed RTC, seeded
// into the system clock at boot through adopt() — the RTC keeps running
// across power-off, so it is the only real clock while Wi-Fi is down — and
// SNTP whenever Wi-Fi is up. Between those, this module persists the last
// known-good time in NVS (on-flash, not on the removable SD card), restores it
// into the system clock after a cold boot left the clock unset, and never lets
// trustedNow() report earlier than it, so trusted time only moves forward across
// power cycles. The system clock itself may step back: an SNTP correction, or
// an RTC reading behind the floor.
//
// The floor can lag real time while the device sits powered off; it can never
// run behind a moment the device has already seen. Enforcement that needs a
// trustworthy "now" uses trustedNow() and fails closed when it returns 0.
namespace trustedtime {

// Restore the persisted floor: into trustedNow() always, and into the system
// clock only after a cold boot left it unset. Call once at boot, before anything
// reads time().
void init();

// Seed the system clock from a battery-backed RTC epoch. Call at boot, before
// init(), which then raises trustedNow() to the persisted floor without
// rewinding the clock, so an RTC reading behind the floor stays in time().
// Deep sleep keeps the system clock, so a clock that is already running is
// never rewound to an older RTC reading; ignored when the epoch falls outside
// the plausible 2025-2100 window or runs more than a year ahead of the
// persisted floor (a chip reading that far ahead is faulty, and the floor
// never lowers again).
void adopt(int64_t epoch);

// Persist the floor when the clock advanced past it. Cheap (one NVS read,
// a write only when it moved). Call at sleep entry and after a time sync.
void note();

// Kick off a non-blocking SNTP sync; the sync callback persists the floor.
// Call whenever a Wi-Fi station connection comes up. No-op while running.
void startSync();

// Blocking SNTP sync with a deadline, for callers that need the wall clock
// right now (e.g. progress-sync timestamps). Returns true when synced.
bool syncNow(uint32_t timeoutMs);

// Epoch seconds when the clock is trustworthy (a plausible present-day
// value, restored or synced), else 0. Never earlier than a time already seen
// this boot or restored from the floor, so a backward clock step cannot undo
// an expiry. Callers enforcing a date fail closed on 0.
int64_t trustedNow();

// True for an epoch inside the plausible 2025-2100 window: anything outside
// was never set, or is a fault.
bool plausible(int64_t epoch);

// Epoch seconds from the system clock once it is set (plausible), else 0.
// Unlike trustedNow() it follows the clock back when SNTP corrects a clock that
// ran ahead, so it suits timestamps, not enforcement.
int64_t systemNow();

// Seconds the time syncs of this boot have moved the system clock beyond the
// time that passed (negative: back). systemNow() minus this is the clock as it
// read before any sync this boot corrected it.
int64_t syncCorrection();

// systemNow() and syncCorrection() read together, so a sync cannot land between
// the two reads. False while the clock is not set.
bool syncedClock(int64_t& now, int64_t& correction);

}  // namespace trustedtime
