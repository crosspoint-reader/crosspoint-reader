#pragma once

#include <Xtc.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>

#include "ReaderActivity.h"
#include "XtcZoom.h"
#include "XtcZoomBuild.h"

class XtcReaderActivity final : public ReaderActivity {
  std::shared_ptr<Xtc> xtc;
  std::atomic<uint32_t> currentPage{0};
  enum class PageEntry { Top, Bottom };
  xtczoom::ViewState zoom;
  PageEntry pageEntry = PageEntry::Top;
  uint32_t zoomPage = UINT32_MAX;
  std::atomic<bool> viewportDirty{true};
#if !XTC_ZOOM_SUPPORTED
  std::atomic<uint32_t> autoFitPage{UINT32_MAX};
  std::atomic<uint32_t> autoBottomPage{UINT32_MAX};
  uint32_t lastSavedPage = UINT32_MAX;
#else
  // Page changes queue progress under the render lock; completed renders persist it.
  std::atomic<uint32_t> pendingProgressPage{UINT32_MAX};
  std::atomic<bool> closing{false};
  bool chapterMenuTracking = false;
  static constexpr uint8_t kFrontLeftOwned = 1u << 0;
  static constexpr uint8_t kFrontRightOwned = 1u << 1;
  uint8_t frontPressOwnedMask = 0;

  struct ButtonHold {
    bool tracked = false;
    bool longHandled = false;
    bool zoomOwned = false;
    unsigned long startedAt = 0;
  };
  struct ButtonSample {
    bool pressed = false;
    bool pressEdge = false;
    bool releaseEdge = false;
    bool longHandled = false;
    bool zoomOwned = false;
    unsigned long heldMs = 0;
  };
  ButtonHold backHold;
  ButtonHold confirmHold;
  // Consuming a front gesture must not hide an independent side page turn.
  bool zoomFrontOnlyConsumed = false;

  static uint8_t frontOwnershipBit(const xtczoom::Button button) {
    switch (button) {
      case xtczoom::Button::FrontLeft:
        return kFrontLeftOwned;
      case xtczoom::Button::FrontRight:
        return kFrontRightOwned;
      default:
        return 0;
    }
  }

  ButtonSample sampleZoomButton(MappedInputManager::Button button, ButtonHold& hold);
#endif

  enum class StatusBarOverlayPosition { Bottom, Top };
  struct StatusBarInfo {
    int currentPage;
    int pageCount;
    std::string title;
  };
  struct StatusBarBand {
    bool visible = false;
    int clearY = 0;
    int clearHeight = 0;
    int paddingBottom = 0;
  };
  struct ViewportBounds {
    int32_t originX = 0;
    int32_t originY = 0;
    uint16_t width = 0;
    uint16_t height = 0;
  };

  void renderPage(uint32_t page);
  void openChapterSelection();
  void openChapterSelection(bool returnToMenu);
#if XTC_ZOOM_SUPPORTED
  void openReaderMenu();
#endif
  StatusBarBand getStatusBarBand(StatusBarOverlayPosition position) const;
  ViewportBounds pageViewportBounds(uint8_t bitDepth) const;
  void renderStatusBarOverlay(GfxRenderer& renderer, StatusBarOverlayPosition position, uint32_t page) const;
  StatusBarInfo getStatusBarInfo(uint32_t page) const;
  bool saveProgress(uint32_t page) const;
  void loadProgress();
  void syncPageViewport(uint32_t page, uint16_t pageWidth, uint16_t pageHeight, uint8_t bitDepth);
#if XTC_ZOOM_SUPPORTED
  void markPageChanged(uint32_t page);
  bool pageTurnLocked(bool isForward);
  bool advanceRotationPageLocked(bool forward);
  bool handleRotationPanResultLocked(bool forward, xtczoom::PanResult result, bool& viewportChanged);
  void setViewModeLocked(xtczoom::Mode mode);
  bool skipPagesLocked(int amount);
  bool handleZoomInput();
  bool ensurePageViewportLocked();
  bool applyZoomEventLocked(const xtczoom::ButtonEvent& event, bool& viewportChanged);
  void reconcileFrontOwnership();
  bool processFrontEdgesLocked(bool frontsOwned, bool& viewportChanged);
#endif

  bool loadBook() override;
  std::string getBookTitle() const override { return xtc ? xtc->getTitle() : ""; }
  std::string getBookAuthor() const override { return xtc ? xtc->getAuthor() : ""; }
  std::string getBookThumbBmpPath() const override { return xtc ? xtc->getThumbBmpPath() : ""; }
  bool handleFormatInput() override;
#if XTC_ZOOM_SUPPORTED
  bool suppressesFrontPageTurn() const override {
    return frontPressOwnedMask != 0 || (zoom.mode != xtczoom::Mode::Normal && !isAtEndOfBook());
  }
  bool suppressesBackNavigation() const override {
    return backHold.zoomOwned || (zoom.mode != xtczoom::Mode::Normal && !isAtEndOfBook() &&
                                  mappedInput.isPressed(MappedInputManager::Button::Back));
  }
  bool usesZoomButtonInput() const override {
    return zoom.mode != xtczoom::Mode::Normal || frontPressOwnedMask != 0 || backHold.zoomOwned ||
           confirmHold.zoomOwned || mappedInput.hasZoomOwnedInput();
  }
#endif
  // View-mode redraws preserve dwell on the actual page, not its rounded progress.
  bool getSessionPageIdentity(uint32_t& identity) const override {
    identity = currentPage.load();
#if !XTC_ZOOM_SUPPORTED
    return autoFitPage.load(std::memory_order_acquire) == identity;
#else
    return true;
#endif
  }
  void renderBook() override;
  void applyInitialOrientation() override;
  void onExit() override;
  void prepareForSleep() override;

 public:
  explicit XtcReaderActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, std::string bookPath,
                             bool allowFastInitialRefresh)
      : ReaderActivity("XtcReader", renderer, mappedInput, std::move(bookPath), allowFastInitialRefresh) {}
  ~XtcReaderActivity() override = default;

  bool pageTurn(bool isForward) override;
  bool skipPages(int amount) override;
  bool remotePageTurn(bool forward, bool chapter) override;
  bool isAtEndOfBook() const override;
  void onReturnFromEndOfBook() override;

  ScreenshotInfo getScreenshotInfo() const override;
};
