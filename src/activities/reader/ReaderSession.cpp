#include "ReaderSession.h"

#include <algorithm>

namespace {
constexpr uint32_t MIN_DWELL_SECONDS = 2;
constexpr uint32_t MAX_DWELL_SECONDS = 1800;
}  // namespace

uint16_t ReaderSession::clampProgress(const int progressBp) {
  return static_cast<uint16_t>(std::clamp(progressBp, 0, 10000));
}

void ReaderSession::noteTurn(const bool forward, const bool succeeded) {
#if XTC_ZOOM_SUPPORTED
  pendingForward.store(forward && succeeded, std::memory_order_release);
#else
  pendingForward = forward && succeeded;
#endif
}

#if XTC_ZOOM_SUPPORTED
void ReaderSession::onRenderComplete(const uint32_t monotonicMs, const int64_t trustedEpoch, const int progressBp) {
  completeRender(monotonicMs, trustedEpoch, progressBp, false, 0);
}

void ReaderSession::onRenderComplete(const uint32_t monotonicMs, const int64_t trustedEpoch, const int progressBp,
                                     const uint32_t pageIdentity) {
  completeRender(monotonicMs, trustedEpoch, progressBp, true, pageIdentity);
}

void ReaderSession::completeRender(const uint32_t monotonicMs, const int64_t trustedEpoch, const int progressBp,
                                   const bool usePageIdentity, const uint32_t pageIdentity) {
#else
void ReaderSession::onRenderComplete(const uint32_t monotonicMs, const int64_t trustedEpoch, const int progressBp) {
#endif
  const uint16_t progress = clampProgress(progressBp);
#if XTC_ZOOM_SUPPORTED
  const bool completedForward = pendingForward.exchange(false, std::memory_order_acq_rel);
#else
  const bool completedForward = pendingForward;
  pendingForward = false;
#endif
  if (completedForward && hasAnchor && anchorEpoch > 0) {
    const uint32_t elapsedSeconds = (monotonicMs - anchorMs) / 1000;
    if (elapsedSeconds >= MIN_DWELL_SECONDS) {
      const uint32_t contribution = std::min(elapsedSeconds, MAX_DWELL_SECONDS);
      if (duration == 0) {
        startEpoch = anchorEpoch;
        startProgress = anchorProgress;
        endProgress = anchorProgress;
      }
      duration += contribution;
      endProgress = std::max(endProgress, progress);
    }
  }

#if XTC_ZOOM_SUPPORTED
  // Same-page redraws retain dwell; navigation must not commit the same interval twice.
  const bool samePage = !completedForward && usePageIdentity && hasIdentity && hasAnchor && anchorEpoch > 0 &&
                        anchorIdentity == pageIdentity;
  if (!samePage) {
    anchorMs = monotonicMs;
    anchorEpoch = trustedEpoch;
    anchorProgress = progress;
    hasAnchor = true;
  }

  if (usePageIdentity) {
    anchorIdentity = pageIdentity;
    hasIdentity = true;
  } else {
    hasIdentity = false;
  }
#else
  anchorMs = monotonicMs;
  anchorEpoch = trustedEpoch;
  anchorProgress = progress;
  hasAnchor = true;
#endif
}

#if XTC_ZOOM_SUPPORTED
void ReaderSession::restartDwell(const uint32_t monotonicMs, const int64_t trustedEpoch) {
  if (!hasAnchor || trustedEpoch <= 0) return;

  anchorMs = monotonicMs;
  anchorEpoch = trustedEpoch;
}

void ReaderSession::cancelPendingTurn() { pendingForward.store(false, std::memory_order_release); }
#endif

void ReaderSession::reset() {
  anchorMs = 0;
  anchorEpoch = 0;
  startEpoch = 0;
  duration = 0;
  anchorProgress = 0;
  startProgress = 0;
  endProgress = 0;
  hasAnchor = false;
#if XTC_ZOOM_SUPPORTED
  anchorIdentity = 0;
  hasIdentity = false;
  pendingForward.store(false, std::memory_order_release);
#else
  pendingForward = false;
#endif
}
