#include "XtcReaderActivity.h"

#include <Arduino.h>
#include <FsHelpers.h>
#include <GfxRenderer.h>
#include <HalGPIO.h>
#include <HalStorage.h>
#include <I18n.h>
#include <Memory.h>
#include <TrustedTime.h>

#include <algorithm>

#include "CrossPointSettings.h"
#include "ProgressFile.h"
#include "ReaderActivity.h"
#include "ReaderUtils.h"
#include "XtcPageRender.h"
#include "XtcReaderChapterSelectionActivity.h"
#if XTC_ZOOM_SUPPORTED
#include "XtcReaderMenuActivity.h"
#endif
#include "components/UITheme.h"
#include "fontIds.h"

bool XtcReaderActivity::loadBook() {
#if XTC_ZOOM_SUPPORTED
  xtczoom::reset(zoom);
  zoomPage = UINT32_MAX;
  viewportDirty.store(true, std::memory_order_release);
  frontPressOwnedMask = 0;
  backHold = ButtonHold{};
  confirmHold = ButtonHold{};
  zoomFrontOnlyConsumed = false;
  pendingProgressPage.store(UINT32_MAX, std::memory_order_release);
  closing.store(false, std::memory_order_release);
  chapterMenuTracking = false;
#endif

  auto loadedXtc = makeUniqueNoThrow<Xtc>(bookPath, "/.crosspoint");
  if (!loadedXtc) {
    LOG_ERR("XTR", "Failed to allocate XTC object");
    return false;
  }
  if (!loadedXtc->load()) {
    LOG_ERR("XTR", "Failed to load XTC");
    return false;
  }
  xtc = std::move(loadedXtc);
  xtc->setupCacheDir();
  loadProgress();
  return true;
}

void XtcReaderActivity::openChapterSelection() { openChapterSelection(false); }

void XtcReaderActivity::openChapterSelection(const bool returnToMenu) {
  if (xtc && xtc->hasChapters() && !xtc->getChapters().empty()) {
#if XTC_ZOOM_SUPPORTED
    chapterMenuTracking = true;
#endif
    startActivityForResult(
        std::make_unique<XtcReaderChapterSelectionActivity>(renderer, mappedInput, xtc, currentPage.load()),
        [this, returnToMenu](const ActivityResult& result) {
#if XTC_ZOOM_SUPPORTED
          if (result.isCancelled && returnToMenu) {
            openReaderMenu();
            return;
          }
          const uint32_t menuClosedAt = static_cast<uint32_t>(millis());
          const bool cancelled = result.isCancelled;
          const uint32_t page = cancelled ? currentPage.load() : std::get<PageResult>(result.data).page;
          {
            RenderLock lock(*this);
            // Exclude chapter-menu time without losing completed reading totals.
            if (chapterMenuTracking) {
              readerSession.restartDwell(menuClosedAt, trustedtime::trustedNow());
              chapterMenuTracking = false;
            }
            if (!cancelled && page != currentPage.load()) {
              // A chapter jump supersedes a local turn waiting for render.
              readerSession.cancelPendingTurn();
              currentPage.store(page);
              markPageChanged(page);
            }
          }
          if (!cancelled) {
            requestUpdate();
          }
#else
          (void)returnToMenu;
          if (!result.isCancelled) {
            autoBottomPage.store(UINT32_MAX, std::memory_order_release);
            autoFitPage.store(UINT32_MAX, std::memory_order_release);
            currentPage.store(std::get<PageResult>(result.data).page);
            requestUpdate();
          }
#endif
        });
  }
}

#if XTC_ZOOM_SUPPORTED
void XtcReaderActivity::openReaderMenu() {
  if (!gpio.isXteinkDevice() || !xtc) {
    return;
  }

  {
    RenderLock lock(*this);
    chapterMenuTracking = true;
  }

  const bool hasChapters = xtc->hasChapters() && !xtc->getChapters().empty();
  auto menu = makeUniqueNoThrow<XtcReaderMenuActivity>(renderer, mappedInput, hasChapters);
  if (!menu) {
    LOG_ERR("XTR", "Failed to allocate XTC reader menu");
    RenderLock lock(*this);
    if (chapterMenuTracking) {
      readerSession.restartDwell(static_cast<uint32_t>(millis()), trustedtime::trustedNow());
      chapterMenuTracking = false;
    }
    return;
  }

  startActivityForResult(std::move(menu), [this](const ActivityResult& result) {
    const auto* menuResult = std::get_if<MenuResult>(&result.data);
    const bool hasChapters = xtc && xtc->hasChapters() && !xtc->getChapters().empty();
    if (!result.isCancelled && menuResult && hasChapters &&
        menuResult->action == static_cast<int>(XtcReaderMenuActivity::Action::Chapters)) {
      // Keep one dwell-exclusion interval alive across the menu and its chapter child.
      openChapterSelection(true);
      return;
    }

    const uint32_t menuClosedAt = static_cast<uint32_t>(millis());
    const int64_t menuClosedEpoch = trustedtime::trustedNow();
    bool redraw = false;
    {
      RenderLock lock(*this);
      if (chapterMenuTracking) {
        readerSession.restartDwell(menuClosedAt, menuClosedEpoch);
        chapterMenuTracking = false;
      }

      if (!result.isCancelled && menuResult) {
        if (menuResult->action == static_cast<int>(XtcReaderMenuActivity::Action::Zoom)) {
          setViewModeLocked(xtczoom::Mode::Zoom);
          redraw = true;
        } else if (menuResult->action == static_cast<int>(XtcReaderMenuActivity::Action::Rotation)) {
          zoom.rotation = xtczoom::Rotation::CounterClockwise;
          setViewModeLocked(xtczoom::Mode::Rotation);
          redraw = true;
        }
      }
    }

    if (redraw) {
      requestUpdate();
    }
  });
}

