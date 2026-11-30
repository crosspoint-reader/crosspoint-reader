#pragma once
#include <DictIndex.h>
#include <Epub.h>
#include <Epub/FootnoteEntry.h>
#include <Epub/PageLink.h>
#include <Epub/Section.h>
#include <Epub/VerticalSection.h>
#include <Epub/blocks/ImageBlock.h>
#include <HalMemory.h>

#include <atomic>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "BookCharCounts.h"
#include "BookmarkEntry.h"
#include "ChapterPosition.h"
#include "ClipSelectionActivity.h"
#include "EpubReaderMenuActivity.h"
#include "LinkNoteTitle.h"
#include "ProgressMapper.h"
#include "ReaderActivity.h"
#include "ReaderToolbarUi.h"
#include "WordSelectionScan.h"
#include "components/OptionPopup.h"
#include "util/CjkScript.h"
#include "util/Dictionary.h"
#include "util/RecentPages.h"
#include "util/SentenceMining.h"

class EpubReaderActivity final : public ReaderActivity {
#ifdef BOARD_HAS_PSRAM
  // Reused for this reader's lifetime; never consumes internal RAM.
  HalMemory::PsramBuffer grayPlanes;
  size_t grayPlaneCapacity = 0;
#endif
  std::shared_ptr<Epub> epub;
  std::unique_ptr<Section> section = nullptr;
  std::unique_ptr<VerticalSection> verticalSection = nullptr;
  // Position in the active layout (vertical or horizontal); `fallback` when no chapter is loaded.
  int shownPage(int fallback) const;
  // Pages laid out so far; while a horizontal chapter builds, only up to its build watermark.
  int builtPageCount(int fallback) const;
  // The chapter's page total: estimated while a horizontal chapter builds, exact otherwise.
  int chapterPageTotal(int fallback) const;
  // Content offset of a page of the current chapter in the active layout; nullopt past the built pages.
  std::optional<uint32_t> visibleOffsetForPage(int page) const;
  // Spine index whose vertical section last failed to build (e.g. transient low-heap allocation
  // failure). Prevents an immediate automatic retry loop: without this, verticalSection.reset()
  // on failure leaves `!verticalSection` true, so the very next render() call retries the same
  // expensive build (indexing an entire chapter) again -- observed on a real device as an
  // indefinite "Indexing" popup that silently re-failed every ~12 seconds with no visible error.
  int failedVerticalSpineIndex = -1;
  // Same guard as failedVerticalSpineIndex, for horizontal-mode Section builds. Without this,
  // section.reset() on a build failure leaves `!section` true, so the next render() retries the
  // same build immediately -- observed as an indefinite "Indexing" popup on a chapter whose
  // horizontal build fails for the same reason vertical builds can (a hard-to-satisfy contiguous
  // allocation, e.g. the zip inflate window, failing under a tight/fragmented heap).
  int failedSectionSpineIndex = -1;
  int currentSpineIndex = 0;
  int nextPageNumber = 0;
  std::optional<uint16_t> pendingPageJump;
  // Set when navigating to a footnote href with a fragment (e.g. #note1).
  // Cleared on the next render after the new section loads and resolves it to a page.
  std::string pendingAnchor;
  int cachedSpineIndex = 0;
  int cachedChapterTotalPageCount = 0;

  // Snapshot of the layout-affecting settings the currently-resident section was
  // built with. The reader menu is pushed on top of this activity, so editing a
  // setting (e.g. screenMargin) never null-resets the section -- the new value
  // moves the draw origin but the cached line layout keeps the old width, so text
  // overflows one side until the book is reopened. render() compares this against
  // the current settings and reflows in place on a mismatch.
  // The spec the resident section was laid out with: the same struct the section caches key on,
  // so a setting that invalidates the cache file also reflows the page in place.
  ReaderRenderSpec sectionLayoutSpec;

  // Per-book reader preferences. The global settings page (opened from home)
  // holds the DEFAULTS: a book with no prefs file opens with them. Once a book
  // has been opened, its reading-relevant settings are pinned to the book
  // (readerprefs.bin in its cache dir) and reapplied on every open; settings
  // edited while reading affect only the book -- the global values captured in
  // globalPrefsSnapshot are restored (RAM and, if a mid-session save leaked
  // book values into the global file, re-saved) on exit. Vertical/furigana
  // overrides already live per-book in progress.bin and are untouched.
  struct ReaderPrefs {
    uint8_t fontFamily = 0;
    char sdFontFamilyName[32] = {};
    // Point size since the 1.5.0 merge (was a size-enum slot); see PREFS_VERSION.
    uint8_t fontPointSize = 0;
    uint8_t lineSpacing = 0;
    uint8_t screenMargin = 0;
    uint8_t bookCssMargins = 0;
    uint8_t paragraphAlignment = 0;
    uint8_t embeddedStyle = 0;
    uint8_t hyphenationEnabled = 0;
    uint8_t focusReadingEnabled = 0;
    uint8_t imageRendering = 0;
    uint8_t orientation = 0;
    bool operator==(const ReaderPrefs&) const = default;
  };
  std::string paceFilePath() const override { return epub ? epub->getCachePath() + "/pace.bin" : std::string(); }
  ReaderPrefs globalPrefsSnapshot;
  // Text profiles: a book reads with its script's profile (CrossPointSettings::textProfile).
  // latinTextProfile_ is the Latin profile as it was on open; openTextProfile_ the values the book
  // opened with, so on close only what the reader changed goes back into the book's profile.
  CrossPointSettings::TextProfileId bookTextProfile_ = CrossPointSettings::TextProfileId::Latin;
  bool bookPrefsApplied_ = false;
  CrossPointSettings::TextProfile latinTextProfile_{};
  CrossPointSettings::TextProfile openTextProfile_{};
  void applyBookTextProfile();
  void storeBookTextProfile();
  // Pins the reading settings to the book and puts the global ones back. Needs epub.
  void restoreGlobalReaderSettings();
  static ReaderPrefs capturePrefsFromSettings();
  static void applyPrefsToSettings(const ReaderPrefs& prefs);
  bool loadBookPrefs(ReaderPrefs& out) const;
  void saveBookPrefs(const ReaderPrefs& prefs) const;
  std::optional<uint32_t> cachedVisibleTextOffset;
  // Visible-codepoint offset of the page currently on screen, captured when the page is loaded
  // (Page::visibleTextOffset). Lets saveProgress persist the offset without reopening section.bin.
  std::optional<uint32_t> currentPageVisibleOffset;
  // Explicit "land at this visible-codepoint offset in the target spine" request (bookmark open).
  // Resolved in render() once the section is loaded/built far enough, then cleared. Unlike a
  // settings-change reposition it always resolves by content, so it survives any re-pagination.
  std::optional<uint32_t> pendingOffsetJump;
  unsigned long lastPageTurnTime = 0UL;
  unsigned long pageTurnDuration = 0UL;
  // A turn that arrived while a render was in flight (or inside the debounce
  // gap), latched instead of dropped: -1 back, +1 forward, 0 none. Holds at
  // most one turn — mashing collapses to the latest direction — and is
  // executed by loop() once the render task is idle again.
  int8_t pendingManualTurn = 0;
  bool pendingManualTurnTouch = false;
  // Signals that the next render should reposition within the newly loaded section
  // based on a cross-book percentage jump.
  bool pendingPercentJump = false;
  // Normalized 0.0-1.0 progress within the target spine item, computed from book percentage.
  float pendingSpineProgress = 0.0f;
  bool pendingScreenshot = false;
  bool pendingSyncSaveError = false;
  // Consecutive page-load failures. Each failure drops the section and rebuilds on the next render,
  // which recovers a transiently corrupt cache; capped so a persistently bad page can't spin forever.
  uint8_t pageLoadRetryCount = 0;
  static constexpr uint8_t MAX_PAGE_LOAD_RETRIES = 3;
  bool automaticPageTurnActive = false;
  bool showBookmarkMessage = false;
  // "No dictionary set" popup, shown when a lookup is triggered without a configured dictionary.
  bool showDictionaryMessage = false;
  unsigned long dictionaryMessageTime = 0UL;
  bool ignoreNextConfirmRelease = false;
  bool showFontDamagedMessage = false;
  unsigned long fontDamagedMessageTime = 0UL;
  bool showClippingMessage = false;
  StrId clippingMessage = StrId::STR_CLIPPING_SAVED;
  unsigned long clippingMessageTime = 0UL;
  bool currentPageBookmarked = false;
  // Idle-time glyph prewarm: after a page settles, scan the pages after it (scan
  // mode draws nothing) and load their missing glyphs during idle, so the next
  // turn's in-render prewarm is a cache hit instead of ~100 ms of SD reads on the
  // page-turn critical path. idlePrewarmOffset counts the pages warmed ahead of
  // this position (FontCacheManager::getIdleLookaheadPages caps it).
  int idlePrewarmSpine = -1;
  int idlePrewarmPage = -1;
  int idlePrewarmOffset = 0;
  bool idlePrewarmBackward = false;
  unsigned long lastRenderCompleteMs = 0;
  bool bookmarkRemoved = false;  // true when last toggle removed (controls popup text)
  std::vector<BookmarkEntry> cachedBookmarks;
  // Tracks whether this book is currently removed from Recent Books by the
  // removeReadBooksFromRecents feature (set at End-of-Book, cleared if paged back in).
  bool recentsEntryRemoved = false;
  // Per-book vertical text override: -1 = auto (detect from language), 0 = off, 1 = on
  int8_t verticalOverride = -1;
  // Per-book furigana override: -1 = follow the text profile, 0 = off, 1 = on
  int8_t furiganaOverride = -1;
  // Per-book Furigana Size override: -1 = follow the text profile, else the size index. Stored with
  // furiganaOverride (EpubReaderUtils::packFurigana).
  int8_t furiganaSizeOverride = -1;
  // Per-book language (cjk::LanguageChoice): LANG_AUTO follows the tag, else the user's pick for a
  // mis-tagged book. Kept with the sniff result in the book's language.bin.
  uint8_t languageOverride = 0;
  // What the content sniff found when the tag named no CJK language: 0 = not yet sniffed,
  // a LanguageChoice, or LANGUAGE_SNIFFED_NONE for a Latin book (so it is not sniffed again).
  uint8_t detectedLanguage = 0;
  static constexpr uint8_t LANGUAGE_SNIFFED_NONE = 0xFF;
  unsigned long bookmarkMessageTime = 0UL;
  // Set when the reader is left at end-of-book and SETTINGS.moveFinishedToReadFolder is on.
  // Consumed in onExit() to relocate the finished book into /Read/.
  bool pendingReadFolderMove = false;

