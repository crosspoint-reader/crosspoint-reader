#pragma once

// ReaderUtils' header body names only this ActivityManager entry point. The
// real ActivityManager is not compiled into this target (it needs FreeRTOS and
// the full activity graph); activity-frame behaviour is covered separately.
class ActivityManager {
 public:
  void goToFileBrowser(const char*) {}
};
