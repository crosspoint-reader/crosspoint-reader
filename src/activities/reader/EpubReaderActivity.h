#pragma once

#include <BoardConfig.h>
#include <Epub.h>
#include <Epub/BookPageCounts.h>
#include <Epub/FootnoteEntry.h>
#include <Epub/PageLink.h>
#include <Epub/Section.h>
#include <HalMemory.h>

#include <atomic>
#include <memory>
#include <optional>
#include <vector>

#include "BookmarkEntry.h"
#include "ChapterPosition.h"
#include "ClipSelectionActivity.h"
#include "EpubReaderMenuActivity.h"
#include "LinkBackStack.h"
#include "LinkNoteTitle.h"
#include "ProgressMapper.h"
#include "ReaderActivity.h"
#include "ReaderToolbarUi.h"
#include "components/OptionPopup.h"

class EpubReaderActivity final : public ReaderActivity {
#ifdef BOARD_HAS_PSRAM
  // Reused for this reader's lifetime; never consumes internal RAM.
  HalMemory::PsramBuffer grayPlanes;
  size_t grayPlaneCapacity = 0;
#endif
  std::shared_ptr<Epub> epub;
  std::unique_ptr<Epub::SyncMetadata> vocabularyMetadata;
  std::unique_ptr<Section> section = nullptr;
  int currentSpineIndex = 0;
  int nextPageNumber = 0;
  std::optional<uint16_t> pendingPageJump;
  std::string pendingAnchor;
  int cachedSpineIndex = 0;
  int cachedChapterTotalPageCount = 0;
  std::optional<uint32_t> cachedVisibleTextOffset;
  std::optional<uint32_t> currentPageVisibleOffset;
  std::optional<uint32_t> pendingOffsetJump;
  unsigned long lastPageTurnTime = 0UL;
  unsigned long pageTurnDuration = 0UL;
  int8_t pendingManualTurn = 0;
  bool pendingManualTurnTouch = false;
  bool pendingPercentJump = false;
  float pendingSpineProgress = 0.0f;
  bool pendingScreenshot = false;
  bool pendingSyncSaveError = false;
  uint8_t pageLoadRetryCount = 0;
  static constexpr uint8_t MAX_PAGE_LOAD_RETRIES = 3;
  bool automaticPageTurnActive = false;
  bool showBookmarkMessage = false;
  bool showDictionaryMessage = false;
  unsigned long dictionaryMessageTime = 0UL;
  bool showFontDamagedMessage = false;
  unsigned long fontDamagedMessageTime = 0UL;
  bool showClippingMessage = false;
  StrId clippingMessage = StrId::STR_CLIPPING_SAVED;
  unsigned long clippingMessageTime = 0UL;
  bool currentPageBookmarked = false;
  int idlePrewarmSpine = -1;
  int idlePrewarmPage = -1;
  int idlePrewarmOffset = 0;
  bool idlePrewarmBackward = false;
  unsigned long lastRenderCompleteMs = 0;

  // The page a turn is most likely to land on, rendered into PSRAM
  // while the panel runs the current turn's waveform. Trusted only by the
  // render that directly follows a page turn, so anything else that repaints
  // the page (menus, clippings, settings) drops it.
  struct PagePrerender {
    HalMemory::PsramBuffer bw;
    size_t planeBytes = 0;
    bool valid = false;
    int page = -1;
    uint16_t pageCount = 0;  // highlights saved without text offsets match on the chapter's page count
  };
  PagePrerender pagePrerender;
  // Boards with a panel driver that can leave the waveform time free; false
  // folds the prerender code out of the build.
  static constexpr bool PRERENDER_BUILT = FREEINK_DEVICE_EEGO_A4 || FREEINK_DEVICE_X4PRO || FREEINK_DEVICE_X4CLASSIC;
  // Direction (+1 or -1) of the page turn that the next render follows; 0 for
  // any other repaint, such as a jump. A turn into another chapter reloads the
  // chapter, so only a turn inside the chapter can use the prerendered page.
  int8_t pendingTurnDirection = 0;
  bool ensurePrerenderBuffer(size_t planeBytes);
  void prerenderAdjacentPage(int fontId, int marginLeft, int marginTop, int direction, uint8_t* lsb, uint8_t* msb);
  bool bookmarkRemoved = false;
  std::vector<BookmarkEntry> cachedBookmarks;
  bool recentsEntryRemoved = false;
  unsigned long bookmarkMessageTime = 0UL;
  bool pendingReadFolderMove = false;
  // Latched when a plugin replaced the end-of-book screen: the handoff steps back
  // off the end state, so this keeps the finished-book handling committed instead
  // of letting the step-back undo it.
  bool bookFinished = false;