  // Toolbar reader menu (SETTINGS.readerMenuStyle == READER_MENU_TOOLBAR): drawn
  // over the page instead of pushing the full-screen list menu. Select opens the
  // dock; its tools open the Contents/Text/More bottom-sheet panels or translate the page.
  enum class Overlay { None, Toolbar, Contents, Text, Page, More };
  // Each dock tool's panel; Translate is an action and has none.
  static constexpr Overlay kToolPanels[] = {Overlay::Contents, Overlay::Text, Overlay::Page, Overlay::None,
                                            Overlay::More};
  static_assert(std::size(kToolPanels) == ReaderToolbarUi::kToolCount, "one panel entry per dock tool");
  // The Text and Page panels: control rows instead of a list.
  bool controlPanelOpen() const { return overlay == Overlay::Text || overlay == Overlay::Page; }
  // The glyph slab only while a panel is up: page text is prewarmed and never uses it, and its
  // 24KB split the heap the page and Word Lookup need; panels keep their fast redraws.
  bool wantsGlyphSlab() const override { return overlay != Overlay::None; }
  Overlay overlay = Overlay::None;
  int focusedTool = 0;  // the open panel's tool: 0=Contents, 1=Text, 2=Page, 4=More
  // Dock button cursor, a ReaderToolbarUi::kFocus* value: chapter steps, bookmark, then the tools.
  int toolbarControl = ReaderToolbarUi::kFocusFirstTool;
  // Whether the dock shows Translate: a Gemini key is set. Checked when the dock opens.
  bool translateAvailable_ = false;
  bool toolShown(const int tool) const { return tool != ReaderToolbarUi::kTranslateTool || translateAvailable_; }
  int panelIndex = 0;  // selected row within the active panel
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
  // The panel's button cursor is on its tool row (toolbarControl names the tool), below the rows.
  bool panelToolRowFocused = false;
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
  // Chapter-wide footnote list from the section file's footnote table (v32+): the panel shows
  // ALL of the chapter's notes, opening at the one nearest the current page.
  std::vector<std::pair<uint16_t, FootnoteEntry>> sectionFootnotes;
  // The chapter-wide table only exists on disk once the build FINALIZES, so a visit that has to
  // build the section loads nothing at chapter open and nothing re-reads it afterwards -- the
  // whole chapter's notes silently vanish for that visit (menu entry included). Top the list up
  // wherever it is consumed instead of trusting the one load.
  void refreshSectionFootnotesIfBuilt();
  // Flattened entries handed to the footnote panel (must outlive the activity, which keeps a
  // reference); rebuilt on each open.
  std::vector<FootnoteEntry> footnotePanelEntries;
  std::vector<PageLink> currentPageLinks;
  int currentPageLinkMarginLeft = 0;
  int currentPageLinkMarginTop = 0;
  struct SavedPosition {
    int spineIndex;
    int pageNumber;
  };
  static constexpr int MAX_FOOTNOTE_DEPTH = 3;
  SavedPosition savedPositions[MAX_FOOTNOTE_DEPTH] = {};
  int footnoteDepth = 0;
  // The back-stack outlives the reader (sleep, home) in links.bin so Back
  // still returns to where a followed link was tapped.
  void saveLinkStack() const;
  void loadLinkStack();

  // --- Background image-cache warm (render-task tail) ---
  // After a page is fully displayed, the render task warms the NEXT page's image .pxc pixel
  // cache in place (ImageBlock::warmCache, cacheOnly decode) so landing on a full-page
  // illustration is a cache read instead of a multi-second decode. No extra task: the warm
  // runs at the tail of render(), still holding the RenderLock, and gets out of the way via
  // cooperative cancellation with two signals polled per decode block:
  //   1. imageWarmInputStamp_ -- bumped by the loop task on ANY button press (and in
  //      pageTurn() for tilt/auto turns) BEFORE any handler can push/pop an activity or take
  //      the RenderLock, so those blocking acquires only ever wait one decode block.
  //   2. the render task's own pending task-notification value -- a queued render (page turn
  //      already requested, requestUpdateAndWait from another task) cancels the warm even
  //      when no new button press is involved.
  std::atomic<uint32_t> imageWarmInputStamp_{0};
  uint32_t imageWarmStampSnapshot_ = 0;  // render task only: stamp value at warm start
  uint32_t renderInputStamp_ = 0;        // render task only: stamp value when render() began
  // The chapter whose every image cache the idle warm has already visited, so later render tails
  // only check the pages around the reader. Render task only.
  struct ImageWarmScope {
    int spine = -1;
    uint16_t width = 0;
    uint16_t height = 0;
    int fontId = 0;     // font size moves CSS-em image sizes, and with them the cache dimensions
    int pageCount = 0;  // a rebuilt layout (other settings) changes it
    bool vertical = false;
    bool operator==(const ImageWarmScope& o) const {
      return spine == o.spine && width == o.width && height == o.height && fontId == o.fontId &&
             pageCount == o.pageCount && vertical == o.vertical;
    }
    bool operator!=(const ImageWarmScope& o) const { return !(*this == o); }
  };
  ImageWarmScope imageWarmChapterDone_;
  std::string imageWarmFailedPath_;  // render task only: give-up-once decode-failure target
  struct DeferredRedrawKey {
    int spine = -1;
    int page = -1;
    bool vertical = false;
    bool operator==(const DeferredRedrawKey& o) const {
      return spine == o.spine && page == o.page && vertical == o.vertical;
    }
  };
  DeferredRedrawKey lastDeferredRedraw_;  // render task only
  static constexpr uint32_t NO_IMAGE_REFINE = UINT32_MAX;
  std::atomic<uint32_t> pendingImageRefine_{NO_IMAGE_REFINE};
  std::atomic<uint32_t> requestedImageRefine_{NO_IMAGE_REFINE};
  // The page last redrawn in full because its B/W pass could not decode an image (readerLoop).
  std::atomic<uint32_t> imageRetryKey_{NO_IMAGE_REFINE};
  std::atomic<bool> imageRetryRequested_{false};  // the next image-page render is that redraw
  // A grayscale refine is waiting for the render task: the chapter-wide image warm yields to it.
  bool imageRefinePending() const {
    return pendingImageRefine_.load(std::memory_order_relaxed) != NO_IMAGE_REFINE ||
           requestedImageRefine_.load(std::memory_order_relaxed) != NO_IMAGE_REFINE;
  }
  void warmNextPageImageCache(uint16_t viewportWidth, uint16_t viewportHeight);
  // Everything after a page reached the panel, vertical or horizontal: sync-error notice, panel
  // hand-off, screenshot, popups, image warm, and the toolbar redrawn over the new page.
  void finishPageRender(uint16_t viewportWidth, uint16_t viewportHeight);
  // Background next-chapter build: the two layouts differ only in these two steps.
  enum class SilentBuildResult : uint8_t { Built, Cancelled, Failed };
  int builtChapterPageCount(int spineIndex, uint16_t viewportWidth, uint16_t viewportHeight) const;  // -1: unbuilt
  SilentBuildResult buildChapterSilently(int spineIndex, uint16_t viewportWidth, uint16_t viewportHeight);
  // Cache-only decode of a PNG whose decoder does not fit the heap, inside a framebuffer loan.
  ImageBlock::WarmResult warmImageWithFramebufferLoan(const ImageBlock& block);
  bool imageWarmHeapOk() const;
  static bool imageWarmShouldCancel(const void* ctx);
  // True when the next turn has already been requested: a button is physically down, or a render
  // is queued on this task. Call from the render task only.
  //
  // Gate SPECULATIVE tail work on this -- work whose only value is to make the NEXT render
  // faster. It runs on the render task, so it delays the render it is preparing for; when the
  // reader is paging rapidly the page it prepared is skipped past anyway.
  //
  // Do NOT gate work whose absence has a cost of its own. Two that must stay unconditional, both
  // learned the hard way: silentIndexNextChapterIfNeeded() (skipping defers a chapter build into
  // the reader's path, seconds with an Indexing popup) and saveProgress() (the record is restored
  // from by the progress-sync path, so a stale one snaps the reader backwards mid-skim).
  bool nextTurnAlreadyRequested() const;
  // Shared tail of both render paths: next-chapter index, neighbour-page glyph warm, progress
  // save. `vertical` selects the section type; the margins are used by the horizontal warm only.
  // Safe to call inside an async refresh window -- nothing here touches the framebuffer.
  void runPostRenderTail(uint16_t viewportWidth, uint16_t viewportHeight, bool vertical, int marginLeft, int marginTop);
  // Viewport of the last render(), captured so loop()'s lazy partial-extension start
  // builds with IDENTICAL layout parameters to the pages already rendered (a mismatch
  // would paginate differently than the partial being extended). 0 = no render yet.
  uint16_t buildViewportWidth = 0;
  uint16_t buildViewportHeight = 0;
  // Set when the lazy extension start failed, so loop() doesn't retry (and log) every
  // tick; the blocking extension in render() remains the fallback past the watermark.
  bool partialRebuildStartFailed = false;

