#pragma once

#include <atomic>
#include <cstdint>

#include "XtcZoomBuild.h"

// Fixed-scalar active-reading summary. The owner reports turn outcomes before
// render and completed pages after render; no allocation or I/O occurs here.
class ReaderSession {
 public:
  // The owner reports the outcome of a navigation attempt before the render
  // that follows it. Skips/failed turns must pass false.
  void noteTurn(bool forward, bool succeeded);
  // Original per-render accounting. Every completed render starts a new dwell
  // anchor; EPUB keeps this behavior.
  void onRenderComplete(uint32_t monotonicMs, int64_t trustedEpoch, int progressBp);
#if XTC_ZOOM_SUPPORTED
  // Readers with an explicit page identity use this entry point so a
  // same-page redraw keeps the dwell anchor. A new identity starts one.
  void onRenderComplete(uint32_t monotonicMs, int64_t trustedEpoch, int progressBp, uint32_t pageIdentity);
  // Exclude a chapter-menu interval without discarding completed reading totals.
  void restartDwell(uint32_t monotonicMs, int64_t trustedEpoch);
  // Discard a turn note whose page transition was superseded before render.
  void cancelPendingTurn();
#endif
  void reset();

  bool isEmitWorthy() const { return startEpoch > 0 && duration >= 10 && endTime() > startEpoch; }
  int64_t startTime() const { return startEpoch; }
  int64_t endTime() const { return startEpoch > 0 ? startEpoch + duration : 0; }
  uint32_t durationSeconds() const { return duration; }
  uint16_t startProgressBp() const { return startProgress; }
  uint16_t endProgressBp() const { return endProgress; }

 private:
  static uint16_t clampProgress(int progressBp);
#if XTC_ZOOM_SUPPORTED
  void completeRender(uint32_t monotonicMs, int64_t trustedEpoch, int progressBp, bool usePageIdentity,
                      uint32_t pageIdentity);
#endif

  uint32_t anchorMs = 0;
  int64_t anchorEpoch = 0;
  int64_t startEpoch = 0;
  uint32_t duration = 0;
  uint16_t anchorProgress = 0;
  uint16_t startProgress = 0;
  uint16_t endProgress = 0;
  bool hasAnchor = false;
#if XTC_ZOOM_SUPPORTED
  uint32_t anchorIdentity = 0;
  bool hasIdentity = false;
  std::atomic<bool> pendingForward{false};
#else
  bool pendingForward = false;
#endif
};