  // Toolbar reader menu (SETTINGS.readerMenuStyle == READER_MENU_TOOLBAR): drawn
  // over the page instead of pushing the full-screen list menu. Select opens the
  // Toolbar; its tools open the Contents/Text/More bottom-sheet panels.
  enum class Overlay { None, Toolbar, Contents, Text, More };
  // Written by the loop task and read by the render task, which paints the
  // overlay as soon as it sees it open.
  std::atomic<Overlay> overlay{Overlay::None};
  int focusedTool = 0;  // toolbar tool focus: 0=Contents, 1=Text, 2=More
  int panelIndex = 0;   // selected row within the active panel
  // Panel list navigation: a tap steps one row, a hold jumps PANEL_HOLD_STEP rows in one go
  // (a contents list runs to hundreds of chapters). One jump per hold, not a repeat -- every
  // step repaints the panel, so repeating is bounded by the e-ink refresh anyway and reads as
  // sluggish. True once a hold has jumped, so the release that ends it is swallowed.
  static constexpr unsigned long PANEL_HOLD_MS = 1500;
  static constexpr int PANEL_HOLD_STEP = 10;
  bool panelHoldJumped = false;
  // Whether the panel draws its cursor row. Button boards always do; touch
  // boards only once a button has moved it, so a tapped row is not left inverted.
  bool panelCursorShown = false;
  // FreeInkUI chrome + tap targets for the overlay; created when it opens,
  // released when it closes.
  std::unique_ptr<ReaderToolbarUi> toolbarUi;
  // Modal option picker over the panel (same component the Settings screens
  // use), for enum rows: font size / line spacing / alignment / orientation /
  // auto page turn. Toggle rows stay one-tap toggles, as in Settings.
  OptionPopup overlayPopup;
  // True while a clean-page snapshot (renderer.storeBwBuffer) backs the open
  // overlay, letting panel->toolbar steps restore the page without a full
  // re-render. Discarded on close / whenever the page under the overlay changes.
  bool overlayPageStored = false;
  // Counts the overlay paints renderBook() makes after rendering a page. It
  // tells openOverlay() that the render task painted the overlay it was
  // opening while it waited for the RenderLock.
  std::atomic<uint32_t> overlayPaintsAfterRender{0};
  // A background build step lent the framebuffer: it came back white while the panel still shows the
  // page. Until renderBook() redraws, nothing may be painted straight onto it. Set by the loop task,
  // cleared by the render task.
  std::atomic<bool> pageBufferStale{false};
  // True while a deferred overlay chrome refresh (pushOverlayRefresh) may still
  // be running on the panel. settleOverlayRefresh() must run before the
  // framebuffer is touched or another differential refresh is pushed.
  bool overlayRefreshPending = false;
  void pushOverlayRefresh();
  void settleOverlayRefresh();
  int autoTurnOption = 0;  // current auto page-turn rate index (More panel)
  std::vector<EpubReaderMenuActivity::MenuItem> moreItems;
  EpubReaderMenuActivity::MenuAction selectedMenuAction = EpubReaderMenuActivity::MenuAction::SELECT_CHAPTER;

  // Footnote support
  std::vector<FootnoteEntry> currentPageFootnotes;
  std::vector<PageLink> currentPageLinks;
  int currentPageLinkMarginLeft = 0;
  int currentPageLinkMarginTop = 0;
  using SavedPosition = link_stack::Position;
  static constexpr int MAX_FOOTNOTE_DEPTH = 3;
  SavedPosition savedPositions[MAX_FOOTNOTE_DEPTH] = {};
  int footnoteDepth = 0;
  // The back-stack outlives the reader (sleep, home) in links.bin so Back
  // still returns to where a followed link was tapped.
  void saveLinkStack() const;
  void loadLinkStack();
  // A followed link's landing page, for link_stack::depthAfterLanding(). The
  // anchor only resolves to a page in renderBook(), so the render task records
  // the page it shows and loop() applies it to the stack, which stays loop-task
  // state. linkLandingPending and linkLanding are guarded by the render lock;
  // linkLandingReady publishes linkLanding to the loop task. Every loop-task
  // change to the stack applies a ready landing first, so none is dropped
  // unapplied except by an explicit jump that clears the stack anyway.
  bool linkLandingPending = false;
  SavedPosition linkLanding = {};
  std::atomic<bool> linkLandingReady{false};
  void applyLinkLanding();
  // Drops any landing not yet applied. Requires the render lock.
  void cancelLinkLanding();
  // An explicit jump (TOC, chapter scrub, percent, bookmark, clipping) leaves
  // nothing for Back to return to. Requires the render lock.
  void clearLinkStack();