bool XtcReaderActivity::ensurePageViewportLocked() {
  if (!xtc) {
    return false;
  }

  const uint32_t page = currentPage.load();
  if (zoomPage == page && !viewportDirty.load(std::memory_order_acquire)) {
    return true;
  }

  xtc::PageInfo pageInfo;
  if (!xtc->getPageInfo(page, pageInfo)) {
    LOG_ERR("XTR", "Failed to get page %lu info: %s", page, xtc::errorToString(xtc->getLastError()));
    return false;
  }
  syncPageViewport(page, pageInfo.width, pageInfo.height, pageInfo.bitDepth);
  return true;
}

void XtcReaderActivity::setViewModeLocked(xtczoom::Mode mode) {
  zoom.mode = mode;
  pageEntry = PageEntry::Top;

  switch (mode) {
    case xtczoom::Mode::Normal:
    case xtczoom::Mode::Zoom:
      renderer.setOrientation(GfxRenderer::Orientation::Portrait);
      break;
    case xtczoom::Mode::Rotation:
      renderer.setOrientation(zoom.rotation == xtczoom::Rotation::Clockwise
                                  ? GfxRenderer::Orientation::LandscapeClockwise
                                  : GfxRenderer::Orientation::LandscapeCounterClockwise);
      break;
  }

  zoomPage = UINT32_MAX;
  viewportDirty.store(true, std::memory_order_release);
  if (xtc && !isAtEndOfBook()) {
    ensurePageViewportLocked();
  }
}

XtcReaderActivity::ButtonSample XtcReaderActivity::sampleZoomButton(const MappedInputManager::Button button,
                                                                    ButtonHold& hold) {
  const unsigned long now = millis();
  ButtonSample sample;
  sample.pressed = mappedInput.isPressed(button);
  sample.pressEdge = sample.pressed && mappedInput.wasPressed(button);
  sample.releaseEdge = mappedInput.wasReleasedForZoom(button) || (hold.longHandled && mappedInput.wasReleased(button));
  sample.longHandled = hold.longHandled;
  sample.zoomOwned = hold.zoomOwned;

  if (sample.pressed) {
    if (sample.pressEdge || !hold.tracked) {
      // Start locally if an edge was missed; the SDK timer may belong to another key.
      hold.startedAt = now;
      hold.tracked = true;
      hold.longHandled = false;
      hold.zoomOwned = zoom.mode != xtczoom::Mode::Normal && !isAtEndOfBook();
    }
    sample.zoomOwned = hold.zoomOwned;
    sample.heldMs = now - hold.startedAt;
  } else {
    if (hold.tracked) {
      sample.heldMs = now - hold.startedAt;
    }
    hold = ButtonHold{};
    // Keep release ownership visible to shared navigation for the rest of this frame.
    hold.zoomOwned = mappedInput.wasReleased(button) && sample.zoomOwned;
  }
  return sample;
}

bool XtcReaderActivity::applyZoomEventLocked(const xtczoom::ButtonEvent& event, bool& viewportChanged) {
  const xtczoom::Mode entryMode = SETTINGS.xtcLongConfirmAction == 1 ? xtczoom::Mode::Rotation : xtczoom::Mode::Zoom;
  // Validate geometry before mutating the view, using the same ownership policy.
  const xtczoom::Decision classified = xtczoom::classifyButton(zoom.mode, event, ReaderUtils::SKIP_HOLD_MS, entryMode);
  if (!classified.consumed) {
    return false;
  }

  xtczoom::PanDirection direction = xtczoom::PanDirection::Left;
  const bool needsGeometry = classified.action == xtczoom::Action::EnterZoom ||
                             classified.action == xtczoom::Action::EnterRotation ||
                             xtczoom::panDirectionFor(classified.action, direction);
  if (needsGeometry && !ensurePageViewportLocked()) {
    // A failed load must not reuse old geometry or leak the gesture into navigation.
    return true;
  }

  const xtczoom::Mode oldMode = zoom.mode;
  const xtczoom::Rotation oldRotation = zoom.rotation;
  const xtczoom::Decision decision = xtczoom::handleButton(zoom, event, ReaderUtils::SKIP_HOLD_MS, entryMode);
  if (oldMode != zoom.mode || oldRotation != zoom.rotation) {
    setViewModeLocked(zoom.mode);
  }

  const bool rotationPan = oldMode == xtczoom::Mode::Rotation && (classified.action == xtczoom::Action::PanUp ||
                                                                  classified.action == xtczoom::Action::PanDown);
  if (rotationPan) {
    handleRotationPanResultLocked(classified.action == xtczoom::Action::PanDown, decision.panResult, viewportChanged);
  } else {
    viewportChanged |= decision.viewportChanged;
  }
  return decision.consumed;
}

bool XtcReaderActivity::processFrontEdgesLocked(const bool frontsOwned, bool& viewportChanged) {
  bool consumed = false;
  const struct {
    MappedInputManager::Button mapped;
    xtczoom::Button button;
  } fronts[] = {
      {MappedInputManager::Button::Left, xtczoom::Button::FrontLeft},
      {MappedInputManager::Button::Right, xtczoom::Button::FrontRight},
  };

  for (const auto& front : fronts) {
    const bool pressed = mappedInput.wasPressed(front.mapped);
    const bool released = mappedInput.wasReleasedForZoom(front.mapped);
    if (!pressed && !released) {
      continue;
    }

    const uint8_t bit = frontOwnershipBit(front.button);
    if (released) {
      // At the end screen the reader mode remains active, but fresh gestures belong to its menu.
      if (frontsOwned) {
        xtczoom::ButtonEvent event;
        event.button = front.button;
        event.pressed = pressed;
        event.released = true;
        event.heldMs = mappedInput.getHeldTime();
        if (applyZoomEventLocked(event, viewportChanged)) {
          // Keep this consumed release out of shared front navigation if its
          // page-boundary pan entered the end state during this frame. The next
          // frame's reconciliation clears the bit once the release edge ends.
          if (!isAtEndOfBook()) {
            frontPressOwnedMask &= static_cast<uint8_t>(~bit);
          }
          consumed = true;
        }
      } else if ((frontPressOwnedMask & bit) != 0) {
        // Keep ownership through this frame so the release cannot also turn a page.
        // Reconciliation clears the bit next frame; independent side input survives.
        consumed = true;
      }
    } else if (frontsOwned) {
      // Ownership lasts through release, even if zoom exits in this press frame.
      frontPressOwnedMask |= bit;
      consumed = true;
    } else if ((frontPressOwnedMask & bit) != 0) {
      // A new press supersedes a gesture whose release was missed.
      frontPressOwnedMask &= static_cast<uint8_t>(~bit);
    }
  }

  return consumed;
}