  // Last position persisted by render()'s saveProgress, used to skip redundant
  // writeAtomic calls on no-op re-renders (menu/bookmark/screenshot).
  int lastSavedSpineIndex = -1;
  int lastSavedPage = -1;
  int lastSavedPageCount = -1;
  // Chapter title shown in the status bar, cached per spine item.
  mutable int statusTitleSpine = -1;
  mutable std::string statusTitle;

  void renderContents(std::unique_ptr<Page> page, int orientedMarginTop, int orientedMarginRight,
                      int orientedMarginBottom, int orientedMarginLeft, bool glyphsAlreadyWarm = false,
                      bool grayscaleRefineOnly = false);
  // Horizontal analog of prewarmedVPage_: the page index whose glyphs currently sit warm in
  // the font cache from the idle next-page prewarm; -1 = cold/unknown. Written on the render
  // task only.
  int prewarmedHPage_ = -1;
  void renderStatusBar() const;
  // Bulk-loads a vertical page's glyphs into the SD-font mini cache (heap-gated). Returns
  // false when the heap was too tight to prewarm -- rendering still works via the slower
  // per-glyph on-demand path.
  bool prewarmVerticalPageGlyphs(const VerticalPage& vpage);
  // True only while a mid-build early render is running (the build is paused mid-layout and
  // resumes the moment it returns). Selects the conservative prewarm heap floor there, and the
  // reading floor everywhere else -- see prewarmVerticalPageGlyphs().
  bool duringEarlyBuildRender_ = false;
  // Draws one vertical TEXT page into the framebuffer; shared by the normal render path and
  // the early-first-render hook. Does not touch the display. glyphsAlreadyWarm skips the
  // prewarm when the page's glyphs were pre-loaded during idle (see prewarmedVPage_).
  // imagesOnly: just the page's inline images, for their grayscale refine while the text stays B/W.
  void renderVerticalPageBody(const VerticalPage& vpage, bool glyphsAlreadyWarm = false, bool imagesOnly = false);
  // Gray planes of the vertical text page over its B/W base, then the gray waveform: the text when
  // anti-aliasing is on, the inline images always. Reads the page afresh (the post-render tail's
  // warm reuses the single-page cache). Cancelled by input; controller RAM is re-synced either way.
  void renderVerticalGrayPlanes(bool withText, bool withImages);

  // One grayscale pass over the B/W page already on the glass: both planes drawn by `draw` and shown
  // with one gray waveform. Strip panels upload band by band from a small scratch; panels without
  // strip uploads (UC8279: X4 Pro, X4C) take whole frames with the B/W page parked meanwhile.
  // `cancel` is polled between bands and planes; a cancelled pass shows nothing. Either way the
  // controller is re-synced from the B/W framebuffer for the next differential turn.
  struct GrayPassSpec {
    // Band uploads, or whole frames with the B/W page parked. Taken from the capabilities of the
    // grayscale mode in use (an absolute mode can lack strips where the overlay mode has them).
    bool strips = true;
    int stripRows = 80;            // preferred band height; falls back to 80 when the scratch won't fit
    uint8_t clear = 0x00;          // plane background: 0x00 overlay masks, 0xFF absolute planes
    bool absolute = false;         // an absolute base already started: abort it if no plane is drawn
    bool resyncIfSkipped = false;  // re-sync the controller even when no plane could be drawn
  };
  enum class GrayPassResult : uint8_t { Shown, Cancelled, Skipped };