  uint16_t buildViewportWidth = 0;
  uint16_t buildViewportHeight = 0;
  bool partialRebuildStartFailed = false;
  // Set by a render that could not lay out more of the chapter, for loop() to drop queued forward
  // turns. Guarded by the render lock.
  bool chapterExtensionFailed = false;

  // Where the book opened, on page 0, when no saved position was read. -1 once one is read or saved.
  int fallbackSpineIndex = -1;
  int lastSavedSpineIndex = -1;
  int lastSavedPage = -1;
  int lastSavedPageCount = -1;
  // The last save was the end-of-book position.
  bool lastSavedAtEnd = false;
  // Chapter title shown in the status bar, cached per spine item.
  mutable int statusTitleSpine = -1;
  mutable std::string statusTitle;

  static constexpr int BUILD_PAGES_PER_CHUNK = 8;
  static constexpr int BACKGROUND_BUILD_PAGES_PER_TICK = 2;
  static constexpr size_t BACKGROUND_BUILD_MIN_FREE_HEAP = 32 * 1024;
  static constexpr size_t BACKGROUND_BUILD_MIN_MAX_ALLOC = 16 * 1024;
  // Requires the render lock; heap admission is checked separately by the build tick.
  bool backgroundBuildWanted() const;
  bool buildTickHeapGate();
  bool buildHeapPaused = false;
  // One bounded build step on the loop task, in a frame whose input did nothing. Lays out about
  // BACKGROUND_BUILD_PAGES_PER_TICK pages (one 1 KB parse step may add more) and hands the loop
  // back as soon as a button is down, so a short press is seen before more pages are built.
  // Returns true if it built or failed: the frame is spent.
  bool backgroundBuildTick();
  // After a build step lent the framebuffer: put the page back into it without a panel refresh.
  // Returns true if it fell back to requesting a repaint.
  bool restoreLentPageBuffer();
  // The message and status bar of a chapter without pages, drawn into a cleared framebuffer.
  void drawEmptyChapter() const;
  // The current chapter's page count is final.
  bool chapterLaidOut() const;
  // Returns true if it prewarmed a page this frame.
  bool idlePrewarmTick();