void XtcReaderActivity::reconcileFrontOwnership() {
  // Clear missed releases, but keep this frame's release for normal ownership handling.
  if ((frontPressOwnedMask & kFrontLeftOwned) != 0 && !mappedInput.isPressed(MappedInputManager::Button::Left) &&
      !mappedInput.wasReleasedForZoom(MappedInputManager::Button::Left)) {
    frontPressOwnedMask &= static_cast<uint8_t>(~kFrontLeftOwned);
  }
  if ((frontPressOwnedMask & kFrontRightOwned) != 0 && !mappedInput.isPressed(MappedInputManager::Button::Right) &&
      !mappedInput.wasReleasedForZoom(MappedInputManager::Button::Right)) {
    frontPressOwnedMask &= static_cast<uint8_t>(~kFrontRightOwned);
  }
}

bool XtcReaderActivity::handleZoomInput() {
  // Check the runtime profile before claiming any gesture in combined builds.
  if (!gpio.isXteinkDevice() || !xtc || closing.load(std::memory_order_acquire)) {
    return false;
  }

  // Confirm/Back must not inherit an already-held side button's age.
  const ButtonSample confirm = sampleZoomButton(MappedInputManager::Button::Confirm, confirmHold);
  const ButtonSample back = sampleZoomButton(MappedInputManager::Button::Back, backHold);

  const unsigned long holdMs = ReaderUtils::SKIP_HOLD_MS;
  const xtczoom::Mode mode = zoom.mode;
  const bool atEnd = isAtEndOfBook();
  const bool frontsOwned = mode != xtczoom::Mode::Normal && !atEnd;
  const bool inactiveOwnedGesture =
      mode == xtczoom::Mode::Normal && ((confirm.zoomOwned && (confirm.pressed || confirm.releaseEdge)) ||
                                        (back.zoomOwned && (back.pressed || back.releaseEdge)));

  reconcileFrontOwnership();

  const bool leftFrontEdge = mappedInput.wasPressed(MappedInputManager::Button::Left) ||
                             mappedInput.wasReleasedForZoom(MappedInputManager::Button::Left);
  const bool rightFrontEdge = mappedInput.wasPressed(MappedInputManager::Button::Right) ||
                              mappedInput.wasReleasedForZoom(MappedInputManager::Button::Right);
  const bool hasFrontEdge = leftFrontEdge || rightFrontEdge;
  // Unowned front clicks retain the normal reader path without waiting for refresh.
  const bool hasZoomFrontWork = frontsOwned ? hasFrontEdge
                                            : ((leftFrontEdge && (frontPressOwnedMask & kFrontLeftOwned) != 0) ||
                                               (rightFrontEdge && (frontPressOwnedMask & kFrontRightOwned) != 0));

  zoomFrontOnlyConsumed = false;

  xtczoom::ButtonEvent event;
  bool hasBackConfirmEvent = false;
  bool eventNeedsLongPressLatch = false;
  bool consumeAppliedLongRelease = false;
  bool consumeBackPress = false;

  // Suppress a long gesture's release even if it escaped the shared release mask.
  if ((confirm.longHandled && confirm.releaseEdge) || (back.longHandled && back.releaseEdge)) {
    consumeAppliedLongRelease = true;
  }

  if (!atEnd && !consumeAppliedLongRelease && !inactiveOwnedGesture) {
    if (confirm.pressed && !confirm.longHandled && confirm.heldMs >= holdMs) {
      event.button = xtczoom::Button::Confirm;
      event.pressed = true;
      event.longPress = true;
      event.heldMs = confirm.heldMs;
      hasBackConfirmEvent = true;
      eventNeedsLongPressLatch = true;
    } else if (back.pressed && mode != xtczoom::Mode::Normal && !back.longHandled && back.heldMs >= holdMs) {
      event.button = xtczoom::Button::Back;
      event.pressed = true;
      event.longPress = true;
      event.heldMs = back.heldMs;
      hasBackConfirmEvent = true;
      eventNeedsLongPressLatch = true;
    } else {
      // Claim Back before shared navigation can test the SDK's group hold age.
      consumeBackPress = back.pressed && mode != xtczoom::Mode::Normal && !back.releaseEdge;

      const auto considerRelease = [&](const ButtonSample& sample, const xtczoom::Button button) {
        if (!sample.releaseEdge) {
          return;
        }
        xtczoom::ButtonEvent candidate;
        candidate.button = button;
        candidate.released = true;
        candidate.heldMs = sample.heldMs;

        // Only active-mode-owned edges may wait for the render lock.
        if (xtczoom::classifyButton(zoom.mode, candidate, holdMs).consumed) {
          event = candidate;
          hasBackConfirmEvent = true;
        }
      };

      // A touch Back swipe synthesizes Back press/release edges but belongs to
      // touch page navigation.
      if (!mappedInput.wasBackGesture()) {
        considerRelease(back, xtczoom::Button::Back);
      }
      if (!hasBackConfirmEvent) {
        considerRelease(confirm, xtczoom::Button::Confirm);
      }
    }
  }

  if (!hasBackConfirmEvent && !hasZoomFrontWork && !consumeAppliedLongRelease && !consumeBackPress &&
      !inactiveOwnedGesture) {
    return false;
  }

  bool backConfirmConsumed = false;
  bool frontConsumed = false;
  bool lockedAtEnd = false;
  bool viewportChanged = false;
  {
    // Local input may wait for refresh; a complete gesture during that wait can be missed.
    RenderLock lock(*this);
    if (closing.load(std::memory_order_acquire)) {
      return false;
    }

    // A remote turn may have reached the end screen while this event waited.
    // Revoke stale zoom ownership, but never claim a gesture begun at the end screen.
    lockedAtEnd = isAtEndOfBook();

    // Arm suppression only after revalidating ownership under the lock.
    if (consumeAppliedLongRelease || inactiveOwnedGesture) {
      backConfirmConsumed = true;
    }
    if (consumeBackPress && !lockedAtEnd) {
      backConfirmConsumed = true;
    }
    if (hasBackConfirmEvent && !lockedAtEnd) {
      if (eventNeedsLongPressLatch) {
        const auto mapped = event.button == xtczoom::Button::Confirm ? MappedInputManager::Button::Confirm
                                                                     : MappedInputManager::Button::Back;
        if (!mappedInput.wasLongPressedByButtonAge(mapped, holdMs)) {
          hasBackConfirmEvent = false;
        } else if (event.button == xtczoom::Button::Confirm) {
          confirmHold.longHandled = true;
          confirmHold.zoomOwned = true;
        } else {
          backHold.longHandled = true;
          backHold.zoomOwned = true;
        }
      }
      if (hasBackConfirmEvent) {
        backConfirmConsumed = applyZoomEventLocked(event, viewportChanged);
      }
    }

    // End owned gestures even on long-exit and end-screen frames.
    if (hasFrontEdge) {
      frontConsumed = processFrontEdgesLocked(frontsOwned && !lockedAtEnd, viewportChanged);
    }
  }

  // An independent side edge may still turn a page after consuming a front gesture.
  zoomFrontOnlyConsumed = !lockedAtEnd && !hasBackConfirmEvent &&
                          (frontConsumed || consumeBackPress || inactiveOwnedGesture || consumeAppliedLongRelease);

  if (viewportChanged) {
    requestUpdate();
  }
  return backConfirmConsumed || frontConsumed;
}