  // A page with images, horizontal or vertical: B/W at once, grays once the reader rests on the
  // page (readerLoop's idle refine), or -- with an absolute waveform -- right behind its base.
  struct ImagePageSpec {
    int page = 0;
    bool refineOnly = false;  // this render IS the idle refine: the B/W page is already on the glass
    bool absolute = false;    // UC8279 absolute quality waveform: base and planes in one go
    // Start the B/W refresh and return; the caller waits for it (waitRefreshComplete) after the work
    // it overlaps. Only valid where an async refresh can be the later gray pass's base (asyncBase).
    bool asyncBw = false;
    GrayPassSpec gray;
  };
  // drawPage puts the B/W page (status bar included) into the framebuffer; drawPlanes draws one
  // gray plane. Both run on the refine too: the B/W page is the baseline the re-sync reads from.
  // wantsGray says whether anything on the page has gray tones (see imageWantsGrayPass). It is asked
  // after drawPage: a first view extracts its images while drawing, and only then can they be probed.
  template <typename DrawPage, typename DrawPlanes, typename WantsGray>
  void presentImagePage(const ImagePageSpec& spec, DrawPage&& drawPage, DrawPlanes&& drawPlanes, WantsGray&& wantsGray);
  uint32_t imageRefineKey(int page) const {
    return (static_cast<uint32_t>(currentSpineIndex) << 16) | static_cast<uint16_t>(page);
  }
  // Whether this render is the idle refine readerLoop requested for `page` (consumes the request).
  bool takeRequestedImageRefine(int page) {
    return requestedImageRefine_.exchange(NO_IMAGE_REFINE, std::memory_order_relaxed) == imageRefineKey(page);
  }
  // A 1-bit BMP has no gray tones for the planes to lift, and the BMP decoder writes no pixel
  // cache, so a gray pass would re-decode it from SD for no visible change.
  // Async B/W for a vertical page with images: the panel must accept an async refresh as the base of
  // the gray pass that follows, unless none follows.
  bool canShowImagePageAsync() const {
    return renderer.supportsAsyncRefresh() && renderer.grayscaleCapabilities().asyncBase;
  }
  static bool imageWantsGrayPass(const std::string& imagePath);
  template <typename Draw, typename Cancel>
  GrayPassResult runGrayPass(const GrayPassSpec& spec, Draw&& draw, Cancel&& cancel);
  // Page index whose glyphs currently sit in the SD-font mini cache from the idle next-page
  // warm; -1 = cache cold/unknown. Kindle-class turns: the NEXT page's glyphs are loaded
  // while the reader looks at the current one, so a forward turn renders warm (~200ms)
  // instead of paying the ~500-700ms per-page SD bulk load at button time.
  int prewarmedVPage_ = -1;
  // The vertical page index actually drawn by the last render, captured BEFORE the draw.
  // verticalSection->currentPage can advance mid-render (a button press during a 100-700ms
  // render), so the post-render warm must not re-read it -- see the warm block in render().
  int renderedVPage_ = -1;
  // Evidence gate for the pre-render font release (see RESUME_HEAP_FLOOR in render()), which costs a
  // full font-cache rebuild on the next render -- kern classes, mini kern, advance table, glyph
  // groups, ~400ms. These track whether the PREVIOUS render ran short of glyph memory: a clean render
  // means the heap is adequate at this level, so do not release. Needed because vertical reading sits
  // at maxAlloc 12-32K, where a bare floor test is true almost always.
  uint32_t starvedGlyphsAtLastRender_ = 0;
  bool forceFontReleaseCheck_ = true;  // armed on entry: the resume path this was written for
  // Backoff for the silent next-chapter index when the heap is too tight to build clean:
  // without it the attempt re-fires every tick while the reader sits on a chapter's last two
  // pages, and each attempt releases the font caches (cold glyphs on the next turn) for
  // nothing -- observed on device firing at 1Hz+ with maxAlloc pinned at the same value.
  uint32_t silentIndexBackoffUntilMs_ = 0;
  // Page index the last vertical render actually drew. The idle warm evicts it (the mini font
  // cache holds exactly one page), so running that warm again after a re-render of the SAME
  // page -- status bar tick, closed menu, bookmark toast -- costs two bulk SD loads and buys
  // nothing. Device log: "idle warm page=20" twice around one re-render of page 19.
  int lastRenderedVPage_ = -1;
  // Direction of the most recent page turn; the idle warm follows it (forward turns warm
  // the next page, backward turns the previous one) so sustained paging in EITHER
  // direction hits a warm cache. Written by pageTurn() on the loop() task.
  std::atomic<bool> lastTurnForward_{true};
  // Early-first-render: invoked mid-build by VerticalSection the moment the reader's target
  // page is laid out (and again for every mid-build page-turn request), so text is on screen
  // seconds into a ~17s whole-chapter build and the user can keep turning pages while the
  // rest of the chapter builds.
  static void earlyRenderVerticalPageThunk(void* ctx, const VerticalPage& page, int pageIndex);
  // Loading notice for UI actions waiting behind a running build. Called between pages on the
  // render task, so it shares the framebuffer with the page render rather than racing it.
  static void buildNoticeThunk(void* ctx);
  // One slice of a vertical chapter build that render() left running; finishes it when done.
  void tickVerticalBuild();
  // Set by tickVerticalBuild() when the build finished: the next render() positions the page in the
  // finished section instead of loading it. Loop and render task share it under the RenderLock.
  bool verticalBuildFinished_ = false;
  // Overlay work the loop task handed to the render task because the render lock was taken (the
  // render task holds it through a whole refresh). Taken once by the next render().
  enum class OwedOverlayOp : uint8_t { None, PaintFirstOpen, PaintOver, Close };
  std::atomic<uint8_t> owedOverlayOp_{static_cast<uint8_t>(OwedOverlayOp::None)};
  // A first-open paint wins over a repaint: the snapshot must be taken of the bare page.
  void oweOverlayPaint(bool firstOpen);
  void oweOverlayClose() { owedOverlayOp_.store(static_cast<uint8_t>(OwedOverlayOp::Close)); }
  OwedOverlayOp takeOwedOverlayOp() {
    return static_cast<OwedOverlayOp>(owedOverlayOp_.exchange(static_cast<uint8_t>(OwedOverlayOp::None)));
  }
  // A close the render task was asked to do: from then on the page is drawn without the chrome and
  // input goes to the page. overlay and toolbarUi stay as they are until the loop task, which owns
  // them, applies the close (applyPendingOverlayClose()).
  std::atomic<bool> overlayClosePending_{false};
  // Input reached the page while the close was owed: render the page instead of the snapshot.
  std::atomic<bool> closeSnapshotStale_{false};
  // Set once the setup in openOverlay() is complete; the render task draws no chrome before that.
  std::atomic<bool> overlayReady_{true};
  // What the render task draws: an overlay that is set up and not being closed.
  // overlayReady_ is read first (acquire): it orders the reads of overlay and toolbarUi after it.
  bool overlayDrawn() const {
    return overlayReady_.load(std::memory_order_acquire) && !overlayClosePending_ && overlay != Overlay::None;
  }
  // The snapshot-and-chrome paint over the page in the framebuffer, with one fast refresh.
  void paintOverlayOnPage(bool firstOpen);
  // Restores the page under the chrome with the render lock held. True when the page is back on
  // screen; false when the caller must render the page.
  bool restorePageUnderOverlay();
  // Loop task: drops overlay and toolbarUi once no render can be drawing them.
  void applyPendingOverlayClose();
  // Drops the vertical section, and with it a finish that render() has not placed yet. The only way
  // the verticalSection member may be dropped.
  void dropVerticalSection() {
    verticalSection.reset();
    verticalBuildFinished_ = false;
  }
  // The page the last forward turn during a vertical build asked for, until the build shows it;
  // -1 when none. Under buildTurnMutex_ while a build runs.
  int midBuildTurnTarget_ = -1;
  // Orders a turn during a build (loop task) against the early render and the anchor's page
  // renumbering (render task, or loop task inside a tick). Held only for a few stores.
  std::mutex buildTurnMutex_;
  // Background-build accounting, logged when it finishes: ticks, time inside slices, wall time.
  uint32_t verticalTickCount_ = 0;
  uint32_t verticalTickBusyMs_ = 0;
  uint32_t verticalTickWallStartMs_ = 0;
  void requestVerticalBuildNotice();
  void earlyRenderVerticalPage(const VerticalPage& page, int pageIndex);
  // True while a vertical chapter build runs on the render task. Read by pageTurn() on the
  // loop() task: while building, the section's pageCount is still 0, so the normal turn path
  // would misread every press as "past the last page" and jump to the next spine (observed:
  // a press during the build teleported the reader to the end of the book).
  std::atomic<bool> verticalBuildInProgress_{false};
  // The kept early page must be drawn again when its build ends; see repaintEarlyPageIfNeeded().
  bool earlyPageNeedsRepaint_ = false;
  void repaintEarlyPageIfNeeded();
  // True when the page currently on the panel drew images. Overlays opened on top
  // of it need a HALF pass to scrub the charge a FAST diff leaves behind.
  bool shownPageHasImages_ = false;
  // Early target/currently shown page; seeded before the hook so build-time turns work.
  // Written on the render task, read by pageTurn() on the loop() task.
  std::atomic<int> earlyDisplayedPage_{-1};
  bool earlyPageActuallyDisplayed_ = false;
  uint32_t earlyPageLoanCount_ = 0;  // renderer.frameBufferLoanCount() when the early page was drawn
  // Anchored relayout after a size change (see render()): the preview page's identity, and the
  // real index of that page once the full build reaches it.
  bool anchorPreviewBuild_ = false;
  std::atomic<bool> anchorPreviewShown_{false};
  std::atomic<int> anchorRealPage_{-1};
  int anchorSeedPage_ = -1;  // the estimated index the preview was drawn at
  uint32_t anchorPreviewStart_ = 0;
  size_t anchorPreviewGlyphs_ = 0;
  static void anchorPageThunk(void* ctx, int pageIndex);
  void silentIndexNextChapterIfNeeded(uint16_t viewportWidth, uint16_t viewportHeight);
  // fallbackOffset: the content offset to record when the page has no layout to read one from.
  bool saveProgress(int spineIndex, int currentPage, int pageCount, int8_t vertOverride, int8_t furiOverride,
                    std::optional<uint32_t> fallbackOffset = std::nullopt);
  // Pages laid out per incremental-build pump: on the render path (catching up to the page
  // being shown) and per loop() tick (background build of a large chapter). Kept small so a
  // background build chunk never noticeably delays input or a pending render.
  static constexpr int BUILD_PAGES_PER_CHUNK = 8;
  static constexpr int BACKGROUND_BUILD_PAGES_PER_TICK = 2;
  // Wall-clock cap on one background build tick. The tick runs on the loop task, so this is
  // also the delay it can add to handling a button press. Pages are not uniform (median ~23ms,
  // p90 ~79ms measured on device), so the page count alone does not bound it.
  static constexpr uint32_t BACKGROUND_BUILD_BUDGET_MS = 30;