  // Book-wide page numbers in the status bar. The page counts of every chapter for the current
  // layout fill in by laying out the other chapters, one at a time, in idle loop frames. The table
  // is allocated only while the status bar shows book page numbers.
  BookPageCounts bookPages;
  // The other chapter being counted. It builds only while `section` is not building: two builds
  // would share the book's CSS parser.
  std::unique_ptr<Section> bookPagesSection;
  // Next spine item to count, and the one being counted while bookPagesSection is set.
  int bookPagesCursor = 0;
  // The last loop() did a step of the count and nothing else.
  bool loopOnlyCountedPages = false;
  // Current chapter when freeing cached glyphs did not make room to start a count. Not tried again until
  // the reader is in another chapter, so page turns do not lose their prewarmed glyphs for nothing.
  int bookPagesReclaimFailedSpine = -1;
  // Chapter found to need a build while no build may start yet.
  int bookPagesUncachedSpine = -1;
  // How long the reader must stay on a page before a build starts for counting. Starting one can
  // block page turns while a large chapter is unzipped.
  static constexpr unsigned long BOOK_PAGES_START_DELAY_MS = 1000;
  // Chapters that failed to count in this visit. A failed chapter is tried again only after the
  // others; after MAX_BOOK_PAGES_FAILURES counting stops until the book is opened again.
  uint8_t bookPagesFailures = 0;
  static constexpr uint8_t MAX_BOOK_PAGES_FAILURES = 3;
  // Key of a layout whose table could not be allocated, so the allocation is not retried each frame.
  uint32_t bookPagesFailedKey = 0;
  // Layout the current section was loaded or built with.
  std::optional<ReaderRenderSpec> sectionSpec;
  // Requires the render lock. Opens the table for the current layout, or frees it when book page
  // numbers are not shown.
  void syncBookPages();
  // Requires the render lock. Every reader build calls this first: two builds would share the
  // book's CSS parser. The pages laid out so far stay in a partial section file.
  void stopBookPagesBuild() { bookPagesSection.reset(); }
  // Requires the render lock. For a layout change: the pages laid out so far are of no use.
  void dropBookPagesBuild();
  // Requires the render lock. Frees the count of this chapter and moves on to the next one.
  void failBookPagesCount(int spine);
  // Requires the render lock. False if the heap is too low to count. While a chapter is being counted,
  // or when one may start, frees cached glyphs first, then the chapter being counted.
  bool bookPagesHeapGate(bool mayStartBuild = false);
  // Requires the render lock. The rest of the current chapter could not start to build. Returns true
  // if its pages are gone too: the section is freed and a render that loads it again is requested.
  bool partialRebuildFailed();
  // Requires the render lock. Starts a build for counting. May lend the framebuffer.
  bool startIdleBuild(Section& target);
  // One counting step. Returns true if it did work this frame.
  bool bookPagesTick();
  BookPagePosition currentBookPage() const;
  void releaseBackgroundWork() override;
  bool anyButtonPressed() const;
  // A button or finger is down, or a page turn is queued.
  bool inputActive() const;
  // A background build failed in this spine. The error would likely recur, so from then on the
  // spine is built only as far as the reader goes; pages from earlier build steps stay readable.
  int backgroundBuildFailedSpine = -1;
  // Bluetooth page turner: every chapter build stops the radio until the chapter is built and its
  // page is shown. False: the radio still holds or is taking the heap, and the build must not run.
  std::atomic<bool> radioReleasedForBuild{false};
  bool makeRoomForChapterBuild();
  static constexpr uint32_t BUILD_ROOM_WAIT_MS = 5000;
  static constexpr uint32_t BUILD_ROOM_STEP_MS = 50;
  bool inputOverPage() const override { return overlay != Overlay::None || ReaderActivity::inputOverPage(); }
  // "Connecting Bluetooth…" or "Bluetooth failed" in place of the status bar title.
  mutable LinkNoteTitle linkNoteTitle;
  static constexpr size_t RENDER_MIN_FREE_HEAP = 24 * 1024;
  static constexpr int PARTIAL_REBUILD_START_MARGIN = 15;
  static constexpr int BUILD_POPUP_PAGE_THRESHOLD = 20;
  static constexpr size_t BUILD_POPUP_BYTE_THRESHOLD = 96 * 1024;
  static constexpr unsigned long BUILD_POPUP_DEADLINE_MS = 1000;
  bool buildPopupPending = false;
  void showBuildPopup(GfxRenderer& renderer, int& pagesUntilFullRefresh);
  bool applyDeferredReposition();
  void clearDeferredReposition();
  bool pageTurnLocked(bool isForward);  // Caller holds RenderLock.
  void rememberCurrentContentOffset();
  bool saveProgress(int spineIndex, int currentPage, int pageCount);
  void jumpToPercent(int percent);
  void onReaderMenuConfirm(EpubReaderMenuActivity::MenuAction action);
  int currentTocIndex() const;
  // Live section position, or the values cached before a child screen
  // released the section.
  ChapterPosition chapterPosition() const;
  int bookPercentFor(const ChapterPosition& position) const;
  void openReaderMenu();
  // reopenMenu: return to the reader menu on exit, else repaint the page.
  void openTextSettings(bool reopenMenu);
  void openBookmarks(bool reopenMenuOnCancel);
#if FREEINK_CAP_TOUCH
  bool onTapZoneAction(tap_zones::Action action) override;
#endif
  // Toolbar reader menu (see Overlay above).
  bool usesToolbarMenu() const;
  // The toolbar and its panels are UI drawn over the page: on a gray-UI panel
  // their frames go out as 16-level images like any other screen's. Begun when
  // the chrome is painted, ended once that paint has been pushed.
  bool overlayGrayFrame = false;
  // The page on screen went out with a grayscale pass (images or AA text).
  bool pageShownWithGrays = false;
  void endOverlayGrayFrame();
  void openOverlay(Overlay target);
  void closeOverlayToPage();
  void discardOverlayPage();
  void handleOverlayInput();
  void renderOverlay();
  std::string currentChapterTitle() const;
  // Text panel rows (font, size, line spacing, alignment, focus reading).
  std::string textRowName(int row) const;
  std::string textRowValue(int row) const;
  void showTextRowPopup(int row);
  // Persist + re-paginate + re-render under the open panel (live preview).
  void applyTextSettingLive();
#if FREEINK_DEVICE_METALIO_EINK4_PLUS
  void stepFontSize(int direction);
#endif
  void paintOverlayPopup();
  // Persist the reader text settings, (re)load the selected SD font, and
  // re-paginate the current chapter so changes apply without re-opening the book.
  void applyReaderTextSettings();
  // More panel rows.
  void buildMoreActions();
  std::string moreRowName(int row) const;
  std::string moreRowValue(int row) const;
  void activateMoreRow(int row);
  void openFootnoteSelect(bool reopenMenuOnCancel);
  void openDictionaryWordSelect();
  // Selection to restore when returning from a dictionary lookup.
  ClipSelectionActivity::Selection pendingLookupSelection;
  ClipSelectionActivity::Selection lookupReturnSelection;
  void startClipSelection(int initialX = -1, int initialY = -1,
                          ClipSelectionActivity::Mode mode = ClipSelectionActivity::Mode::Clip);
  int clippingAtPoint(const Page& page, int x, int y) const;
  void openClippings();
  void applyProgressChange(const ProgressChangeResult& progress);
  bool launchKOReaderSync();
  unsigned long confirmLongPressThreshold() const;
  void toggleAutoPageTurn(uint8_t selectedPageTurnOption);
  void loadCachedBookmarks();
  void addBookmark();
  void updateBookmarkFlag();