#endif

void XtcReaderActivity::syncPageViewport(const uint32_t page, const uint16_t pageWidth, const uint16_t pageHeight,
                                         const uint8_t bitDepth) {
  const ViewportBounds bounds = pageViewportBounds(bitDepth);
  bool force = viewportDirty.exchange(false, std::memory_order_acq_rel);
#if !XTC_ZOOM_SUPPORTED
  force |= autoBottomPage.load(std::memory_order_acquire) == page;
#endif
  if (!force && zoomPage == page && zoom.viewport.imageWidth == pageWidth && zoom.viewport.imageHeight == pageHeight &&
      zoom.viewport.viewportWidth == bounds.width && zoom.viewport.viewportHeight == bounds.height &&
      zoom.viewport.originX == bounds.originX && zoom.viewport.originY == bounds.originY) {
#if !XTC_ZOOM_SUPPORTED
    autoFitPage.store(pageWidth > bounds.width ? page : UINT32_MAX, std::memory_order_release);
#endif
    return;
  }

#if !XTC_ZOOM_SUPPORTED
  uint32_t bottomPage = page;
  pageEntry = autoBottomPage.compare_exchange_strong(bottomPage, UINT32_MAX, std::memory_order_acq_rel)
                  ? PageEntry::Bottom
                  : PageEntry::Top;
#endif
  switch (zoom.mode) {
    case xtczoom::Mode::Normal:
      if (pageWidth > bounds.width) {
        zoom.viewport = xtczoom::fitNormalWidth(pageWidth, pageHeight, bounds.width, bounds.height);
        break;
      }
      xtczoom::setPage(zoom, pageWidth, pageHeight, bounds.width, bounds.height);
      break;
    case xtczoom::Mode::Zoom:
      zoom.viewport = xtczoom::zoomFittedPage(pageWidth, pageHeight, bounds.width, bounds.height);
      break;
    case xtczoom::Mode::Rotation:
      zoom.viewport = xtczoom::fitWidth(pageWidth, pageHeight, bounds.width, bounds.height);
      break;
  }
  zoom.viewport.originX = bounds.originX;
  zoom.viewport.originY = bounds.originY;
  if ((zoom.mode == xtczoom::Mode::Rotation || (zoom.mode == xtczoom::Mode::Normal && pageWidth > bounds.width)) &&
      pageEntry == PageEntry::Bottom) {
    const int64_t scaledHeight = zoom.viewport.scaledHeight;
    zoom.viewport.offsetY = scaledHeight <= bounds.height ? (scaledHeight - static_cast<int64_t>(bounds.height)) / 2
                                                          : scaledHeight - static_cast<int64_t>(bounds.height);
  }
  pageEntry = PageEntry::Top;
  zoomPage = page;
#if !XTC_ZOOM_SUPPORTED
  autoFitPage.store(pageWidth > bounds.width ? page : UINT32_MAX, std::memory_order_release);
#endif
}

#if XTC_ZOOM_SUPPORTED
void XtcReaderActivity::markPageChanged(const uint32_t page) {
  pageEntry = PageEntry::Top;
  viewportDirty.store(true, std::memory_order_release);
  pendingProgressPage.store(page, std::memory_order_release);
}
#endif

bool XtcReaderActivity::handleFormatInput() {
  if (!xtc) {
    return false;
  }

#if XTC_ZOOM_SUPPORTED
  if (handleZoomInput()) {
    // An active-mode front gesture is consumed so it cannot page, but an
    // independent side page turn in the same frame still belongs to the reader.
    return !zoomFrontOnlyConsumed;
  }
#endif

  // Active reader modes leave end-screen Confirm to the end menu.
  const bool touchMenu = ReaderUtils::isTouchMenuGesture(renderer, mappedInput);
#if XTC_ZOOM_SUPPORTED
  const bool chapterSelectionAllowed = !isAtEndOfBook();
  const bool confirmReleased = mappedInput.wasReleasedForZoom(MappedInputManager::Button::Confirm);
  if (chapterSelectionAllowed && confirmReleased && gpio.isXteinkDevice() && zoom.mode == xtczoom::Mode::Normal) {
    openReaderMenu();
    return true;
  }
#else
  const bool chapterSelectionAllowed = true;
  const bool confirmReleased = mappedInput.wasReleased(MappedInputManager::Button::Confirm);
#endif
  if (chapterSelectionAllowed && (confirmReleased || touchMenu)) {
    if (touchMenu && xtc->hasChapters() && !xtc->getChapters().empty()) haptic_feedback::touchAction();
    openChapterSelection();
    return true;
  }
  return false;
}