  // MEMFIX-PORT: background-build heap floor; portable
  // Skip background build ticks below this free-heap floor. The parse path grows
  // word vectors of heap strings — throwing allocations that abort() on OOM under
  // -fno-exceptions (field crash: bad_alloc in ParsedText::addWord during a
  // background tick under heap pressure). The tick is deferrable work:
  // page-turn transients free up between turns and the build resumes; the render
  // path still builds the page it actually needs regardless of this floor.
  static constexpr size_t BACKGROUND_BUILD_MIN_FREE_HEAP = 32 * 1024;
  // Fragmentation floor for the same gate: a tick passed the free-heap floor at
  // 34.7 KB free but the largest block was ~11 KB, and a parse allocation inside the
  // tick aborted anyway. Free heap says how much memory exists; maxAlloc says whether
  // any single allocation can actually have it. 16 KB also keeps the advance-table
  // batch path (16 KB scratch) viable during builds.
  static constexpr size_t BACKGROUND_BUILD_MIN_MAX_ALLOC = 16 * 1024;
  // Requires the render lock; heap admission is checked separately by the build tick.
  bool backgroundBuildWanted() const;
  // Gate for a background build tick: true when the heap can take parse allocations.
  // Updates buildHeapPaused as a side effect.
  bool buildTickHeapGate();
  // Frees what reloads on demand (font caches, so the prewarmed-page claims go too). The one way
  // the reader trades caches for heap, in either layout.
  void releaseReloadableMemory();
  // Frees only what a render claims (font page slots, the glyph slab), even with plenty of total
  // free heap, keeping the SD fonts' advance tables: a build in progress measures with them, and rebuilding their 16KB
  // under build pressure fails (buildAdvanceTable OOM, dropped glyphs). For heap handed back to a live build.
  void releaseRenderFontMemory();
  // Every build of `section` starts here: Section::startBuild() empties the font caches, so the
  // prewarmed-page claims go with them.
  bool startSectionBuild(const ReaderRenderSpec& spec, const std::function<void()>& popupFn = nullptr);
  // Suspends `section`'s build and starts a new pause generation. When the commit failed and no
  // pages are left, drops the section so render() lays the chapter out again rather than showing
  // it empty. Returns whether `section` is still there.
  bool suspendSectionBuild();
  // True while the background build is gated on the heap floors. Lets skipLoopDelay()
  // return the loop to normal delay/power-saving during the pause: isBuilding() stays
  // true the whole time, and without this the loop would spin at full CPU speed doing
  // no build work — indefinitely, if the build context itself keeps the heap low.
  bool buildHeapPaused = false;
  // When the current pause began (0: not paused), and whether it has already released the caches.
  uint32_t buildHeapPausedSinceMs_ = 0;
  bool buildHeapPauseReleased_ = false;
  // Which build the pause belongs to. Bumped for every Section created and every build suspended
  // (both under the render lock) -- the only two ways a new build can begin -- so a build never
  // inherits an earlier one's timer or release.
  uint32_t buildGeneration_ = 0;
  uint32_t buildHeapPauseGeneration_ = 0;
  // A pause this long, caches already released, means the build's own context holds the heap below
  // the floors and no tick will ever run: suspend it (the partial stays) instead of holding it.
  static constexpr uint32_t BACKGROUND_BUILD_STALL_MS = 3000;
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
  // Heap floor for optional render-adjacent work (idle prewarm). Page
  // deserialization (TextBlock word vectors/strings) and glyph caching allocate
  // through throwing paths that abort() on OOM; skip deferrable work below it.
  static constexpr size_t RENDER_MIN_FREE_HEAP = 24 * 1024;
  // Below this much free heap the end-of-book cover decode borrows the SD fonts' memory: the JPEG
  // decoder asks for ~52 KB (MIN_FREE_HEAP_FOR_JPEG), and a little more leaves the ticket room.
  static constexpr uint32_t END_OF_BOOK_COVER_FREE_HEAP = 56 * 1024;
  // How many pages to keep laid out ahead of the reader for a still-building section. A page
  // turn is ~1s on e-ink and a page builds in ~30ms, so the reader can't out-click the builder
  // -- a tiny buffer is enough. The background build stops once the watermark is this far
  // ahead and resumes as the reader advances; building unbounded instead locked up input by
  // monopolizing the RenderLock. A giant single-spine book therefore never finalizes its .bin
  // in one sitting -- instant reopen comes from Section::suspendBuild() persisting the pages
  // already laid out as a partial file on exit/sleep.
  static constexpr int BUILD_WINDOW_AHEAD = 5;
  // Reopening a partial does NOT immediately restart its extension build (a whole-chapter
  // re-layout from page 0 -- minutes of background CPU + SD writes on a giant spine, wasted
  // when the reader never crosses the watermark that session). Instead loop() starts it once
  // the reader is within this many pages of the watermark: at ~30s per page read and ~100-300ms
  // per page rebuilt, this margin gives the rebuild ample runway to catch up (and finalize)
  // before the reader arrives.
  static constexpr int PARTIAL_REBUILD_START_MARGIN = BUILD_WINDOW_AHEAD;
  // Show the indexing popup when an initial build must lay out more than this many pages up front
  // (a deep resume/jump into a not-yet-built section), so it isn't a silent wait. Kept independent
  // of the small look-ahead window so ordinary landings stay popup-free.
  static constexpr int BUILD_POPUP_PAGE_THRESHOLD = 20;
  // Also show the popup when first building a spine larger than this (uncompressed bytes): its
  // whole HTML must be inflated before page 1 can lay out (the giant single-spine case), which is
  // a multi-second wait. Normal chapters are well under this and stay popup-free.
  static constexpr size_t BUILD_POPUP_BYTE_THRESHOLD = 96 * 1024;
  // Deadline backstop for the predictive gates above: if the blocking build-to-target still
  // hasn't produced the landing page this long after the build started, surface the popup
  // mid-build. Builds that finish under the deadline stay popup-free.
  static constexpr unsigned long BUILD_POPUP_DEADLINE_MS = 1000;
  // True only during onEnter's blocking build-to-target phase, until the popup has been
  // drawn. Gates showBuildPopup() so the parser's popup callback (which persists into
  // background buildSomeMore chunks) can never draw over a displayed page.
  bool buildPopupPending = false;
  // Draw the indexing popup mid-build (parser image-probe callback and deadline backstop).
  void showBuildPopup();
  // Map the cached content position into the rebuilt section (used after a
  // settings change re-paginates a chapter). Returns true if currentPage moved.
  // No-op while the section is still building or when the pagination is unchanged (plain resume).
  bool applyDeferredReposition();
  // The saved resume/reflow anchor is only valid until it has established the
  // initial landing page. Later user navigation must never be overwritten when
  // a background section build finishes.
  void clearDeferredReposition();
  void rememberCurrentContentOffset();
  // Where the last explicit jump (chapter, percent, bookmark, clipping, chapter skip) started.
  // Jump Back returns there and records the page it leaves, so a second Jump Back undoes it.
  struct JumpOrigin {
    int spineIndex = 0;
    int page = 0;
    int totalPages = 0;
    int bookPercent = 0;
    std::optional<uint32_t> visibleTextOffset;
  };
  std::optional<JumpOrigin> jumpOrigin;
  void rememberJumpOrigin();
  void jumpBack();
  // Jump Back's menu value ("42%"); empty without an origin.
  void formatJumpBackTarget(char* buf, size_t size) const;
  // Kept in jump.bin across sleep and reopening, consumed on load like links.bin.
  void saveJumpOrigin() const;
  void loadJumpOrigin();
  // Recent Pages: written by saveProgress() on the render task, read on the loop task.
  RecentPages recentPages;
  mutable std::mutex recentPagesMutex;
  // The place picked in the Recent Pages popup, for onReaderMenuConfirm(); 0 is the newest.
  int pendingRecentPageIndex = -1;
  void noteRecentPage(int spineIndex, int page, int pageCount, uint8_t percent, std::optional<uint32_t> offset);
  // Places before the page on screen, as "Chapter · Page 3 · 21:14"; empty when there are none.
  std::vector<std::string> recentPageLabels() const;
  bool hasRecentPages() const;
  void goToRecentPage(int index);
  // Kept in recent.bin; rewritten when the book closes.
  void saveRecentPages() const;
  void loadRecentPages();
  // Jump to a percentage of the book (0-100), mapping it to spine and page.
  void jumpToPercent(int percent) override;
  bool writeSyncedPosition() override;
  int syncedPositionPercent() override;
  bool offerHyphenationPack() override;
  // The book position an Insights-synced position maps to, and its percent here; false when the book has
  // none, or has been read past it here (then it is dismissed).
  bool mapSyncedPosition(CrossPointPosition& out, int& percent);
  void onReaderMenuConfirm(EpubReaderMenuActivity::MenuAction action);
  // Live section position, or the values cached before a child screen
  // released the section.
  ChapterPosition chapterPosition() const;
  int bookPercentFor(const ChapterPosition& position) const;
  // Opens the reader menu for the current position (short-press Confirm)
  void openReaderMenu();
  // Toolbar reader menu (see Overlay above).
  bool usesToolbarMenu() const;
  void openOverlay(Overlay target);
  void closeOverlayToPage();
  void discardOverlayPage();
  void handleOverlayInput();
  void renderOverlay();
  std::string currentChapterTitle() const;
  int currentTocIndex() const;
  // What a lookup screen needs from the book: the card's book fields, and where the word is for
  // vocabulary history. `pageIndex` is 0-based in the current chapter.
  sentencemining::BookContext lookupContext(std::string nextPageText, std::string language, int pageIndex);
  // The book's series, read once for vocabulary history; for the Epub it was read from.
  std::unique_ptr<Epub::SyncMetadata> vocabularyMetadata;
  const Epub* vocabularyMetadataBook = nullptr;
  // The open control panel's controls, in the order shown. Text: size, font, Focus Reading or
  // Furigana, more settings; Page: spacing, margins, alignment, orientation, writing. Alignment and
  // Focus Reading are for non-CJK books; Writing and Furigana for books that can be read vertically.
  enum class TextControl : uint8_t {
    Size,
    Font,
    LineSpacing,
    Margins,
    Alignment,
    Orientation,
    Writing,
    Furigana,
    FuriganaSize,
    FocusReading,
    MoreSettings
  };
  static constexpr int kMaxTextControls = 11;
  int textControls(TextControl* out) const;
  // The open panel's rows, kept here rather than on the render task's stack.
  ReaderToolbarUi::TextRow panelRows_[kMaxTextControls];
  TextControl panelControls_[kMaxTextControls];
  // A Text or Page change applied live but not yet written to the SD card: written once the
  // panel closes, not on every step.
  bool textSettingsDirty = false;
  // Relayouts requested by the loop task vs. those render() has taken up. The settings document is
  // not written while one is owed or its vertical build runs: both would hold the heap at once.
  std::atomic<uint32_t> relayoutsRequested_{0};
  std::atomic<uint32_t> relayoutsTaken_{0};
  bool canSaveTextSettings() const;
  void saveTextSettingsIfDirty();
  // option >= 0: the tapped option cell (a stepper's 0 = smaller, 1 = larger); otherwise step
  // the value by `step` (a tap on the row's label, or a button on a Text toggle).
  void changeTextControl(TextControl control, int option, int step);
  // Page panel on button boards (Left/Right) and the Size stepper's taps edit this draft and only
  // the panel redraws. It is applied in one re-layout when the toolbar closes (Confirm on a Page
  // row, Back, or leaving).
  struct PageDraft {
    bool active = false;
    uint8_t fontPointSize = 0;
    uint8_t lineSpacing = 0;
    uint8_t screenMargin = 0;
    uint8_t paragraphAlignment = 0;
    uint8_t orientation = 0;
    int8_t vertical = 0;
  };
  PageDraft pageDraft_;
  void stepPageDraft(TextControl control, int step);
  void applyPageDraft();
  void showSizePopup();
  void showFuriganaSizePopup();
  char furiganaSizeLabel_[8] = {};  // the Furigana Size row's value
  void showFontPopup();
  void openTextSettingsFromPanel();
  // The text on the page on screen, empty for an image-only page.
  std::string currentPageText();
  // Dock tools: Contents, Text, Page and More open their panel; Translate runs straight away.
  void openTool(int tool);
  // Closes the overlay and runs an action that leaves the page (a screen, a popup, a dialog).
  void runOverlayLeafAction(EpubReaderMenuActivity::MenuAction action);
  // Persist + re-paginate + re-render under the open panel (live preview).
  void applyTextSettingLive();
  void paintOverlayPopup();
  // Persist the reader text settings, (re)load the selected SD font, and
  // re-paginate the current chapter so changes apply without re-opening the book.
  void applyReaderTextSettings(bool persist = true);
  // More panel rows.
  void buildMoreActions();
  std::string moreRowName(int row) const;
  std::string moreRowValue(int row) const;
  void activateMoreRow(int row);
  void openFootnoteSelect(bool reopenMenuOnCancel);
  void openDictionaryWordSelect();
  // initialX/Y selects the word there; dragX/Y (a lookup handle's press) keeps following the finger.
  void startClipSelection(int initialX = -1, int initialY = -1, int dragX = -1, int dragY = -1);
  // Result of a word-lookup panel: a drag on its word handles opens clip selection there.
  void onLookupPanelResult(const ActivityResult& result);
  int clippingAtPoint(const Page& page, int x, int y) const;
  // True when (x, y) is on or near a word of the page on screen; a margin is not.
  // reach: how far around text still counts, in half lines (1 = the usual half line).
  // unknown: set when the page could not be checked in time (it is still drawing); returns false then.
  bool textAtPoint(int x, int y, int reach = 1, bool* unknown = nullptr);
  // The horizontal page's text lines as the render task drew them, so textAtPoint() can answer on
  // the loop task without the render lock, which the render task holds for the whole e-ink refresh.
  // 64 lines x 8 bytes live in the activity; a page with more falls back to the locked scan.
  struct TapLine {
    int16_t left, top, right, bottom;
  };
  static constexpr uint8_t MAX_TAP_LINES = 64;
  TapLine tapLines_[MAX_TAP_LINES] = {};
  uint8_t tapLineCount_ = 0;
  bool tapLinesValid_ = false;  // under tapLinesMux_; entries are only written while it is false
  int16_t tapSlop_ = 0;
  portMUX_TYPE tapLinesMux_ = portMUX_INITIALIZER_UNLOCKED;
  void recordTapLines(const Page& page, int fontId, int marginTop, int marginLeft);
  // Vertical pages: the same selection over character cells (ClipSelectionActivity, vertical form).
  void startVerticalClipSelection(int initialX, int initialY, int dragX, int dragY);
  int verticalClippingAtPoint(const VerticalPage& vpage, int x, int y) const;
  void drawVerticalClippingHighlights(const VerticalPage& vpage, int orientedMarginTop, int orientedMarginLeft) const;
  void openClippings();
  void applyProgressChange(const ProgressChangeResult& progress);
  unsigned long confirmLongPressThreshold() const;
  // pageOnScreen: the framebuffer still holds the reader page, so the vertical word-lookup panel
  // can draw its cursor straight onto it instead of paying for a page repaint first. False when
  // something else was on screen (the reader menu).
  // lookupAtX/Y: screen point of a long press on a word. -1 opens ordinary word
  // selection; a point selects that word and shows its definition immediately.
  void openDictionaryWordSelect(bool pageOnScreen, int lookupAtX = -1, int lookupAtY = -1,
                                const std::string& lookupText = {});
  // Returns true if sync acted (launched, or surfaced a save error); false if it was a no-op
  // because no KOReader credentials are stored.
  bool launchKOReaderSync(bool withClockAndInsights = false);
  bool startShortcutSync() override;
  void applyOrientation(uint8_t orientation);
  void toggleAutoPageTurn(uint8_t selectedPageTurnOption);
  // True when the reader moved (or, mid-build, when the page was requested).
  bool pageTurn(bool isForwardTurn) override;
  void interruptBackgroundWork() override { imageWarmInputStamp_.fetch_add(1, std::memory_order_relaxed); }
  void loadCachedBookmarks();
  void addBookmark();
  void updateBookmarkFlag();

