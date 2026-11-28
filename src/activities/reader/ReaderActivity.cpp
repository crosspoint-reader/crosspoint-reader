#include "ReaderActivity.h"

#include <FontCacheManager.h>
#include <FsHelpers.h>
#include <HalStorage.h>
#include <I18n.h>
#include <MangaPanel.h>
#include <Memory.h>

#include <algorithm>
#include <cstdio>

#include "BookStats.h"
#include "CrossPointSettings.h"
#include "CrossPointState.h"
#include "EpubReaderActivity.h"
#include "MangaReaderActivity.h"
#include "ReaderUtils.h"
#include "RecentBooksStore.h"
#include "SdCardFontSystem.h"
#include "XtcReaderActivity.h"
#include "activities/util/BmpViewerActivity.h"
#include "components/SyncedPositionPrompt.h"
#include "fontIds.h"
#include "util/BookProgress.h"
#include "util/PluginEvents.h"
#include "util/RemoteProgress.h"

ReaderActivity::ReaderActivity(const char* name, GfxRenderer& renderer, MappedInputManager& mappedInput,
                               std::string bookPath, const bool allowFastInitialRefresh)
    : Activity(name, renderer, mappedInput), bookPath(std::move(bookPath)), pagesUntilFullRefresh(0) {
  if (allowFastInitialRefresh) {
    const int refreshFrequency = SETTINGS.getRefreshFrequency();
    pagesUntilFullRefresh = refreshFrequency > 1 ? refreshFrequency : 2;
  }
}

std::unique_ptr<Activity> ReaderActivity::create(GfxRenderer& renderer, MappedInputManager& mappedInput,
                                                 std::string path, bool allowFastInitialRefresh) {
  if (manga::MangaBook::isMangaFolder(path)) {
    return makeUniqueNoThrow<MangaReaderActivity>(renderer, mappedInput, std::move(path));
  }

  if (FsHelpers::hasImageExtension(path)) {
    return makeUniqueNoThrow<BmpViewerActivity>(renderer, mappedInput, std::move(path));
  }

  if (FsHelpers::hasXtcExtension(path)) {
    return makeUniqueNoThrow<XtcReaderActivity>(renderer, mappedInput, std::move(path), allowFastInitialRefresh);
  }

  // EPUB, and TXT/Markdown too: those are converted to HTML and read through the EPUB pipeline.
  return makeUniqueNoThrow<EpubReaderActivity>(renderer, mappedInput, std::move(path), allowFastInitialRefresh);
}

void ReaderActivity::notePageTurn(const bool forward, const bool succeeded) {
  sessionReporter.noteTurn(forward, succeeded);
  paceForwardPending.store(forward && succeeded, std::memory_order_release);
}

// The one place every reader here reports a page reaching the panel -- horizontal and vertical
// EPUB pages, XTC pages, the end-of-book screen -- so the reading session is fed from this point
// rather than from each render path.
void ReaderActivity::markPageRendered() {
  pageRendered.store(true, std::memory_order_release);
  const int progressBp = getProgressBasisPoints();
  sessionReporter.pageRendered(progressBp);
  // A forward page counts toward the reading speed when it was on screen between 2 s and 30 min,
  // the reading session's own bounds: shorter is skimming, longer is the reader away.
  const uint32_t now = millis();
  const bool forwardTurn = paceForwardPending.exchange(false, std::memory_order_acq_rel);
  if (!hasTextProgress()) {
    paceHasAnchor = false;
    return;
  }
  int file = -1;
  const int32_t chars = charsReadInFile(file);
  if (forwardTurn && paceHasAnchor) {
    const uint32_t seconds = (now - paceAnchorMs) / 1000;
    // A turn into the next file has no measurable span: its page counts toward the progress speed
    // only.
    const bool sameFile = file >= 0 && file == paceAnchorFile;
    const int32_t charsDelta =
        sameFile && chars >= 0 && paceAnchorChars >= 0 && chars >= paceAnchorChars ? chars - paceAnchorChars : -1;
    if (seconds >= 2 && seconds <= 1800) readingPace.addPage(seconds, progressBp - paceAnchorBp, charsDelta);
  }
  paceAnchorMs = now;
  paceAnchorBp = progressBp;
  paceAnchorChars = chars;
  paceAnchorFile = file;
  paceHasAnchor = true;
}