void XtcReaderActivity::applyInitialOrientation() { renderer.setOrientation(GfxRenderer::Orientation::Portrait); }

void XtcReaderActivity::onExit() {
#if XTC_ZOOM_SUPPORTED
  closing.store(true, std::memory_order_release);
  const uint32_t pending = pendingProgressPage.exchange(UINT32_MAX, std::memory_order_acq_rel);
  if (pending != UINT32_MAX && !saveProgress(currentPage.load())) {
    pendingProgressPage.store(pending, std::memory_order_release);
  }
  xtczoom::reset(zoom);
  zoomPage = UINT32_MAX;
  viewportDirty.store(true, std::memory_order_release);
  frontPressOwnedMask = 0;
  backHold = ButtonHold{};
  confirmHold = ButtonHold{};
  zoomFrontOnlyConsumed = false;
  chapterMenuTracking = false;
#endif
  ReaderActivity::onExit();
}

void XtcReaderActivity::prepareForSleep() {
#if XTC_ZOOM_SUPPORTED
  const uint32_t pending = pendingProgressPage.exchange(UINT32_MAX, std::memory_order_acq_rel);
  if (pending != UINT32_MAX && !saveProgress(currentPage.load())) {
    pendingProgressPage.store(pending, std::memory_order_release);
  }
#endif
  ReaderActivity::prepareForSleep();
}

void XtcReaderActivity::renderBook() {
  if (!xtc) {
    return;
  }

  const uint32_t page = currentPage.load();
  renderPage(page);

#if XTC_ZOOM_SUPPORTED
  uint32_t expected = page;
  if (pendingProgressPage.compare_exchange_strong(expected, UINT32_MAX)) {
    // Retry failed writes on the next redraw, sleep, or exit.
    if (!saveProgress(page)) {
      pendingProgressPage.store(page, std::memory_order_release);
    }
  }
#else
  if ((autoFitPage.load(std::memory_order_acquire) != page || lastSavedPage != page) && saveProgress(page)) {
    lastSavedPage = page;
  }
#endif
}

XtcReaderActivity::StatusBarInfo XtcReaderActivity::getStatusBarInfo(const uint32_t page) const {
  const auto sb = SETTINGS.statusBarSpec();
  const int bookPageCount = static_cast<int>(xtc->getPageCount());
  const int bookPage = static_cast<int>(page) + 1;
  std::string title = sb.titleMode == CrossPointSettings::STATUS_BAR_TITLE::BOOK_TITLE ? xtc->getTitle() : "";

  if (!xtc->hasChapters()) {
    return StatusBarInfo{bookPage, bookPageCount, std::move(title)};
  }

  const auto& chapters = xtc->getChapters();
  const auto chapterIt = std::find_if(chapters.begin(), chapters.end(), [page](const xtc::ChapterInfo& chapter) {
    return page >= chapter.startPage && page <= chapter.endPage;
  });

  if (chapterIt == chapters.end() || chapterIt->endPage < chapterIt->startPage) {
    return StatusBarInfo{bookPage, bookPageCount, std::move(title)};
  }

  if (sb.titleMode == CrossPointSettings::STATUS_BAR_TITLE::CHAPTER_TITLE) {
    title = chapterIt->name.empty() ? tr(STR_UNNAMED) : chapterIt->name;
  }

  return StatusBarInfo{static_cast<int>(page - chapterIt->startPage) + 1,
                       static_cast<int>(chapterIt->endPage - chapterIt->startPage) + 1, std::move(title)};
}

XtcReaderActivity::StatusBarBand XtcReaderActivity::getStatusBarBand(const StatusBarOverlayPosition position) const {
  StatusBarBand band;
  const auto sb = SETTINGS.statusBarSpec();
  const bool drawBottom = sb.xtcMode == CrossPointSettings::XTC_STATUS_BAR_MODE::XTC_STATUS_BAR_BOTTOM &&
                          position == StatusBarOverlayPosition::Bottom;
  const bool drawTop = sb.xtcMode == CrossPointSettings::XTC_STATUS_BAR_MODE::XTC_STATUS_BAR_TOP &&
                       position == StatusBarOverlayPosition::Top;
  if (!drawBottom && !drawTop) {
    return band;
  }

  const int statusBarHeight = UITheme::getInstance().getStatusBarHeight();
  if (statusBarHeight <= 0) {
    return band;
  }

  int orientedMarginTop, orientedMarginRight, orientedMarginBottom, orientedMarginLeft;
  renderer.getOrientedViewableTRBL(&orientedMarginTop, &orientedMarginRight, &orientedMarginBottom,
                                   &orientedMarginLeft);

  band.visible = true;
  if (position == StatusBarOverlayPosition::Bottom) {
    band.clearY = renderer.getScreenHeight() - orientedMarginBottom - statusBarHeight - 4;
    if (band.clearY < 0) {
      band.clearY = 0;
    }
    band.clearHeight = renderer.getScreenHeight() - orientedMarginBottom - band.clearY;
  } else {
    band.clearY = orientedMarginTop;
    band.clearHeight = statusBarHeight + 4;
    band.paddingBottom = renderer.getScreenHeight() - statusBarHeight - orientedMarginBottom - orientedMarginTop - 4;
  }
  return band;
}