  // Footnote navigation
  void navigateToHref(const std::string& href, bool savePosition = false);
  void openFootnotesPanel();
  void openWordLookupPanel(bool pageOnScreen, int lookupAtX = -1, int lookupAtY = -1,
                           const std::string& selectionText = "");
  // The next page's opening characters as lookup context (and, when asked, the longer mining
  // tail); returns their paragraph. Callers hold the render lock (getPage() re-faults the slot).
  uint32_t verticalLookupTail(std::string& lookupTail, std::string* miningTail);
  // The next page's opening characters, flattened as initFromPage() flattens a page.
  void horizontalLookupTail(int pageIndex, std::string& lookupTail, std::string& miningTail);
  // Word Lookup's page scan, run while the reader rests on a vertical page and saved to the scan
  // cache, so the first lookup there opens without the multi-second dictionary walk.
  std::unique_ptr<WordSelectionScan> prescan_;
  int prescanSpine_ = -1;
  int prescanPage_ = -1;
  unsigned long prescanStartMs_ = 0;
  void stepLookupPrescan();
  // Builds the index of each dictionary this book looks words up in, a slice at a time while the
  // reader rests on a page, so the first lookup does not wait for it.
  std::unique_ptr<Dictionary::IndexBuilder> dictIndexer_;
  std::vector<std::string> dictIndexFolders_;
  size_t dictIndexNext_ = 0;
  bool dictIndexListed_ = false;
  void stepDictionaryIndexing();
  // The StarDict folders a lookup in this book asks, in order.
  void lookupDictionaryFolders(std::vector<std::string>& out) const;
  // Builds a missing or stale .spx sidecar for the Japanese/Chinese dictionaries while the reader
  // rests on a page; the prescan waits for it, since it is slow without one.
  std::unique_ptr<DictIndex::SpxBuilder> spxBuilder_;
  bool spxChecked_ = false;
  void stepSpxBuild();
  // Footnotes and translation float over the page. Picked from the reader menu, the framebuffer
  // still holds the menu, so they wait for render() to put the page back first: render() sets
  // panelPageReady once the page is drawn, and the next readerLoop() opens the panel.
  enum class PanelAfterRender : uint8_t { None, Footnotes, Translation };
  std::atomic<PanelAfterRender> panelAfterRender{PanelAfterRender::None};
  std::atomic<bool> panelPageReady{false};
  void openPanelAfterRender(PanelAfterRender panel);
  void openTranslationPanel();
  // Opens the translation panel on the given text, releasing the section first (see the .cpp).
  void openTranslationFor(std::string text, StrId title);
  // A selection to translate instead of the page; consumed by openTranslationPanel() once the
  // page has been repainted without the selection UI.
  std::string pendingTranslationText;
  // Repaints the current page, vertical or horizontal (body + status bar), for the word-lookup
  // panel's select view, which owns no page of its own -- a VerticalPage copy would cost ~15KB,
  // the same headroom the scan and the dictionary caches need. Called from the panel's render(),
  // i.e. under the render lock, which is what the section's shared single-page slot requires.
  static bool repaintPageForPanelThunk(void* ctx);
  // Clip selection on a vertical page: the text range [start, end) its handles span, painted by
  // drawVerticalClippingHighlights() under the text exactly like a saved clipping. start >= end
  // clears it.
  static void setLiveSelectionThunk(void* ctx, uint32_t start, uint32_t end);
  uint32_t liveSelectionStart = UINT32_MAX;
  uint32_t liveSelectionEnd = 0;
  bool repaintPageForPanel();
  // A copy of the last text-page body, either direction (PSRAM boards only), so closing a lookup or clip
  // panel puts the page back without laying it out again. Used only while armed: a panel opened
  // from that page, with nothing on it changed since.
  HalMemory::PsramBuffer pageSnapshot_;
  int pageSnapshotSpine_ = -1;
  int pageSnapshotPage_ = -1;
  uint32_t pageSnapshotSignature_ = 0;
  bool pageSnapshotArmed_ = false;
  uint32_t pageSnapshotSignature() const;
  int pageSnapshotIndex() const;
  void savePageSnapshot();
  bool restorePageSnapshot();
  void invalidatePageSnapshot() {
    pageSnapshotSpine_ = -1;
    pageSnapshotArmed_ = false;
  }
  // The page a lookup opened during a vertical build took with it when the build was dropped;
  // the panel repaints from it until it closes. Empty otherwise.
  VerticalPage lookupPage_;
  bool lookupPageHeld_ = false;
  static constexpr uint16_t kSpineProbeFailed = 0xFFFF;  // session marker: cache probe failed, don't retry
  // Page numbering across the logical ToC chapter: spine files without their own ToC entry
  // (inline illustration files etc.) inherit the previous entry's tocIndex, so the "page X/Y"
  // counter runs to the next REAL chapter instead of resetting at every spine-file boundary.
  // Sibling counts come from a cheap header-only cache peek; unbuilt siblings are estimated
  // from byte size. Cached per (spine, live page count, mode); mutable so the const render
  // path can refresh it.
  void updateChapterPageSpan(uint16_t viewportWidth, uint16_t viewportHeight) const;
  // Page-based book progress (pages read / total pages, like Apple Books) instead of the
  // byte-weighted estimate: furigana markup inflates ruby-dense chapters' byte share, so the
  // byte model lags several percent behind the rendered-page position on Japanese books.
  // Real counts come from section-cache headers; unindexed chapters are estimated from their
  // byte share of the already-indexed ones and refine as sections get built.
  // Page within the loaded section, 1-based, with that section's page count. Clamped, because a
  // section whose currentPage is briefly out of range must not reach the UI: a mode switch drops
  // both sections and render() repositions afterwards, and anything drawn in between was showing
  // the raw value.
  struct SectionPageSpan {
    int page;
    int count;
  };
  SectionPageSpan sectionPageSpan() const;
  // Page of the ToC chapter (1-based), its page count, and book progress in percent, as the
  // status bar and the toolbar show them.
  struct ChapterPageInfo {
    int page;
    int count;
    float bookPercent;
  };
  ChapterPageInfo chapterPageInfo() const;
  // The status bar's span when a lookup dropped the vertical build; see lookupPage_.
  SectionPageSpan lookupSpan_{1, 1};
  int pageBasedPercent(int spineIndex, int sectionPage) const;  // sectionPage is 1-based
  // 1-based page in the whole book, 0 while the page model is unavailable. sectionPage is 1-based.
  int bookPageFor(int spineIndex, int sectionPage) const;
  mutable int chapterSpanSpine = -1;
  mutable int chapterSpanLivePages = -1;
  mutable bool chapterSpanVertical = false;
  // Part of the memo key: a span computed while a build held the card skipped the per-spine
  // probes, so it must be recomputed once the build releases it, even if nothing else changed.
  mutable bool chapterSpanBuildActive = false;
  mutable int chapterPagesBefore = 0;
  mutable int chapterPagesTotal = 0;
  // Counted characters per spine file from its cached layout, 0 = not known. Filled only
  // while the status bar shows the character count.
  mutable std::vector<uint32_t> spineCharsReal;
  // Every spine file's character count, kept across sessions and layout settings (chars.bin).
  BookCharCounts storedChars;
  // Set by the loop task when storedChars changed; the next status bar draw recomputes the totals.
  mutable std::atomic<bool> storedCharsChanged{false};
  // Where the idle character count goes on, and the files it could not read this session.
  int charScanNext = 0;
  int charScanErrors = 0;
  bool storedCharsLoadFailed = false;  // no heap for the table this session: not retried
  int charScanUnsaved = 0;
  void stepCharScan();
  // Characters in the files ahead of the one on screen and in all files, for the ToC chapter and
  // for the book. A file with no known count is scaled from its size, which marks it estimated.
  struct CharTotals {
    uint32_t chapterBefore = 0;
    uint32_t chapterTotal = 0;
    uint32_t bookBefore = 0;
    uint32_t bookTotal = 0;
    bool chapterEstimated = false;
    bool bookEstimated = false;
    bool valid = false;
  };
  mutable CharTotals charTotals;
  mutable bool chapterSpanChars = false;  // part of the memo key: the count was wanted
  CharCount statusBarCharCount(uint8_t mode) const;
  mutable float chapterEndProgress = 1.0f;            // book progress (0-1) where the ToC chapter on screen ends
  mutable std::vector<uint16_t> spinePagesReal;       // 0 = not indexed yet
  mutable std::vector<uint16_t> spinePagesEffective;  // real or byte-estimated, never 0
  mutable int bookPagesBefore = 0;
  mutable int bookPagesTotal = 0;
  mutable uint16_t lastViewportWidth = 0;
  mutable uint16_t lastViewportHeight = 0;
  // The font the book is actually laid out and rendered in. Normally the user's selection;
  // when that font can't carry the book's PRIMARY script (built-in or Latin font with a
  // Japanese book, CJK-only font with a Latin book), the loaded companion font substitutes so
  // measurement and the vertical engine's font-adaptive positioning all derive from one font
  // that really contains the glyphs -- per-glyph fallback stays only for rare stragglers.
  int effectiveReaderFontId() const;
  // The horizontal layout spec for THIS book. SETTINGS.readerRenderSpec() knows only the
  // global store; two fields are per-book and have to be applied on top of it -- the
  // substituted font, and the furigana toggle's override. Both are cache-key fields, so a spec
  // built without them silently fails every parameter check and rebuilds the chapter. Build
  // every horizontal spec through here rather than repeating the fixups at each call site.
  ReaderRenderSpec readerSpec(uint16_t viewportWidth, uint16_t viewportHeight) const;
  void syncBookFonts();
  void restoreSavedPosition();
  bool useVerticalText() const;
  // What the Tategaki/Zhipai setting picks for this book when it has no choice of its own.
  bool globalVerticalText() const;
  // True when page turning should be reversed for this book: the toggle is on AND this book
  // actually reads right-to-left (vertical text). A horizontal Latin book is never reversed, even
  // with the toggle left on from a Japanese one.
  bool useReversedPageTurn() const;
  // Space kept clear below the text, in addition to the panel's own bezel.
  //
  // Horizontal follows upstream: the status bar and the reader's margin describe the same strip,
  // so the larger of the two wins. Vertical ADDS them, because tategaki puts ink past its last
  // row by design -- the row's own ink hang, and 。/、 set past the line end (burasage). Measured
  // at 6px on a 29px cell, against a default margin that max() collapses to nothing whenever the
  // status bar is taller (~24px with a clock), which would drop that ink onto the clock.
  uint8_t readerBottomReserve(bool verticalMode) const;

