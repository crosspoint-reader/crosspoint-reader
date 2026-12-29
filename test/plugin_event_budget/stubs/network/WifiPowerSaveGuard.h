#pragma once
// User-provided constructor keeps -Wunused-variable quiet, as for the real guard.
struct WifiPowerSaveGuard {
  WifiPowerSaveGuard() {}
};