XtcReaderActivity::ViewportBounds XtcReaderActivity::pageViewportBounds(const uint8_t bitDepth) const {
  const int screenWidth = renderer.getScreenWidth();
  const int screenHeight = renderer.getScreenHeight();

  ViewportBounds bounds;
  bounds.originX = 0;
  bounds.originY = 0;
  bounds.width = static_cast<uint16_t>(screenWidth);
  bounds.height = static_cast<uint16_t>(screenHeight);

  // Match normal edge-to-edge rendering, excluding only the monochrome status bar.
  if (bitDepth == 1) {
    const auto sb = SETTINGS.statusBarSpec();
    if (sb.xtcMode == CrossPointSettings::XTC_STATUS_BAR_MODE::XTC_STATUS_BAR_BOTTOM) {
      const StatusBarBand band = getStatusBarBand(StatusBarOverlayPosition::Bottom);
      if (band.visible) {
        bounds.height = static_cast<uint16_t>(std::clamp(band.clearY, 0, screenHeight));
      }
    } else if (sb.xtcMode == CrossPointSettings::XTC_STATUS_BAR_MODE::XTC_STATUS_BAR_TOP) {
      const StatusBarBand band = getStatusBarBand(StatusBarOverlayPosition::Top);
      if (band.visible) {
        const int top = std::clamp(band.clearY + band.clearHeight, 0, screenHeight);
        bounds.originY = top;
        bounds.height = static_cast<uint16_t>(screenHeight - top);
      }
    }
  }
  return bounds;
}

void XtcReaderActivity::renderStatusBarOverlay(GfxRenderer& renderer, const StatusBarOverlayPosition position,
                                               const uint32_t page) const {
  const StatusBarBand band = getStatusBarBand(position);
  if (!band.visible) {
    return;
  }

  if (band.clearHeight > 0) {
    renderer.fillRect(0, band.clearY, renderer.getScreenWidth(), band.clearHeight, false);
  }

  const int pageCount = static_cast<int>(xtc->getPageCount());
  const int displayPage = static_cast<int>(page) + 1;
  const float progress = pageCount > 0 ? (static_cast<float>(displayPage) * 100.0f) / pageCount : 0.0f;
  const auto pageInfo = getStatusBarInfo(page);
  GUI.drawStatusBar(renderer, progress, pageInfo.currentPage, pageInfo.pageCount, pageInfo.title, band.paddingBottom);
}

void XtcReaderActivity::renderPage(const uint32_t page) {
  const ReaderUtils::ReaderRefreshScope readerRefresh;

  // Size the buffer and render from this page's validated geometry.
  xtc::PageInfo pageInfo;
  if (!xtc->getPageInfo(page, pageInfo)) {
    LOG_ERR("XTR", "Failed to get page %lu info: %s", page, xtc::errorToString(xtc->getLastError()));
    xtcpage::drawPageFailureScreen(renderer, xtcpage::PageFailure::Metadata, UI_12_FONT_ID, EpdFontFamily::BOLD,
                                   tr(STR_PAGE_LOAD_ERROR), tr(STR_MEMORY_ERROR));
    return;
  }

  const uint16_t pageWidth = pageInfo.width;
  const uint16_t pageHeight = pageInfo.height;
  const uint8_t bitDepth = pageInfo.bitDepth;
  syncPageViewport(page, pageWidth, pageHeight, bitDepth);

  const size_t pageBufferSize = xtcpage::bufferBytes(pageWidth, pageHeight, bitDepth);
  auto pageBuffer = makeUniqueNoThrow<uint8_t[]>(pageBufferSize);
  if (!pageBuffer) {
    LOG_ERR("XTR", "Failed to allocate page buffer (%lu bytes)", static_cast<unsigned long>(pageBufferSize));
    xtcpage::drawPageFailureScreen(renderer, xtcpage::PageFailure::Memory, UI_12_FONT_ID, EpdFontFamily::BOLD,
                                   tr(STR_PAGE_LOAD_ERROR), tr(STR_MEMORY_ERROR));
    return;
  }

  size_t bytesRead = xtc->loadPage(page, pageBuffer.get(), pageBufferSize);
  if (bytesRead == 0) {
    LOG_ERR("XTR", "Failed to load page %lu: bufferSize=%lu bitDepth=%u error=%s", page, pageBufferSize, bitDepth,
            xtc::errorToString(xtc->getLastError()));
    xtcpage::drawPageFailureScreen(renderer, xtcpage::PageFailure::Load, UI_12_FONT_ID, EpdFontFamily::BOLD,
                                   tr(STR_PAGE_LOAD_ERROR), tr(STR_MEMORY_ERROR));
    return;
  }

  renderer.clearScreen();

  const auto renderCurrentPass = [&](const xtcpage::RenderPass pass) {
    const auto drawPixel = [&](uint16_t x, uint16_t y, bool black) { renderer.drawPixel(x, y, black); };
    const bool useViewport =
#if XTC_ZOOM_SUPPORTED
        zoom.mode != xtczoom::Mode::Normal ||
#endif
        pageWidth > zoom.viewport.viewportWidth;
    if (useViewport) {
      return xtcpage::renderViewportPass(pageBuffer.get(), pageBufferSize, pageWidth, pageHeight, bitDepth,
                                         zoom.viewport, pass, drawPixel);
    }
    return xtcpage::renderPass(pageBuffer.get(), pageBufferSize, pageWidth, pageHeight, bitDepth, pass,
                               static_cast<uint16_t>(renderer.getScreenWidth()),
                               static_cast<uint16_t>(renderer.getScreenHeight()), drawPixel);
  };

  if (bitDepth == 2) {
    renderCurrentPass(xtcpage::RenderPass::GrayscaleBase);

    if (pagesUntilFullRefresh <= 1) {
      // Periodic ghost cleanup: scrub via the normal path, then run the
      // settle flavor of the grayscale base pass (DTM planes are equal after
      // the display sync, so only the gentle reinforcement cells fire).
      // Combined-base panels (Paper Mono) instead defer the base so the gray
      // planes below join it in one waveform.
      if (renderer.grayscaleCapabilities().base == HalDisplay::GrayscaleBase::Combined) {
        renderer.displayGrayscaleBase(HalDisplay::HALF_REFRESH);
      } else {
        renderer.displayBuffer(HalDisplay::HALF_REFRESH);
        renderer.preconditionGrayscale();
      }
      pagesUntilFullRefresh = SETTINGS.getRefreshFrequency();
    } else {
      renderer.displayGrayscaleBase(HalDisplay::FAST_REFRESH);
      pagesUntilFullRefresh--;
    }

    renderer.clearScreen(0x00);
    renderCurrentPass(xtcpage::RenderPass::GrayscaleLsb);
    renderer.copyGrayscaleLsbBuffers();

    renderer.clearScreen(0x00);
    renderCurrentPass(xtcpage::RenderPass::GrayscaleMsb);
    renderer.copyGrayscaleMsbBuffers();

    renderer.displayGrayBuffer();

    renderer.clearScreen();
    renderCurrentPass(xtcpage::RenderPass::GrayscaleCleanup);

    renderer.cleanupGrayscaleWithFrameBuffer();

    LOG_DBG("XTR", "Rendered page %lu/%lu (2-bit grayscale)", page + 1, xtc->getPageCount());
    markPageRendered();
    return;
  } else {
    renderCurrentPass(xtcpage::RenderPass::Mono);
  }

  pageBuffer.reset();

  if (SETTINGS.statusBarSpec().xtcMode == CrossPointSettings::XTC_STATUS_BAR_MODE::XTC_STATUS_BAR_TOP) {
    renderStatusBarOverlay(renderer, StatusBarOverlayPosition::Top, page);
  } else {
    renderStatusBarOverlay(renderer, StatusBarOverlayPosition::Bottom, page);
  }

  ReaderUtils::displayWithRefreshCycle(renderer, pagesUntilFullRefresh);

  LOG_DBG("XTR", "Rendered page %lu/%lu (%u-bit)", page + 1, xtc->getPageCount(), bitDepth);
  markPageRendered();
}