  bool useFurigana() const;
  // The Furigana Size index in effect: the book's override, else the text profile's.
  uint8_t furiganaSize() const;
  bool isJapaneseBook() const;
  bool isChineseBook() const;
  // Japanese or Chinese: contiguous CJK text that uses the scan-based word lookup, the vertical
  // layout engine and a CJK companion font.
  bool isCjkBook() const { return bookScript() != CjkScript::None; }
  // From dc:language. None for every non-CJK tag.
  CjkScript bookScript() const;
  // Recomputed where the language settles (after the open-time sniff, and on an override):
  // bookScript() sits on the render path and must not build the language tag each call.
  void refreshBookScript();
  // Everything that follows from the book's language: its script, the companion font, the
  // dictionary folder and the vertical punctuation mode. Run at open and on an override.
  void applyLanguageState();
  CjkScript bookScript_ = CjkScript::None;
  std::string effectiveLanguage_;
  // What the page is set in: the book's script, or Japanese when vertical text is forced on a
  // book with no CJK tag (the same signal useVerticalText() reads).
  CjkScript fontScript() const;
  bool showVerticalToggle() const;
  bool hideGenericLookup() const;
  void applyVerticalFuriganaOverride(int8_t verticalOverrideIn, int8_t furiganaOverrideIn);
  // The vertical-text setting of the book's script (Tategaki or Zhipai), what a book with no
  // choice of its own follows.
  uint8_t profileVerticalMode() const;
  // Around Text Settings: a vertical text or furigana value changed there applies to this book
  // too, so the book's own choice for that value is dropped.
  void rememberTextProfile();
  void followTextProfileChanges();
  uint8_t verticalModeBefore_ = 0;
  uint8_t furiganaBefore_ = 1;
  uint8_t furiganaSizeBefore_ = 1;
  bool textProfileVisitOpen_ = false;
  // The language the book is read as: the override, else the EPUB tag when it names a CJK
  // language, else what the content sniff found, else the tag as written (possibly empty).
  std::string effectiveLanguage() const;
  // Book Language from Reader Settings: re-tags the book and rebuilds the layout for it.
  void applyLanguageOverride(int8_t choice);
  // Decide a tagless or mis-tagged book's language from its text, once per book.
  void sniffLanguageIfNeeded();
  void loadLanguageChoice();
  void saveLanguageChoice() const;
  // Drop the laid-out sections, keeping the reading position for the rebuild (a layout-affecting
  // per-book setting changed).
  void dropSectionsKeepingPosition();