void ReaderActivity::onEnter() {
  Activity::onEnter();

  // Heap ledger for field crash reports: free vs largest block distinguishes a
  // leak (free falls) from fragmentation (free stable, largest collapses).
  LOG_INF("MEM", "reader enter: free=%u max_block=%u", (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMaxAllocHeap());

  if (!Storage.exists(bookPath.c_str())) {
    LOG_ERR("READER", "File does not exist: %s", bookPath.c_str());
    finish();
    return;
  }

  // Clear remembered book after opening it
  if (!APP_STATE.openEpubPath.empty()) {
    APP_STATE.openEpubPath.clear();
    APP_STATE.saveToFile();
  }

  if (usesReaderFonts()) {
    RenderLock lock;
    sdFontSystem.ensureLoaded(renderer);
  } else {
    // No book text: the reader font leaves RAM while the book is open, and so does the CJK
    // companion, since releasing resident fonts does not decide what comes back.
    RenderLock lock;
    sdFontSystem.releaseAllResidentFonts(renderer);
    sdFontSystem.setCjkFallbackNeeded(renderer, CjkScript::None);
  }
  if (!loadBook()) {
    restoreReaderFonts();
    if (!handleLoadFailure()) finish();
    return;
  }

  readingSessionStartMs = millis();
  enterPercent = loadOwnBookProgress(bookPath);
  onReaderEnter();
  BookStats::recordOpen(bookPath.c_str());
  requestUpdate();
}

// The book is only remembered once a page has actually reached the panel. Recording it in
// onEnter() meant a book that cannot be rendered was reopened on every wake (upstream #3724).
void ReaderActivity::rememberBookOnceRendered() {
  if (bookRemembered || !pageRendered.load(std::memory_order_acquire)) return;
  bookRemembered = true;
  APP_STATE.openEpubPath = bookPath;
  APP_STATE.saveToFile();
  RECENT_BOOKS.addBook(bookPath, getBookTitle(), getBookAuthor(), getBookThumbBmpPath());
  const pluginevents::Var openVars[] = {{"book", bookPath.c_str()}};
  pluginevents::emit(pluginevents::Event::ReaderOpen, openVars, 1);
}

void ReaderActivity::onExit() {
  Activity::onExit();
  ReaderUtils::flushReadingStats(readingSessionStartMs, true, hasBook() ? bookPath.c_str() : nullptr,
                                 hasBook() ? getBookLanguage() : nullptr);
  // The book's CJK companion policy ends with the book: Home asks again, at the UI size, if a
  // title on screen needs one. Cleared before onReaderExit(), whose font restore would otherwise
  // reload the companion at the reader size only for it to be dropped here.
  {
    RenderLock lock;
    sdFontSystem.setCjkFallbackNeeded(renderer, CjkScript::None);
  }
  // Before onReaderExit(): it releases the book (and may move a finished one), after which
  // neither the session's document id nor the exit percentage can be computed.
  flushReaderSession();
  const ScreenshotInfo exitInfo = hasBook() ? getScreenshotInfo() : ScreenshotInfo{};
  const bool hadBook = hasBook();
  onReaderExit();
  restoreReaderFonts();
  // Read from the saved progress, as on entry, so a book opened without moving compares equal.
  if (hadBook) remoteProgress::readHere(bookPath, enterPercent, loadOwnBookProgress(bookPath));

  // The first page can finish rendering after the last reader loop.
  rememberBookOnceRendered();

  // Keep rebuildable font buffers from pinning the heap between reading sessions.
  if (auto* fontCache = renderer.getFontCacheManager()) {
    fontCache->releaseAllFontMemory();
  }

  LOG_INF("MEM", "reader exit: free=%u max_block=%u", (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMaxAllocHeap());

  // The session was flushed above, so its final progress is durable before a subscriber can act
  // on the exit notification. A book that never opened has no exit to report.
  if (hadBook && pluginevents::anySubscriber(pluginevents::Event::ReaderExit)) {
    char percent[8];
    char endPercent[8];
    snprintf(percent, sizeof(percent), "%d", exitInfo.progressPercent);
    snprintf(endPercent, sizeof(endPercent), "%d", exitInfo.endProgressPercent);
    const pluginevents::Var vars[] = {{"book", bookPath.c_str()}, {"percent", percent}, {"end_percent", endPercent}};
    pluginevents::emit(pluginevents::Event::ReaderExit, vars, 3);
  }

  renderer.setOrientation(GfxRenderer::Orientation::Portrait);
  APP_STATE.readerActivityLoadCount = 0;
  APP_STATE.saveToFile();
  endOfBookOptions.reset();
  endOfBookOptionsReady.store(false, std::memory_order_release);
}

void ReaderActivity::prepareForSleep() { flushReaderSession(); }

// Home and the next reader need the user's font again after a reader that released it.
void ReaderActivity::restoreReaderFonts() {
  if (usesReaderFonts()) return;
  RenderLock lock;
  sdFontSystem.ensureLoaded(renderer);
}

void ReaderActivity::flushReaderSession() {
  sessionReporter.flush(bookPath, sessionDocumentPath());
  const std::string pacePath = paceFilePath();
  if (!pacePath.empty()) readingPace.save(pacePath);
}

void ReaderActivity::loop() {
  if (handleLoadFailureInput()) return;
  if (!hasBook()) {
    finish();
    return;
  }
  // The end-of-book screen is not reading: what came before it is recorded, its own time is not.
  ReaderUtils::flushReadingStats(readingSessionStartMs, isAtEndOfBook(), bookPath.c_str(), getBookLanguage(),
                                 isAtEndOfBook());
  // Here rather than in each format's readerLoop(): every reader routes through this, and the
  // write it defers (APP_STATE + Recent Books) belongs on the loop task, not the render task.
  rememberBookOnceRendered();
  // Once per open, after the first page is up; enterPercent is this reader's own saved progress.
  if (!syncedPositionOffered && pageRendered.load(std::memory_order_acquire) && !isAtEndOfBook()) {
    syncedPositionOffered = true;
    if (SyncedPositionPrompt::offer(*this, renderer, mappedInput, bookPath, syncedPositionPercent(), [this] {
          if (writeSyncedPosition()) activityManager.goToReader(bookPath);  // reopens there
        })) {
      return;
    }
  }
  if (!hyphenationPackOffered && pageRendered.load(std::memory_order_acquire) && !isAtEndOfBook()) {
    hyphenationPackOffered = true;
    if (offerHyphenationPack()) return;
  }
  readerLoop();
}

void ReaderActivity::clearEndOfBookOptionsIfNeeded() {
  if (isAtEndOfBook() || !endOfBookOptionsReady.load(std::memory_order_acquire)) return;
  RenderLock lock{RenderLock::Try{}};
  if (!lock.held()) return;
  endOfBookOptionsReady.store(false, std::memory_order_release);
  endOfBookOptions.reset();
}

bool ReaderActivity::handleBackNavigation() {
  return ReaderUtils::handleBackNavigation(mappedInput, activityManager, bookPath.c_str(),
                                           {this, [](void* ctx) { static_cast<ReaderActivity*>(ctx)->onGoHome(); }});
}

bool ReaderActivity::endOfBookMenuActive() const {
  return isAtEndOfBook() && endOfBookOptionsReady.load(std::memory_order_acquire) && endOfBookOptions->menuActive();
}

bool ReaderActivity::handleEndOfBookMenu(const bool suppressConfirmRelease) {
  if (!endOfBookMenuActive() || suppressConfirmRelease) return false;

  std::string openPath;
  switch (endOfBookOptions->handleMenuInput(mappedInput, &openPath)) {
    case EndOfBookOptions::Action::OpenBook:
      activityManager.goToReader(openPath);
      return true;
    case EndOfBookOptions::Action::GoHome:
      onGoHome();
      return true;
    case EndOfBookOptions::Action::LastPage:
      onReturnFromEndOfBook();
      requestUpdate();
      return true;
    case EndOfBookOptions::Action::Redraw:
      requestUpdate();
      return true;
    case EndOfBookOptions::Action::None:
      return false;
  }
  return false;
}

bool ReaderActivity::handleEndOfBookPageTurn(const bool prevTriggered, const bool nextTriggered) {
  if (!isAtEndOfBook()) return false;
  if (endOfBookMenuActive()) return true;
  if (nextTriggered) {
    onGoHome();
  } else if (prevTriggered) {
    onReturnFromEndOfBook();
    requestUpdate();
  }
  return true;
}

bool ReaderActivity::renderEndOfBook(const char* logTag) {
  if (!isAtEndOfBook()) return false;
  if (!endOfBookOptions) {
    endOfBookOptions = makeUniqueNoThrow<EndOfBookOptions>(renderer);
    if (!endOfBookOptions) LOG_ERR(logTag, "OOM: EndOfBookOptions");
  }
  // A selection move repaints the button row on the frame already in the buffer.
  if (endOfBookOptions && endOfBookOptions->repaintSelection(renderer)) {
    renderer.displayBuffer();
    return true;
  }
  renderer.clearScreen();
  if (endOfBookOptions) {
    // Only the first render loads: the cover check reads the SD card, and every redraw comes here.
    if (!endOfBookOptions->menuActive()) {
      // The stamp counts the read up to this screen, so its last minutes go in first.
      ReaderUtils::flushReadingStats(readingSessionStartMs, true, bookPath.c_str(), getBookLanguage(), true);
      endOfBookOptions->loadOnce(bookPath, getBookTitle(), getBookLanguage(),
                                 prepareEndOfBookCover(EndOfBookOptions::COVER_HEIGHT));
    }
    // Release-publish AFTER loadOnce() so the main task's acquire load can't
    // observe an object whose names/selector are still being populated.
    endOfBookOptionsReady.store(true, std::memory_order_release);
    endOfBookOptions->render(renderer, mappedInput);
  } else {
    // No memory for the suggestions: still say where the reader is.
    renderer.drawCenteredText(UI_12_FONT_ID, renderer.getScreenHeight() * 3 / 8, tr(STR_END_OF_BOOK), true,
                              EpdFontFamily::BOLD);
  }
  renderer.displayBuffer();
  // Credits the last page's dwell and brings the session's progress to the end of the book.
  markPageRendered();
  return true;
}

bool ReaderActivity::handleForcedRefresh() {
  {
    RenderLock lock(*this);
    pagesUntilFullRefresh = 1;
    forcedRefreshPending = true;
  }
  requestUpdate();
  return true;
}