bool XtcReaderActivity::pageTurn(bool isForward) {
  if (!xtc) return false;

#if XTC_ZOOM_SUPPORTED
  if (closing.load(std::memory_order_acquire)) return false;

  bool changed = false;
  {
    // Serialize local page changes with zoom state and rendering.
    RenderLock lock(*this);
    if (closing.load(std::memory_order_acquire)) return false;
    if (zoom.mode == xtczoom::Mode::Normal && !isAtEndOfBook()) {
      if (zoomPage == currentPage.load() && !viewportDirty.load(std::memory_order_acquire) &&
          zoom.viewport.imageWidth > zoom.viewport.viewportWidth &&
          xtczoom::panRotated(zoom.viewport, isForward) == xtczoom::PanResult::Moved) {
        return false;
      }
    }
    changed = pageTurnLocked(isForward);
    if (changed) {
      if (zoom.mode == xtczoom::Mode::Normal && !isForward) pageEntry = PageEntry::Bottom;
      // Rendering must not complete between the page transition and its session note.
      recordPageTurnLocked(isForward, true);
    }
  }
  return changed;
#else
  uint32_t page = currentPage.load();
  if (autoFitPage.load(std::memory_order_acquire) == page) {
    RenderLock lock(*this);
    if (autoFitPage.load(std::memory_order_acquire) == currentPage.load() &&
        xtczoom::panRotated(zoom.viewport, isForward) == xtczoom::PanResult::Moved) {
      return false;
    }
    page = currentPage.load();
  }
  if (isForward) {
    if (page < xtc->getPageCount()) {
      autoBottomPage.store(UINT32_MAX, std::memory_order_release);
      autoFitPage.store(UINT32_MAX, std::memory_order_release);
      currentPage.store(page + 1);
      return true;
    }
  } else if (page > 0) {
    autoBottomPage.store(page - 1, std::memory_order_release);
    autoFitPage.store(UINT32_MAX, std::memory_order_release);
    currentPage.store(page - 1);
    return true;
  }
  return false;
#endif
}

#if XTC_ZOOM_SUPPORTED
bool XtcReaderActivity::pageTurnLocked(bool isForward) {
  if (!xtc || closing.load(std::memory_order_acquire)) return false;
  const uint32_t page = currentPage.load();
  if (isForward) {
    if (page < xtc->getPageCount()) {
      const uint32_t nextPage = page + 1;
      currentPage.store(nextPage);
      markPageChanged(nextPage);
      return true;
    }
  } else {
    if (page > 0) {
      const uint32_t nextPage = page - 1;
      currentPage.store(nextPage);
      markPageChanged(nextPage);
      return true;
    }
  }
  return false;
}

bool XtcReaderActivity::advanceRotationPageLocked(const bool forward) {
  if (!pageTurnLocked(forward)) {
    return false;
  }

  pageEntry = forward ? PageEntry::Top : PageEntry::Bottom;
#if XTC_ZOOM_SUPPORTED
  recordPageTurnLocked(forward, true);
#endif

  // The destination owns its own packed dimensions. Synchronize before applying
  // a Bottom entry; a metadata failure leaves the entry pending for render.
  if (!isAtEndOfBook()) {
    ensurePageViewportLocked();
  }
  return true;
}

bool XtcReaderActivity::handleRotationPanResultLocked(const bool forward, const xtczoom::PanResult result,
                                                      bool& viewportChanged) {
  switch (result) {
    case xtczoom::PanResult::Unchanged:
      return false;
    case xtczoom::PanResult::Moved:
      viewportChanged = true;
      return true;
    case xtczoom::PanResult::PreviousPage:
      if (forward) return false;
      viewportChanged |= advanceRotationPageLocked(false);
      return true;
    case xtczoom::PanResult::NextPage:
      if (!forward) return false;
      viewportChanged |= advanceRotationPageLocked(true);
      return true;
  }
  return false;
}

#endif