  bool drawClippingHighlights(const Page& page, int fontId, int orientedMarginTop, int orientedMarginLeft) const;
  // The orientation the current layout was built for. The control center's
  // orientation tile can move SETTINGS.orientation while this reader sits on
  // the activity stack, and Pop restores it without onEnter(), so the drift has
  // to be noticed here rather than assumed away.
  uint8_t appliedOrientation = 0;
  // Coalescing state for orientation changes. The control-centre tile steps one orientation at a
  // time, so portrait->landscape passes through an intermediate, and reflowing per step means a
  // full chapter repagination per step. Wait for the setting to hold still, then reflow once.
  uint8_t pendingOrientation = 0xFF;  // 0xFF = nothing pending
  uint32_t pendingOrientationSinceMs = 0;
  // Comfortably longer than a multi-step gesture, and negligible against the repagination it
  // saves (seconds to tens of seconds on a long chapter).
  static constexpr uint32_t kOrientationSettleMs = 400;

  // Modal shown when a protected book refuses to open (loan expired /
  // date unverified); OK exits, "Sync time" (when offered) verifies the
  // clock over Wi-Fi and reopens the book.
  OptionPopup loadFailurePopup;
  // Protection error captured by loadBook() for handleLoadFailure(); the
  // failed Epub itself does not outlive loadBook().
  std::string loadProtectionError;

  bool loadBook() override;
  bool hasBook() const override { return epub != nullptr; }
  std::string getBookTitle() const override { return epub ? epub->getTitle() : ""; }
  std::string getBookAuthor() const override { return epub ? epub->getAuthor() : ""; }
  std::string getBookThumbBmpPath() const override { return epub ? epub->getThumbBmpPath() : ""; }
  std::string prepareEndOfBookCover(int height) override;
  // The language the book is read as (override, tag or sniff), so stats and sentence mining file
  // a sniffed Chinese book under zh, not under its wrong tag.
  const char* getBookLanguage() const override {
    if (!epub) return nullptr;
    return effectiveLanguage_.empty() ? epub->getLanguage().c_str() : effectiveLanguage_.c_str();
  }
  void onReaderEnter() override;
  void onReaderExit() override;
  void onLeaving() override;
  void readerLoop() override;
  bool isAtEndOfBook() const override;
  void onReturnFromEndOfBook() override;
  bool handleLoadFailure() override;
  bool handleLoadFailureInput() override;
  // Wi-Fi join + SNTP for a loan whose date could not be verified, then a
  // clean re-open of the book.
  void beginLoanTimeSync();
  int getProgressBasisPoints() const override;
  bool hasTextProgress() const override { return textProgress() >= 0.0f; }
  int32_t charsReadInFile(int& file) const override;
  // Character counts feed the status bar's count and its time left (the reading speed).
  static bool wantCharCounts() {
    return SETTINGS.statusBarCharCount != CrossPointSettings::CHAR_COUNT_HIDE ||
           SETTINGS.statusBarTimeLeft != CrossPointSettings::TIME_LEFT_HIDE;
  }
  // Book progress (0-1) at the top of the page on screen, by share of text; -1 while unknown.
  float textProgress() const;

 public:
  explicit EpubReaderActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, std::string bookPath,
                              bool allowFastInitialRefresh)
      : ReaderActivity("EpubReader", renderer, mappedInput, std::move(bookPath), allowFastInitialRefresh) {}
  // Defined out of line: it settles a pending overlay refresh and drops the overlay's page
  // snapshot, so the activity cannot be destroyed with the framebuffer half-painted.
  ~EpubReaderActivity() override;
  void prepareForSleep() override;
  void render(RenderLock&& lock) override;
  // Full CPU speed + fast loop ticks while a section build runs: at the low-power
  // frequency a giant chapter's background rebuild stretches from ~40s to many
  // minutes, so the reader exits before it can finalize and the next open restarts
  // it from page 0. Reverts to normal power behavior the moment the build finishes,
  // and while the build is heap-paused (no work is happening, so spinning at full
  // speed would only burn battery; the paused gate still retries every loop pass).
  // The watermark window below MUST mirror the background-build gate in loop() (the
  // isPartial()/BUILD_WINDOW_AHEAD test): once a first-open build has laid out its
  // look-ahead window it parks (isBuilding() stays true but loop() stops pumping it),
  // so keying only on isBuilding() would spin at full clock indefinitely while idle on
  // a page -- doing no build work and blocking idle light-sleep. Gate on "a build tick
  // will actually run this pass" instead. Read unlocked like the other power heuristics
  // (setPowerSaving/lightSleep): a stale read costs at most one loop pass either way.
  bool skipLoopDelay() override {
    // A vertical chapter build left running by render() advances one slice per loop pass: no delay
    // between passes, or the chapter takes several times as long to finish.
    // A lookup prescan runs in slices too; idle pacing would stretch a 2 s scan to minutes.
    return overlay != Overlay::None || verticalBuildInProgress_.load(std::memory_order_relaxed) || prescan_ ||
           (section && section->isBuilding() && !buildHeapPaused &&
            (section->isPartial() || static_cast<int>(section->pageCount) < section->currentPage + BUILD_WINDOW_AHEAD));
  }
  bool remoteShortcut(bool readerMenu) override;
  ScreenshotInfo getScreenshotInfo() const override;
  CrossPointPosition getCurrentPosition() const;
};