  void navigateToHref(const std::string& href, bool savePosition = false);
  void restoreSavedPosition();

  void renderContents(std::unique_ptr<Page> page, int orientedMarginTop, int orientedMarginRight,
                      int orientedMarginBottom, int orientedMarginLeft);
  bool drawClippingHighlights(const Page& page, int fontId, int orientedMarginTop, int orientedMarginLeft,
                              int pageIndex = -1) const;
  void renderStatusBar() const;
  void applyOrientation(uint8_t orientation);
  void applyInitialOrientation() override;
  // The orientation the current layout was built for. The control center's
  // orientation tile can move SETTINGS.orientation while this reader sits on
  // the activity stack, and Pop restores it without onEnter(), so the drift has
  // to be noticed here rather than assumed away.
  uint8_t appliedOrientation = 0;

  // Modal shown when a protected book refuses to open (loan expired /
  // date unverified); OK exits, "Sync time" (when offered) verifies the
  // clock over Wi-Fi and reopens the book.
  OptionPopup loadFailurePopup;
  // Protection error captured by loadBook() for handleLoadFailure(); the
  // failed Epub itself does not outlive loadBook().
  std::string loadProtectionError;

  bool loadBook() override;
  bool handleLoadFailure() override;
  // Wi-Fi join + SNTP for a loan whose date could not be verified, then a
  // clean re-open of the book.
  void beginLoanTimeSync();
  std::string getBookTitle() const override { return epub ? epub->getTitle() : ""; }
  std::string getBookAuthor() const override { return epub ? epub->getAuthor() : ""; }
  std::string getBookThumbBmpPath() const override { return epub ? epub->getThumbBmpPath() : ""; }
  int getProgressBasisPoints() const override;
  // On the book's last page, with its chapter fully laid out (a partial layout's page total is an estimate).
  bool onLastPageOfBook() const;
  // The book percent at the end of the current page: as the status bar and toolbar show it.
  int pageEndPercent() const;
  void renderBook() override;
  void onEndOfBookRendered() override;

 public:
  explicit EpubReaderActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, std::string bookPath,
                              bool allowFastInitialRefresh)
      : ReaderActivity("EpubReader", renderer, mappedInput, std::move(bookPath), allowFastInitialRefresh) {}
  ~EpubReaderActivity() override;

  void loop() override;
  void prepareForSleep() override;
  void render(RenderLock&& lock) override;

  bool pageTurn(bool isForward) override;
  bool skipPages(int amount) override;
  bool remoteShortcut(bool readerMenu) override;
  bool isAtEndOfBook() const override;
  void onReturnFromEndOfBook() override;
  void onEndOfBookReplaced() override;

  bool skipLoopDelay() override;
  // Auto page turn is reading without input, so it must not trip the sleep timeout.
  bool preventAutoSleep() override { return automaticPageTurnActive; }
  // Counting book pages does not keep the device awake; it goes on when the book is open again.
  bool lastLoopWasIdle() const override { return loopOnlyCountedPages; }

  ScreenshotInfo getScreenshotInfo() const override;
  CrossPointPosition getCurrentPosition() const;
};