bool XtcReaderActivity::skipPages(int amount) {
  if (!xtc) return false;

#if XTC_ZOOM_SUPPORTED
  if (closing.load(std::memory_order_acquire)) return false;

  bool changed = false;
  {
    RenderLock lock(*this);
    if (closing.load(std::memory_order_acquire)) return false;
    changed = skipPagesLocked(amount);
    if (changed) {
      // Skipping does not count as reading dwell.
      recordPageTurnLocked(false, true);
    }
  }
  return changed;
#else
  const int newPage =
      std::clamp(static_cast<int>(currentPage.load()) + amount, 0, static_cast<int>(xtc->getPageCount()));
  if (newPage != static_cast<int>(currentPage.load())) {
    autoBottomPage.store(UINT32_MAX, std::memory_order_release);
    autoFitPage.store(UINT32_MAX, std::memory_order_release);
    currentPage.store(static_cast<uint32_t>(newPage));
    return true;
  }
  return false;
#endif
}

#if XTC_ZOOM_SUPPORTED
bool XtcReaderActivity::skipPagesLocked(int amount) {
  if (!xtc || closing.load(std::memory_order_acquire)) return false;
  const int newPage =
      std::clamp(static_cast<int>(currentPage.load()) + amount, 0, static_cast<int>(xtc->getPageCount()));
  if (newPage != static_cast<int>(currentPage.load())) {
    const uint32_t page = static_cast<uint32_t>(newPage);
    currentPage.store(page);
    markPageChanged(page);
    return true;
  }
  return false;
}
#endif

bool XtcReaderActivity::remotePageTurn(bool forward, bool chapter) {
#if XTC_ZOOM_SUPPORTED
  if (!xtc || closing.load(std::memory_order_acquire)) return false;
  RenderLock lock(RenderLock::Mode::Try);
  if (!lock.ownsLock()) return false;
  if (closing.load(std::memory_order_acquire)) return false;

  const bool changed = chapter ? skipPagesLocked(forward ? 1 : -1) : pageTurnLocked(forward);
  if (changed) {
    // Remote navigation supersedes any unrendered local reading turn.
    readerSession.cancelPendingTurn();
  }
  return changed;
#else
  if (!xtc) return false;
  if (chapter) return skipPages(forward ? 1 : -1);
  const uint32_t page = currentPage.load();
  if ((forward && page >= xtc->getPageCount()) || (!forward && page == 0)) return false;
  autoBottomPage.store(UINT32_MAX, std::memory_order_release);
  autoFitPage.store(UINT32_MAX, std::memory_order_release);
  currentPage.store(forward ? page + 1 : page - 1);
  return true;
#endif
}

bool XtcReaderActivity::isAtEndOfBook() const { return xtc && currentPage.load() >= xtc->getPageCount(); }

void XtcReaderActivity::onReturnFromEndOfBook() {
#if XTC_ZOOM_SUPPORTED
  if (closing.load(std::memory_order_acquire)) return;
  RenderLock lock(*this);
  const uint32_t page = xtc && xtc->getPageCount() > 0 ? xtc->getPageCount() - 1 : 0;
  currentPage.store(page);
  markPageChanged(page);
  if (zoom.mode == xtczoom::Mode::Rotation || zoom.mode == xtczoom::Mode::Normal) {
    pageEntry = PageEntry::Bottom;
  }
#else
  const uint32_t page = xtc && xtc->getPageCount() > 0 ? xtc->getPageCount() - 1 : 0;
  autoBottomPage.store(page, std::memory_order_release);
  autoFitPage.store(UINT32_MAX, std::memory_order_release);
  currentPage.store(page);
#endif
}

bool XtcReaderActivity::saveProgress(const uint32_t page) const {
  if (!xtc) return false;
  uint8_t data[4];
  data[0] = page & 0xFF;
  data[1] = (page >> 8) & 0xFF;
  data[2] = (page >> 16) & 0xFF;
  data[3] = (page >> 24) & 0xFF;
  if (!ProgressFile::writeAtomic(xtc->getCachePath(), data, sizeof(data))) {
    LOG_ERR("XTC", "Failed to save progress: page %lu", page);
    return false;
  }
  return true;
}

void XtcReaderActivity::loadProgress() {
  if (!xtc) return;
  bool loaded = false;
  HalFile f;
  if (Storage.openFileForRead("XTC", xtc->getCachePath() + "/progress.bin", f)) {
    uint8_t data[4];
    if (f.read(data, 4) == 4) {
      uint32_t page = data[0] | (data[1] << 8) | (data[2] << 16) | (data[3] << 24);
      if (page >= xtc->getPageCount() && xtc->getPageCount() > 0) {
        page = xtc->getPageCount() - 1;
      }
      currentPage.store(page);
      loaded = true;
      LOG_DBG("XTC", "Loaded progress: page %lu/%lu", page + 1, xtc->getPageCount());
    }
  }

#if XTC_ZOOM_SUPPORTED
  // Persist a new book's initial page, but not subsequent zoom-only redraws.
  if (!loaded && xtc->getPageCount() > 0) {
    pendingProgressPage.store(currentPage.load(), std::memory_order_release);
  }
#else
  (void)loaded;
#endif
}

ScreenshotInfo XtcReaderActivity::getScreenshotInfo() const {
  ScreenshotInfo info;
  info.readerType = ScreenshotInfo::ReaderType::Xtc;
  if (xtc) {
    const std::string t = xtc->getTitle();
    snprintf(info.title, sizeof(info.title), "%s", t.c_str());
    const uint32_t pageCount = xtc->getPageCount();
    const uint32_t page = currentPage.load();
    info.totalPages = pageCount;
    uint32_t clampedPage = (pageCount > 0 && page >= pageCount) ? pageCount - 1 : page;
    info.progressPercent = pageCount > 0 ? xtc->calculateProgress(clampedPage) : 0;
    // XTC progress already counts the visible page as read.
    info.endProgressPercent = info.progressPercent;
    info.currentPage = static_cast<int>(clampedPage) + 1;
  } else {
    info.currentPage = currentPage.load() + 1;
  }
  return info;
}
