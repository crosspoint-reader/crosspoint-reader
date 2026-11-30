#include "EpubReaderActivity.h"

#include <BlePageTurner.h>
#include <DictIndex.h>
#include <Epub/Kinsoku.h>
#include <Epub/Page.h>
#include <Epub/PageTextExtractor.h>
#include <Epub/VerticalSection.h>
#include <Epub/blocks/ImageBlock.h>
#include <Epub/blocks/TextBlock.h>
#include <Epub/blocks/VerticalTextBlock.h>
#include <Epub/converters/BmpToFramebufferConverter.h>
#include <FontCacheManager.h>
#include <FontDecompressor.h>
#include <FsHelpers.h>
#include <GfxRenderer.h>
#include <HalClock.h>
#include <HalDisplay.h>
#include <HalFrontlight.h>
#include <HalGPIO.h>
#include <HalMemory.h>
#include <HalPowerManager.h>
#include <HalStorage.h>
#include <I18n.h>
#include <Logging.h>
#include <Memory.h>
#include <ResidentFiles.h>
#include <Serialization.h>
#include <TrustedTime.h>
#include <Utf8.h>
#include <WiFi.h>
#include <esp_system.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <algorithm>
#include <array>
#include <ctime>
#include <functional>
#include <iterator>
#include <limits>
#include <numeric>
#include <optional>

#include "../../BookFonts.h"
#include "../../util/BookmarkFile.h"
#include "BookmarkEntry.h"
#include "ChapterBuildGate.h"
#include "ChapterListActivity.h"
#include "ClipSelectionActivity.h"
#include "ClippingStore.h"
#include "CrossPointSettings.h"
#include "CrossPointState.h"
#include "DictionaryWordSelectActivity.h"
#include "EpubReaderBookmarksActivity.h"
#include "EpubReaderClippingListActivity.h"
#include "EpubReaderFootnotesActivity.h"
#include "EpubReaderPercentSelectionActivity.h"
#include "EpubReaderTranslationActivity.h"
#include "EpubReaderUtils.h"
#include "EpubReaderWordLookupActivity.h"
#include "KOReaderCredentialStore.h"
#include "KOReaderSyncActivity.h"
#include "MappedInputManager.h"
#include "ProgressMapper.h"
#include "QrDisplayActivity.h"
#include "ReaderActivity.h"
#include "ReaderFontSizes.h"
#include "ReaderLineSpacing.h"
#include "ReaderToolbarUi.h"
#include "ReaderUtils.h"
#include "ReadingStatsStore.h"
#include "RecentBooksStore.h"
#include "SdCardFont.h"
#include "SdCardFontSystem.h"
#include "SilentRestart.h"
#include "VerticalClipCells.h"
#include "activities/network/WifiSelectionActivity.h"
#include "activities/settings/HyphenationPackDownloadActivity.h"
#include "activities/settings/ReaderSettingsActivity.h"
#include "activities/settings/TextSettingsActivity.h"
#include "activities/util/ConfirmationActivity.h"
#include "clippings/ClippingText.h"
#include "clippings/ClippingWordFont.h"
#include "clippings/ClippingsManager.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "sync/SyncEngine.h"
#include "util/BookInsights.h"
#include "util/BookProgress.h"
#include "util/BookmarkUtil.h"
#include "util/DictionaryRegistry.h"
#include "util/GeminiConfig.h"
#include "util/HyphenationPacks.h"
#include "util/PluginEvents.h"
#include "util/RemoteProgress.h"
#include "util/ScreenshotUtil.h"
#include "util/SyncedPosition.h"
#include "util/TextProfiles.h"

namespace {
using ProgressFile::readSavedSpot;
using ProgressFile::SavedSpot;

// Whether `remote` lies past the saved spot. Chapter, then the text offset, then the share of the chapter's
// pages; percentages of the whole book are not compared, since one is weighted by bytes and the other by
// pages. When the chapter matches and neither can be compared, it is not taken as ahead: Smart never moves
// back on a guess.
bool aheadOf(const CrossPointPosition& remote, const SavedSpot& saved) {
  if (remote.spineIndex != saved.spine) return remote.spineIndex > saved.spine;
  if (remote.hasVisibleTextOffset && saved.hasOffset) return remote.visibleTextOffset > saved.offset;
  if (remote.totalPages > 1 && saved.pageCount > 0) {
    return static_cast<uint32_t>(remote.pageNumber) * saved.pageCount >
           static_cast<uint32_t>(saved.page) * static_cast<uint32_t>(remote.totalPages);
  }
  return false;
}

// The toolbar's page snapshot is a convenience (closing the toolbar redraws without re-rendering);
// it is skipped rather than taken when it would leave the next render short.
constexpr size_t OVERLAY_SNAPSHOT_HEADROOM = 16 * 1024;
}  // namespace

namespace {
// How far into the next page the word-lookup panel is handed text, so a sentence cut by the page
// turn can be finished when the word is saved for sentence mining (about one long sentence).
constexpr int kMiningTailChars = 120;
// The X4 Pro and X4 Classic carry the X4's panel but sit outside isXteinkDevice()
// (that helper also gates power management). Overlay refresh choices are per-panel:
// this family runs the grayscale anti-aliasing pass, so chrome painted over a
// fresh page needs the HALF ghost-cleanup and closing re-renders the page.
bool xteinkClassPanel() {
  return gpio.isXteinkDevice() || BoardConfig::isX4Pro() || BoardConfig::isX4Classic() || BoardConfig::isEegoA4();
}

// pagesPerRefresh now comes from SETTINGS.getRefreshFrequency()
// pages per minute, first item is 1 to prevent division by zero if accessed
constexpr int PAGE_TURN_RATES[] = {1, 1, 3, 6, 12};
// Below this largest-contiguous-block, the render path first reclaims font memory (see
// render()). Chosen above the word-lookup self-heal floor (28K) so the reader hands off a
// coalesced heap BEFORE the dictionary activity opens on top of it.
constexpr uint32_t RESUME_HEAP_FLOOR = 40 * 1024;
// Largest-block floor below which the per-page bulk glyph prewarm gives up (see
// prewarmVerticalPageGlyphs). Also the point at which reclaiming font memory becomes worth its
// rebuild cost: below this, every page falls back to 40-70 individual on-demand SD glyph loads.
constexpr uint32_t PREWARM_MIN_ALLOC_READ = 12 * 1024;
constexpr float bookmarkProgressEpsilon = 0.0001f;
// Bump when ReaderPrefs gains/changes fields; stale files fall back to globals.
// v2: reader font size is a point size, not a size-enum slot (upstream 1.5.0). A v1 file's
// enum value would read as an absurdly small point size, so old per-book prefs are dropped.
constexpr uint8_t READER_PREFS_VERSION = 2;
constexpr char READER_PREFS_FILE[] = "/readerprefs.bin";

// Largest-contiguous-block floor for the background image warm. The warm needs the same
// working set the page-turn decode it replaces would need (JPEG decoder ~20KB contiguous +
// pixel-cache band <= 24KB); below this the decode would fail either way, so don't try --
// the page-turn path keeps its existing on-demand behavior.
constexpr uint32_t IMAGE_WARM_MIN_ALLOC = 30 * 1024;
// Floor when the decoder itself can sit in the lent framebuffer: what remains on the heap is the
// PNG row buffer, the gray line buffer and the cache stream.
constexpr uint32_t IMAGE_WARM_LOAN_MIN_ALLOC = 12 * 1024;
// The page's framebuffer bytes, parked here while a decode borrows the framebuffer.
constexpr char FRAMEBUFFER_STASH_PATH[] = "/.crosspoint/fbstash.bin";

// A page index kept inside a chapter of pageCount pages (0 for an empty chapter).
int clampPage(const int page, const int pageCount) {
  if (pageCount <= 0 || page < 0) return 0;
  return page >= pageCount ? pageCount - 1 : page;
}

// The page a saved position lands on after a (re)pagination, horizontal or vertical. offsetPage is
// the page the saved content offset resolves to, if any: it follows the text across re-pagination,
// though an image-only page shares its offset with neighbouring text and may resolve beside it.
// Failing that, the saved page scaled by how the chapter's page count changed -- a guess that lands
// up to a page away and drifts a little further on every switch. Clamped to the chapter.
int repaginatedPage(const int savedPage, const int pageCount, const std::optional<int> offsetPage,
                    const int savedPageCount) {
  if (offsetPage.has_value()) return clampPage(*offsetPage, pageCount);
  int page = savedPage;
  if (savedPageCount > 0 && pageCount != savedPageCount) {
    page = static_cast<int>(static_cast<float>(savedPage) / static_cast<float>(savedPageCount) *
                            static_cast<float>(pageCount));
  }
  return clampPage(page, pageCount);
}

// The page a percent jump within a chapter (0..1 of it) lands on.
int pageForSpineProgress(const float progress, const int pageCount) {
  return clampPage(static_cast<int>(progress * static_cast<float>(pageCount)), pageCount);
}

constexpr int CLIP_SELECTION_PAGE_WINDOW = 3;

Rect clippingWordRect(const GfxRenderer& renderer, const int fontId, const PageLine& line, const uint16_t i,
                      const int top, const int left, const int wordWidth) {
  const auto& block = line.getBlock();
  const char* text = block->wordText(i);
  const auto style = static_cast<EpdFontFamily::Style>(block->wordStyle(i) & ~EpdFontFamily::UNDERLINE);
  const int skipX = clippingText::hasEmSpacePrefix(text)
                        ? clippingWordWidth(renderer, clippingWordFont(*block, i, fontId), "\xe2\x80\x83", style)
                        : 0;
  int width = wordWidth - skipX;
  if (i + 1 < block->wordCount() && block->wordXpos(i + 1) > block->wordXpos(i)) {
    width = std::min(width, static_cast<int>(block->wordXpos(i + 1) - block->wordXpos(i) - skipX));
  }
  return Rect{left + line.xPos + block->wordXpos(i) + skipX,
              top + line.yPos +
                  block->getRubyShift(renderer.getFontAscenderSize(fontId), ruby::horizontalScale(renderer, fontId)),
              width, renderer.getLineHeight(fontId)};
}

int clampPercent(int percent) {
  if (percent < 0) {
    return 0;
  }
  if (percent > 100) {
    return 100;
  }
  return percent;
}

// SD card folder finished books are moved into. Single source of truth for the path.
// constexpr ⇒ lives in flash .rodata, no DRAM cost.
constexpr char READ_FOLDER[] = "/read";

// True if path is inside READ_FOLDER (starts with "<READ_FOLDER>/"). Non-allocating so
// it is cheap to call from loop(), and avoids reintroducing a separate "/Read/" literal.
bool isInReadFolder(const std::string& path) {
  constexpr size_t n = sizeof(READ_FOLDER) - 1;  // length of "/Read" (excludes NUL)
  return path.size() > n && path.compare(0, n, READ_FOLDER) == 0 && path[n] == '/';
}

struct ProgressRange {
  float start;
  float end;
};

ProgressRange getPageProgressRange(const std::shared_ptr<Epub>& epub, const int spineIndex, const int page,
                                   const int pageCount) {
  if (pageCount <= 1) {
    return {epub->calculateProgress(spineIndex, 0.0f), epub->calculateProgress(spineIndex, 1.0f)};
  }

  const float step = 1.0f / static_cast<float>(pageCount - 1);
  const float anchor = std::clamp(static_cast<float>(page) * step, 0.0f, 1.0f);
  const float start = std::max(0.0f, anchor - (step * 0.5f));
  const float end = std::min(1.0f, anchor + (step * 0.5f));
  return {epub->calculateProgress(spineIndex, start), epub->calculateProgress(spineIndex, end)};
}

bool bookmarkMatchesProgress(const BookmarkEntry& bookmark, const int spineIndex, const int page, const int pageCount,
                             const ProgressRange& pageRange) {
  if (bookmark.computedSpineIndex == spineIndex && bookmark.computedChapterPageCount == pageCount &&
      bookmark.computedChapterProgress == page) {
    return true;
  }

  const float bookmarkProgress = std::clamp(bookmark.percentage, 0.0f, 1.0f);
  return bookmarkProgress + bookmarkProgressEpsilon >= pageRange.start &&
         bookmarkProgress - bookmarkProgressEpsilon <= pageRange.end;
}

// Pick a non-colliding destination path inside /Read/ for a finished book.
// Mirrors the suffixing scheme used elsewhere: "name.epub" -> "name (2).epub", etc.
std::string buildReadFolderDestination(const std::string& srcPath) {
  const size_t lastSlash = srcPath.rfind('/');
  const std::string filename = (lastSlash != std::string::npos) ? srcPath.substr(lastSlash + 1) : srcPath;

  Storage.mkdir(READ_FOLDER);
  std::string dstPath = std::string(READ_FOLDER) + "/" + filename;
  if (!Storage.exists(dstPath.c_str())) {
    return dstPath;
  }

  const size_t dotPos = filename.rfind('.');
  const std::string base = (dotPos != std::string::npos) ? filename.substr(0, dotPos) : filename;
  const std::string ext = (dotPos != std::string::npos) ? filename.substr(dotPos) : "";
  int suffix = 2;
  do {
    dstPath = std::string(READ_FOLDER) + "/" + base + " (" + std::to_string(suffix) + ")" + ext;
    suffix++;
  } while (Storage.exists(dstPath.c_str()) && suffix < 100);
  return dstPath;
}

// Relocate a finished book and its cache dir into /read/, keep it in recents by
// repointing its entry to the new path, and repoint the resume pointer too.
// On rename failure: LOG_ERR and leave everything in place (no UI alert subsystem here).
void moveFinishedBookToReadFolder(const std::string& srcPath, const std::string& dstPath,
                                  const std::string& oldCachePath) {
  LOG_INF("ERS", "Moving finished epub: %s -> %s", srcPath.c_str(), dstPath.c_str());
  if (!ClippingStore::moveBook(srcPath, dstPath)) {
    LOG_ERR("ERS", "Failed to move finished book and clippings to '/Read' folder");
    return;
  }

  // Sidecars travel with the book: a protected book separated from its key no
  // longer opens, and sync reads the plugin metadata next to the book. A failed
  // move rolls everything back.
  static constexpr const char* SIDECARS[] = {".key", ".rights", ".meta.json"};
  for (size_t i = 0; i < std::size(SIDECARS); i++) {
    const std::string from = srcPath + SIDECARS[i];
    if (!Storage.exists(from.c_str())) continue;
    const std::string to = dstPath + SIDECARS[i];
    if (Storage.rename(from.c_str(), to.c_str())) continue;
    LOG_ERR("ERS", "Failed to move sidecar %s -> %s", from.c_str(), to.c_str());
    for (size_t j = 0; j < i; j++) {
      Storage.rename((dstPath + SIDECARS[j]).c_str(), (srcPath + SIDECARS[j]).c_str());
    }
    if (!Storage.rename(dstPath.c_str(), srcPath.c_str())) {
      LOG_ERR("ERS", "Failed to restore epub after sidecar move failure: %s -> %s", dstPath.c_str(), srcPath.c_str());
    }
    return;
  }

  // Cache dir is keyed by hash of the epub path (see Epub ctor), so it must be re-keyed.
  const std::string newCachePath = bookCachePath(dstPath);
  bool cacheMoved = false;
  if (!oldCachePath.empty() && Storage.exists(oldCachePath.c_str())) {
    cacheMoved = Storage.rename(oldCachePath.c_str(), newCachePath.c_str());
    if (!cacheMoved) {
      LOG_ERR("ERS", "Failed to rename cache dir %s -> %s (non-fatal)", oldCachePath.c_str(), newCachePath.c_str());
    }
  }

  // Bookmarks are stored under the book's path. Like the cache, a failed move
  // is not fatal: the book is already in place.
  const std::string oldBookmarkPath = BookmarkUtil::getBookmarkPath(srcPath);
  const std::string newBookmarkPath = BookmarkUtil::getBookmarkPath(dstPath);
  if (Storage.exists(oldBookmarkPath.c_str()) &&
      (Storage.exists(newBookmarkPath.c_str()) || !Storage.rename(oldBookmarkPath.c_str(), newBookmarkPath.c_str()))) {
    LOG_ERR("ERS", "Failed to move bookmarks %s -> %s (non-fatal)", oldBookmarkPath.c_str(), newBookmarkPath.c_str());
  }

  RECENT_BOOKS.updatePath(srcPath, dstPath, oldCachePath, cacheMoved ? newCachePath : oldCachePath);
  // Insights are filed under the book path as well.
  bookinsights::followMove(srcPath, dstPath);
  syncEngine::sleepBookMoved(srcPath, dstPath);
  if (APP_STATE.openEpubPath == srcPath) {
    APP_STATE.openEpubPath = dstPath;
    APP_STATE.saveToFile();
  }
}

// A button contact is closed right now (HalGPIO::rawInputActive()). Input it cannot read stops the
// build once the loop has debounced it.
bool buttonContactClosed() { return gpio.rawInputActive(); }
// A held button or finger: background work yields to it.
bool inputHeld() {
  float x = 0.0f;
  float y = 0.0f;
  return gpio.rawInputActive() || (gpio.hasTouch() && gpio.isTouchHeldAt(x, y));
}

// Set by onLeaving() when the reader is about to be replaced; one reader exists at a time.
std::atomic<bool> readerLeaving{false};
bool leavingReader() { return readerLeaving.load(std::memory_order_relaxed); }

}  // namespace

EpubReaderActivity::~EpubReaderActivity() {
  ImageBlock::setExtractor(nullptr, nullptr);
  // ActivityManager destroys activities with its RenderLock already held;
  // taking another here self-deadlocks (renderingMutex is non-recursive).
  settleOverlayRefresh();
  discardOverlayPage();               // free the overlay's page snapshot if one is held
  renderer.setRubyScale(ruby::HALF);  // other screens draw ruby at the default size
  // A radio still stopped for this book's build may start again in the next one.
  if (radioReleasedForBuild.load()) bleturner::afterPaint();
}

EpubReaderActivity::ReaderPrefs EpubReaderActivity::capturePrefsFromSettings() {
  ReaderPrefs p;
  p.fontFamily = SETTINGS.fontFamily;
  strncpy(p.sdFontFamilyName, SETTINGS.sdFontFamilyName, sizeof(p.sdFontFamilyName) - 1);
  p.sdFontFamilyName[sizeof(p.sdFontFamilyName) - 1] = '\0';
  p.fontPointSize = SETTINGS.fontPointSize;
  p.lineSpacing = SETTINGS.lineSpacing;
  p.screenMargin = SETTINGS.screenMargin;
  p.bookCssMargins = SETTINGS.bookCssMargins;
  p.paragraphAlignment = SETTINGS.paragraphAlignment;
  p.embeddedStyle = SETTINGS.embeddedStyle;
  p.hyphenationEnabled = SETTINGS.hyphenationEnabled;
  p.focusReadingEnabled = SETTINGS.focusReadingEnabled;
  p.imageRendering = SETTINGS.imageRendering;
  p.orientation = SETTINGS.orientation;
  return p;
}

// The language is known only now, after the per-book prefs went in: a book in another script
// switches to its profile, keeping what the book pinned for itself (font, size, line spacing).
void EpubReaderActivity::applyBookTextProfile() {
  latinTextProfile_ = SETTINGS.liveTextProfile();
  latinTextProfile_.fontPointSize = globalPrefsSnapshot.fontPointSize;
  latinTextProfile_.lineSpacing = globalPrefsSnapshot.lineSpacing;
  latinTextProfile_.fontFamily = globalPrefsSnapshot.fontFamily;
  memcpy(latinTextProfile_.sdFontFamilyName, globalPrefsSnapshot.sdFontFamilyName,
         sizeof(latinTextProfile_.sdFontFamilyName));
  bookTextProfile_ = textprofile::forBook(bookScript(), effectiveLanguage());
  if (bookTextProfile_ != CrossPointSettings::TextProfileId::Latin) {
    CrossPointSettings::TextProfile profile = SETTINGS.textProfile(bookTextProfile_);
    if (bookPrefsApplied_) {
      const auto pinned = SETTINGS.liveTextProfile();
      profile.fontPointSize = pinned.fontPointSize;
      profile.lineSpacing = pinned.lineSpacing;
      profile.fontFamily = pinned.fontFamily;
      memcpy(profile.sdFontFamilyName, pinned.sdFontFamilyName, sizeof(profile.sdFontFamilyName));
    }
    SETTINGS.holdLatinTextProfile(latinTextProfile_);
    SETTINGS.setLiveTextProfile(profile);
    sdFontSystem.ensureLoaded(renderer);
    LOG_DBG("ERS", "Text profile %d", static_cast<int>(bookTextProfile_));
  }
  openTextProfile_ = SETTINGS.liveTextProfile();
}

// Whatever the reader changed while the book was open becomes its profile's value; values the
// book merely pinned for itself do not. The font stays the book's own: a profile's font is set in
// Settings.
void EpubReaderActivity::storeBookTextProfile() {
  const auto now = SETTINGS.liveTextProfile();
  const bool latin = bookTextProfile_ == CrossPointSettings::TextProfileId::Latin;
  CrossPointSettings::TextProfile profile = latin ? latinTextProfile_ : SETTINGS.textProfile(bookTextProfile_);
  if (now.fontPointSize != openTextProfile_.fontPointSize) profile.fontPointSize = now.fontPointSize;
  if (now.lineSpacing != openTextProfile_.lineSpacing) profile.lineSpacing = now.lineSpacing;
  if (now.characterSpacing != openTextProfile_.characterSpacing) profile.characterSpacing = now.characterSpacing;
  if (now.wordSpacing != openTextProfile_.wordSpacing) profile.wordSpacing = now.wordSpacing;
  if (now.lookupWordMarks != openTextProfile_.lookupWordMarks) profile.lookupWordMarks = now.lookupWordMarks;
  if (now.furigana != openTextProfile_.furigana) profile.furigana = now.furigana;
  if (now.furiganaSize != openTextProfile_.furiganaSize) profile.furiganaSize = now.furiganaSize;
  if (latin) {
    latinTextProfile_ = profile;
  } else {
    SETTINGS.setTextProfile(bookTextProfile_, profile);
  }
}

// Runs once per open book: on exit, or earlier when KOReader Sync frees the book first.
void EpubReaderActivity::restoreGlobalReaderSettings() {
  // Per-book reader prefs: pin the current reading settings to this book, then
  // restore the global defaults. Settings edited while reading (via the pushed
  // settings screen or the orientation shortcut) saved themselves into the
  // global file mid-session; re-saving after the restore keeps the global page
  // as the untouched default for books without their own prefs.
  //
  // Deliberately AFTER the section resets: restoring can swap the SD font, and
  // SdCardFontSystem's loadFamily fails (and clears the selection) under a
  // tight heap. With the chapter freed first, the load gets the coalesced heap
  // instead of running at the worst moment with the whole book still resident.
  if (!epub) return;
  const ReaderPrefs current = capturePrefsFromSettings();
  ReaderPrefs existing;
  if (!loadBookPrefs(existing) || !(existing == current)) {
    saveBookPrefs(current);
  }
  storeBookTextProfile();
  if (!(current == globalPrefsSnapshot) || bookTextProfile_ != CrossPointSettings::TextProfileId::Latin) {
    applyPrefsToSettings(globalPrefsSnapshot);
    SETTINGS.releaseLatinTextProfile();  // returns the held copy of latinTextProfile_
    SETTINGS.setLiveTextProfile(latinTextProfile_);
    SETTINGS.saveToFile();
    // Re-sync the loaded SD font to the restored globals so the next
    // consumer (home UI thumbnails, TXT/XTC readers) sees a consistent state.
    sdFontSystem.ensureLoaded(renderer);
  }
}

void EpubReaderActivity::applyPrefsToSettings(const ReaderPrefs& prefs) {
  SETTINGS.fontFamily = prefs.fontFamily;
  strncpy(SETTINGS.sdFontFamilyName, prefs.sdFontFamilyName, sizeof(SETTINGS.sdFontFamilyName) - 1);
  SETTINGS.sdFontFamilyName[sizeof(SETTINGS.sdFontFamilyName) - 1] = '\0';
  SETTINGS.fontPointSize = prefs.fontPointSize;
  SETTINGS.lineSpacing = prefs.lineSpacing;
  SETTINGS.screenMargin = prefs.screenMargin;
  SETTINGS.bookCssMargins = prefs.bookCssMargins;
  SETTINGS.paragraphAlignment = prefs.paragraphAlignment;
  SETTINGS.embeddedStyle = prefs.embeddedStyle;
  SETTINGS.hyphenationEnabled = prefs.hyphenationEnabled;
  SETTINGS.focusReadingEnabled = prefs.focusReadingEnabled;
  SETTINGS.imageRendering = prefs.imageRendering;
  SETTINGS.orientation = prefs.orientation;
}

bool EpubReaderActivity::loadBookPrefs(ReaderPrefs& out) const {
  if (!epub) return false;
  const std::string path = epub->getCachePath() + READER_PREFS_FILE;
  if (!Storage.exists(path.c_str())) return false;
  HalFile f;
  if (!Storage.openFileForRead("ERS", path, f)) return false;
  uint8_t version = 0;
  serialization::readPod(f, version);
  if (version != READER_PREFS_VERSION) return false;
  ReaderPrefs p;
  if (f.read(reinterpret_cast<uint8_t*>(&p), sizeof(p)) != sizeof(p)) return false;
  out = p;
  return true;
}

void EpubReaderActivity::saveBookPrefs(const ReaderPrefs& prefs) const {
  if (!epub) return;
  const std::string path = epub->getCachePath() + READER_PREFS_FILE;
  HalFile f;
  if (!Storage.openFileForWrite("ERS", path, f)) return;
  serialization::writePod(f, READER_PREFS_VERSION);
  f.write(reinterpret_cast<const uint8_t*>(&prefs), sizeof(prefs));
}

bool EpubReaderActivity::loadBook() {
  readerLeaving.store(false, std::memory_order_relaxed);
  if (ESP.getMaxAllocHeap() < 64 * 1024) {
    // Unload the fonts themselves, not just their caches: the fonts the previous screen used (the
    // cover grid's CJK titles pull in the Japanese companion) keep small tables mid-heap that a
    // cache release leaves standing, and the book's own allocations then scatter around them --
    // the chapter build started on a 21 KB block. Unloaded here, the book loads into one region
    // and onReaderEnter()'s ensureLoaded() puts the fonts back right after it.
    LOG_INF("READER", "Low heap before book load (maxAlloc=%u); releasing resident fonts", ESP.getMaxAllocHeap());
    sdFontSystem.releaseAllResidentFonts(renderer);
  }

  epub = makeUniqueNoThrow<Epub>(bookPath, "/.crosspoint");
  vocabularyMetadataBook = nullptr;
  if (!epub) {
    LOG_ERR("READER", "Failed to allocate EPUB object");
    return false;
  }

  const bool uncached = !Storage.exists((epub->getCachePath() + "/book.bin").c_str());
  // The CSS rebuild extracts each stylesheet through a 32 KB inflate window; lend it the
  // framebuffer as for a first index, so it never needs that block from a fragmented heap.
  const bool cssUncached = SETTINGS.embeddedStyle != 0 && !epub->hasCssCache();
  if (uncached || cssUncached) {
    disableFastInitialRefresh();
    GUI.drawPopup(renderer, tr(STR_INDEXING));
  }

  bool loaded;
  {
    // Always lent, not only for a first index: a protected book reads its encryption manifest and
    // sets up decryption on every open, each through a 32KB inflate window, and after a long
    // session the heap rarely has a free block that size. Nothing is drawn until the page renders.
    GfxRenderer::FrameBufferLoan loan(renderer);
    loaded = epub->load(true, SETTINGS.embeddedStyle == 0);
  }
  if (loaded) return true;

  {
    // Surfaced by handleLoadFailure() as a dialog; the Epub is released below, so the reason is
    // carried out in a member.
    loadProtectionError = epub->getProtectionError();
    LOG_ERR("ERS", "Failed to load EPUB%s%s", loadProtectionError.empty() ? "" : ": ", loadProtectionError.c_str());
  }
  epub.reset();
  return false;
}

void EpubReaderActivity::onReaderEnter() {
  // Some entry screens open on Confirm press, others on release. Swallow only
  // a release that is still pending; otherwise the first real reader click vanished.
  ignoreNextConfirmRelease = mappedInput.isPressed(MappedInputManager::Button::Confirm);
  ImageBlock::clearRenderFailures();
  // Lazy image extraction: section builds only header-probe images, so the first
  // render of an image page pulls the file out of the EPUB through this hook.
  ImageBlock::setExtractor(epub.get(), [](void* ctx, const char* src, const char* dest) {
    return static_cast<Epub*>(ctx)->extractItemToFile(src, dest);
  });

  epub->setupCacheDir();
  readingPace.load(paceFilePath());

  // Per-book reader prefs: snapshot the global defaults, then pin this book's
  // saved settings if it has been opened before. Must run before orientation
  // and any font use so layout math and the SD font selection match the book.
  globalPrefsSnapshot = capturePrefsFromSettings();
  {
    ReaderPrefs bookPrefs;
    bookPrefsApplied_ = loadBookPrefs(bookPrefs);
    if (bookPrefsApplied_ && !(bookPrefs == globalPrefsSnapshot)) {
      LOG_DBG("ERS", "Applying per-book reader prefs");
      applyPrefsToSettings(bookPrefs);
    }
  }
  // Always re-sync the SD font system, even when the book's prefs match the
  // globals: SETTINGS naming a family does not guarantee the manager has it
  // loaded (a failed load elsewhere clears the manager but the name can
  // reappear via prefs/restore) -- skipping this rendered the built-in font
  // despite the settings page showing the SD family. Cheap no-op when the
  // wanted family and size are already loaded.
  sdFontSystem.ensureLoaded(renderer);

  // Configure screen orientation based on settings
  // NOTE: This affects layout math and must be applied before any render calls.
  ReaderUtils::applyOrientation(renderer, SETTINGS.orientation);
  appliedOrientation = SETTINGS.orientation;

  // Smart sync moves to another device's position without asking, before the saved one is read.
  if (KOREADER_STORE.getSyncBehavior() == KOReaderSyncBehavior::SMART) writeSyncedPosition();

  bool progressLoaded = false;
  HalFile f;
  if (ProgressFile::openForRead("ERS", epub->getCachePath(), f)) {
    // Fork layout: [0-5] spine/page/count, [6] vertical, [7] furigana, [8] percent,
    // [9-12] optional visible-text offset (upstream #2805, appended after the fork bytes).
    // A file stock CrossPoint wrote has the offset at [6-9] instead (see ProgressFile): read
    // as the fork layout, its low offset byte became a vertical override, and a Japanese
    // book opened once under CrossPoint then stayed horizontal for good.
    uint8_t data[13];
    const int dataSize = f.read(data, sizeof(data));
    const bool stockLayout = ProgressFile::isStockLayout(dataSize);
    const auto readLe32 = [&data](const int at) {
      return static_cast<uint32_t>(data[at]) | (static_cast<uint32_t>(data[at + 1]) << 8) |
             (static_cast<uint32_t>(data[at + 2]) << 16) | (static_cast<uint32_t>(data[at + 3]) << 24);
    };
    if (dataSize >= 4) {
      progressLoaded = true;
      currentSpineIndex = data[0] + (data[1] << 8);
      nextPageNumber = data[2] + (data[3] << 8);
      if (nextPageNumber == UINT16_MAX) {
        LOG_DBG("ERS", "Ignoring stale last-page sentinel from progress cache");
        nextPageNumber = 0;
      }
      cachedSpineIndex = currentSpineIndex;
    }
    if (dataSize >= 6) cachedChapterTotalPageCount = data[4] + (data[5] << 8);
    if (stockLayout) {
      // Stock keeps no per-book vertical or furigana choice; the overrides stay on auto.
      if (dataSize == 10) cachedVisibleTextOffset = readLe32(6);
      LOG_DBG("ERS", "Loaded stock-layout cache: spine=%d page=%d", currentSpineIndex, nextPageNumber);
    } else if (dataSize >= 8) {
      verticalOverride = static_cast<int8_t>(data[6]);
      EpubReaderUtils::unpackFurigana(data[7], furiganaOverride, furiganaSizeOverride);
      // Drop a forced-vertical flag stored against a non-CJK book (set before
      // vertical was restricted to CJK books, or on a book whose language was
      // later corrected). useVerticalText() already ignores it; clearing it here
      // keeps the stored state honest, so the reader menu shows what is in effect.
      // Rewritten to progress.bin by the next save.
      // Checked again below once the book's language (override, tag or sniff) is settled.
      if (dataSize >= 13) cachedVisibleTextOffset = readLe32(9);
      LOG_DBG("ERS", "Loaded cache: spine=%d page=%d vertical=%d furigana=%d", currentSpineIndex, nextPageNumber,
              verticalOverride, furiganaOverride);
    }
  }

  // Only a book with no saved position starts at the text reference; a reader
  // who paged back into spine 0 stays there.
  if (!progressLoaded && currentSpineIndex == 0) {
    int textSpineIndex = epub->getSpineIndexForTextReference();
    if (textSpineIndex != 0) {
      currentSpineIndex = textSpineIndex;
      cachedVisibleTextOffset.reset();
      LOG_DBG("ERS", "Opened for first time, navigating to text reference at index %d", textSpineIndex);
    }
  }

  // The book's language decides everything below. A tag that names no CJK language is checked
  // against the text once, so a Chinese EPUB tagged "en" (common in the wild) still gets its
  // dictionary, font and layout; Reader Settings' Book Language overrides either.
  loadLanguageChoice();
  sniffLanguageIfNeeded();
  applyLanguageState();
  applyBookTextProfile();

  loadLinkStack();
  loadJumpOrigin();
  loadRecentPages();
  loadCachedBookmarks();
  if (!CLIPPINGS.loadForBook(epub->getPath(), epub->getTitle(), epub->getAuthor(), "epub")) {
    LOG_ERR("CLIP", "Failed to load clippings for %s", epub->getPath().c_str());
  }
}

ChapterPosition EpubReaderActivity::chapterPosition() const {
  if (verticalSection) return {verticalSection->currentPage, verticalSection->pageCount};
  if (section) return {section->currentPage, section->estimatedTotalPages()};
  return {nextPageNumber, cachedChapterTotalPageCount};
}

int EpubReaderActivity::bookPercentFor(const ChapterPosition& position) const {
  if (!epub || epub->getBookSize() == 0 || !position.hasTotal()) return 0;
  // The page index can run past the chapter's estimated total while it is still
  // building, so the fraction is clamped before the cast.
  const float fraction = epub->calculateProgress(currentSpineIndex, position.chapterFraction());
  return static_cast<int>(std::clamp(fraction, 0.0f, 1.0f) * 100.0f + 0.5f);
}

// Counts one uncounted spine file while the page sits idle, so the status bar's book total becomes
// exact without opening every chapter. Any input stops the count; the file is counted again later.
void EpubReaderActivity::stepCharScan() {
  constexpr unsigned long CHAR_SCAN_IDLE_MS = 3000;
  constexpr int SAVE_EVERY = 8;
  // Decompressing a file needs a 32 KB window plus chunk buffers in one block.
  constexpr size_t CHAR_SCAN_MIN_MAX_ALLOC = 34 * 1024;
  if (!wantCharCounts() || !epub) return;
  if (storedCharsLoadFailed) return;
  if (!storedChars.loaded()) {
    if (!storedChars.load(*epub)) {
      storedCharsLoadFailed = true;
      return;
    }
    // The first page was drawn before the stored counts were read: show them.
    storedCharsChanged.store(true, std::memory_order_relaxed);
    requestUpdate();
  }
  // A laid-out file's own count is the reference and replaces the stored one.
  {
    const uint32_t live = verticalSection ? verticalSection->readableChars : section ? section->readableChars : 0;
    if (live > 0 && storedChars.get(currentSpineIndex) != live) {
      storedChars.set(currentSpineIndex, live);
      storedCharsChanged.store(true, std::memory_order_relaxed);
    }
  }
  if (overlay != Overlay::None || lastRenderCompleteMs == 0 || millis() - lastRenderCompleteMs < CHAR_SCAN_IDLE_MS) {
    return;
  }
  if (verticalBuildInProgress_.load(std::memory_order_relaxed) || (section && section->isBuilding()) ||
      RenderLock::peek() || inputHeld() || charScanErrors > epub->getSpineItemsCount()) {
    return;
  }
  if (ESP.getFreeHeap() <= RENDER_MIN_FREE_HEAP || ESP.getMaxAllocHeap() <= CHAR_SCAN_MIN_MAX_ALLOC) return;
  const int spine = storedChars.nextUnknown(charScanNext);
  if (spine < 0) {
    if (charScanUnsaved > 0) {
      storedChars.save(*epub);
      charScanUnsaved = 0;
      // The book is fully counted: one redraw drops the "~". Single counts wait for the next page.
      requestUpdate();
    }
    return;
  }
  bool cancelled = false;
  uint32_t chars = 0;
  const auto t0 = millis();
  HalPowerManager::Lock powerLock;
  const bool ok = BookCharCounts::count(
      epub, spine,
      [](void* ctx) {
        if (!inputHeld()) return false;
        *static_cast<bool*>(ctx) = true;
        return true;
      },
      &cancelled, chars);
  if (ok) {
    storedChars.set(spine, chars);
    charScanNext = spine + 1;
    storedCharsChanged.store(true, std::memory_order_relaxed);
    LOG_DBG("ERS", "Counted spine %d: %u chars in %lums", spine, static_cast<unsigned>(chars), millis() - t0);
    if (++charScanUnsaved >= SAVE_EVERY) {
      storedChars.save(*epub);
      charScanUnsaved = 0;
    }
  } else if (!cancelled) {
    // Unreadable this session: move on. Not stored, so the next session tries it again.
    charScanNext = spine + 1;
    charScanErrors++;
  }
}

void EpubReaderActivity::onReaderExit() {
  if (epub) storedChars.save(*epub);
  bookFonts.unload(renderer);
  saveTextSettingsIfDirty();  // a Text/Page change made with a panel still open
  // The extractor holds a raw pointer to this activity's epub; drop it before
  // the activity (and the shared_ptr) goes away.
  ImageBlock::setExtractor(nullptr, nullptr);
  discardOverlayPage();  // free the overlay's page snapshot if one is held

  // Record book completion if exiting at end-of-book (only once per book).
  const bool atEnd = currentSpineIndex > 0 && epub && currentSpineIndex >= epub->getSpineItemsCount();
  if (atEnd) {
    ReadingStatsStore::Change update;
    update.finishedPath = epub->getPath().c_str();
    READING_STATS_STORE.record(update);
  }

  // The per-page autosave already saved the page on screen. Keep the link back-stack too, so Back
  // still returns to the link when the book reopens (see loadLinkStack()).
  if (footnoteDepth > 0 && epub) saveLinkStack();
  if (jumpOrigin && epub) saveJumpOrigin();
  if (epub) saveRecentPages();
  // Left from Text Settings without coming back (sleep, Home): its result never ran.
  if (textProfileVisitOpen_ && epub) {
    const int8_t vertical = verticalOverride;
    const int8_t furigana = furiganaOverride;
    const int8_t furiganaSize = furiganaSizeOverride;
    followTextProfileChanges();
    if (verticalOverride != vertical || furiganaOverride != furigana || furiganaSizeOverride != furiganaSize) {
      // Text Settings freed the layout; the offset recorded then keeps the exact position.
      saveProgress(currentSpineIndex, shownPage(nextPageNumber), chapterPageTotal(cachedChapterTotalPageCount),
                   verticalOverride, furiganaOverride, cachedVisibleTextOffset);
    }
  }

  section.reset();
  dropVerticalSection();
  CLIPPINGS.unload();

  restoreGlobalReaderSettings();

  if (pendingReadFolderMove && epub) {
    const std::string srcPath = epub->getPath();
    const std::string oldCachePath = epub->getCachePath();
    const std::string dstPath = buildReadFolderDestination(srcPath);
    epub.reset();  // release the Epub (and any open handles) before renaming on the SD card
    moveFinishedBookToReadFolder(srcPath, dstPath, oldCachePath);
  } else {
    epub.reset();
  }
}

// Runs on the render task, under its lock, right before every chapter build. The page turner's
// radio holds about 50 KB while it runs, and no heap figure taken before a build tells whether the
// build fits next to it (X3: with the radio up, 55 KB free and a 47 KB block, a 6 KB chapter ran
// out of memory). So the radio stops for every build and starts again once the chapter is built
// and its page is shown. A radio that did not stop within the module's 3 s, or a start still
// settling, usually lets go soon after: the build waits up to BUILD_ROOM_WAIT_MS more, then is
// refused rather than run next to it. The stop finishes on the main loop (the module's tick) and
// the start on its own task; neither needs the render lock this task holds.
bool EpubReaderActivity::makeRoomForChapterBuild() {
  bool asked = false;
  const auto roomMade = [this, &asked] {
    // The first ask stops the radio. A later one asks again only once a start that was still
    // settling has left the radio up.
    if (!radioReleasedForBuild.load() && (!asked || !bleturner::status().starting)) {
      radioReleasedForBuild = bleturner::beforeChapterBuild() != bleturner::BuildRelease::NotHeld;
    }
    asked = true;
    return chapterBuildMayRun(bleturner::status());
  };
  const auto nowMs = [] { return static_cast<uint32_t>(millis()); };
  const auto nap = [](const uint32_t ms) { delay(ms); };
  if (waitForBuildRoom(roomMade, nowMs, nap, BUILD_ROOM_WAIT_MS, BUILD_ROOM_STEP_MS)) return true;
  LOG_ERR("ERS", "Bluetooth radio still holds the heap after %u ms; chapter build refused",
          static_cast<unsigned>(BUILD_ROOM_WAIT_MS));
  return false;
}

bool EpubReaderActivity::buildTickHeapGate() {
  if (buildHeapPauseGeneration_ != buildGeneration_) {
    buildHeapPauseGeneration_ = buildGeneration_;
    buildHeapPausedSinceMs_ = 0;
    buildHeapPauseReleased_ = false;
  }
  // The heap the build's malloc and new draw from. With PSRAM, small requests fall back to it once
  // internal RAM runs out, so internal RAM alone paused builds for good (OnePage).
  const auto belowFloors = [] {
    const auto heap = HalMemory::getDefaultHeap();
    return heap.freeBytes < BACKGROUND_BUILD_MIN_FREE_HEAP || heap.largestBlockBytes < BACKGROUND_BUILD_MIN_MAX_ALLOC;
  };
  // Below the floors: the tick is deferrable, so wait -- page-turn transients free up between
  // turns. Once per pause, trade the reloadable caches first. Track the paused state so
  // skipLoopDelay() stops pinning the CPU at full speed while no build work happens.
  if (belowFloors() && !buildHeapPauseReleased_) {
    releaseRenderFontMemory();
    buildHeapPauseReleased_ = true;
  }
  buildHeapPaused = belowFloors();
  if (!buildHeapPaused) {
    buildHeapPausedSinceMs_ = 0;
    buildHeapPauseReleased_ = false;
  } else if (buildHeapPausedSinceMs_ == 0) {
    buildHeapPausedSinceMs_ = millis();
  }
  return !buildHeapPaused;
}

void EpubReaderActivity::releaseRenderFontMemory() {
  if (auto* fcm = renderer.getFontCacheManager()) fcm->releaseRenderMemory();
  prewarmedVPage_ = -1;
  prewarmedHPage_ = -1;
}

bool EpubReaderActivity::startSectionBuild(const ReaderRenderSpec& spec, const std::function<void()>& popupFn) {
  prewarmedVPage_ = -1;
  prewarmedHPage_ = -1;
  return section->startBuild(spec, popupFn);
}

bool EpubReaderActivity::suspendSectionBuild() {
  const bool pagesLeft = section->suspendBuild();
  buildGeneration_++;
  if (pagesLeft) return true;
  LOG_ERR("ERS", "Suspended build kept no pages; laying the chapter out again");
  section.reset();
  requestUpdate();
  return false;
}

void EpubReaderActivity::releaseReloadableMemory() {
  if (auto* fcm = renderer.getFontCacheManager()) fcm->releaseAllFontMemory();
  // The release emptied the mini-font cache, so no page is warm any more. A stale claim makes the
  // next render skip its prewarm and resolve every glyph one at a time through the miss path.
  prewarmedVPage_ = -1;
  prewarmedHPage_ = -1;
}

void EpubReaderActivity::showBuildPopup() {
  // Mid-build indexing popup: only during onEnter's blocking build-to-target phase
  // (buildPopupPending), at most once, and only when the framebuffer isn't on loan.
  // If it fires while the loan is active (e.g. the parser's size-based call during
  // startBuild), pending stays set and the deadline check retries after the loan.
  if (!buildPopupPending || !renderer.hasFrameBuffer()) return;
  GUI.drawPopup(renderer, tr(STR_INDEXING));
  // HALF-clear the popup when the page replaces it, else "INDEXING" ghosts.
  pagesUntilFullRefresh = 1;
  buildPopupPending = false;
}

void EpubReaderActivity::openDictionaryWordSelect(const bool pageOnScreen, const int lookupAtX, const int lookupAtY,
                                                  const std::string& lookupText) {
  // Japanese always takes the scan-based panel. Chinese does too once its converted dictionary
  // is on the card; without one it still gets the StarDict picker below, character by character.
  if (isJapaneseBook() || (isChineseBook() && DictIndex::isAvailable())) {
    openWordLookupPanel(pageOnScreen, lookupAtX, lookupAtY, lookupText);
    return;
  }
  std::vector<std::string> dictionaryFolders;
  lookupDictionaryFolders(dictionaryFolders);
  if (dictionaryFolders.empty()) {
    // No dictionary for this language: a hold on a word is then a clipping on that word, finger
    // still down so it can be dragged out at once, rather than a message that leads nowhere.
    if (lookupAtX >= 0 && lookupAtY >= 0 && lookupText.empty()) {
      startClipSelection(lookupAtX, lookupAtY, lookupAtX, lookupAtY);
      return;
    }
    showDictionaryMessage = true;
    dictionaryMessageTime = millis();
    requestUpdate();
    return;
  }
  if (!section) return;
  auto page = section->loadPage(section->currentPage);
  if (!page) return;

  // Word geometry must match render(): viewable-area margins plus screen margin.
  int orientedMarginTop, orientedMarginRight, orientedMarginBottom, orientedMarginLeft;
  renderer.getOrientedViewableTRBL(&orientedMarginTop, &orientedMarginRight, &orientedMarginBottom,
                                   &orientedMarginLeft);
  orientedMarginTop += SETTINGS.screenMargin;
  orientedMarginLeft += SETTINGS.screenMargin;

  // The start of the next page, so a sentence the page turn cut off can be finished when the word
  // is saved for sentence mining. Words spaced as prose: this path only serves non-Japanese books.
  std::string nextPageText;
  if (auto nextPage = section->loadPageAt(section->currentPage + 1)) {
    nextPageText.reserve(kMiningTailChars + 32);
    for (const auto& el : nextPage->elements) {
      if (nextPageText.size() >= static_cast<size_t>(kMiningTailChars)) break;
      if (el->getTag() != TAG_PageLine) continue;
      const auto& line = static_cast<const PageLine&>(*el);
      if (!line.getBlock()) continue;
      const TextBlock& block = *line.getBlock();
      for (uint16_t wi = 0; wi < block.wordCount() && nextPageText.size() < static_cast<size_t>(kMiningTailChars);
           wi++) {
        const std::string_view w{block.wordText(wi), block.wordTextLen(wi)};
        if (w.empty()) continue;
        if (!nextPageText.empty()) nextPageText += ' ';
        nextPageText.append(w.data(), w.size());
      }
    }
  }

  // A lookup ends back on the page no matter how it was opened (menu or
  // long-press): the user is mid-reading, not mid-menu.
  auto wordSelect = makeUniqueNoThrow<DictionaryWordSelectActivity>(
      renderer, mappedInput, std::move(page), orientedMarginLeft, orientedMarginTop, std::move(dictionaryFolders),
      effectiveLanguage(), effectiveReaderFontId(), lookupAtX, lookupAtY);
  if (!wordSelect) {
    LOG_ERR("ERS", "OOM: word select");
    return;
  }
  wordSelect->setMiningContext(lookupContext(std::move(nextPageText), {}, section->currentPage));
  wordSelect->setPageTurnReversed(useReversedPageTurn());
  if (!lookupText.empty()) wordSelect->setLookupText(lookupText);
  startActivityForResult(std::move(wordSelect), [this](const ActivityResult& result) { onLookupPanelResult(result); });
}

void EpubReaderActivity::onLookupPanelResult(const ActivityResult& result) {
  if (lookupPageHeld_) {
    lookupPage_ = VerticalPage();  // move-assigning an empty page frees its buffers
    lookupPageHeld_ = false;
  }
  if (const auto* clip = std::get_if<ClipStartResult>(&result.data); clip && !result.isCancelled) {
    // No section: the lookup dropped a running build; render() rebuilds it and the clip is lost.
    if (!section && !verticalSection) {
      requestUpdate();
      return;
    }
    startClipSelection(clip->wordX, clip->wordY, clip->touchX, clip->touchY);
    return;
  }
  requestUpdate();
}

void EpubReaderActivity::startClipSelection(const int initialX, const int initialY, const int dragX, const int dragY) {
  if (verticalSection) {
    startVerticalClipSelection(initialX, initialY, dragX, dragY);
    return;
  }
  if (!section || !epub || section->currentPage < 0 || section->currentPage >= section->pageCount) return;

  const int pageNumber = section->currentPage;
  const uint16_t pageCount = section->pageCount;
  const uint16_t spineIndex = static_cast<uint16_t>(currentSpineIndex);
  std::vector<std::unique_ptr<Page>> pages;
  pages.reserve(CLIP_SELECTION_PAGE_WINDOW);
  for (int pageOffset = 0; pageOffset < CLIP_SELECTION_PAGE_WINDOW && pageNumber + pageOffset < pageCount;
       ++pageOffset) {
    auto page = section->loadPage(pageNumber + pageOffset);
    if (!page) break;
    if (pageOffset == 0 && initialX >= 0 && dragX < 0 && CLIPPINGS.hasClippings()) {
      RenderLock lock;
      const int clippingIndex = clippingAtPoint(*page, initialX, initialY);
      if (clippingIndex >= 0) {
        invalidatePageSnapshot();
        const bool removed = CLIPPINGS.removeClippingAt(static_cast<size_t>(clippingIndex));
        if (!removed) LOG_ERR("CLIP", "Failed to delete highlighted clipping %d", clippingIndex);
        clippingMessage = removed ? StrId::STR_CLIPPING_REMOVED : StrId::STR_CLIPPING_DELETE_FAILED;
        showClippingMessage = true;
        clippingMessageTime = millis();
        requestUpdate();
        return;
      }
    }
    pages.push_back(std::move(page));
  }
  if (pages.empty()) {
    LOG_ERR("CLIP", "Failed to load page %d for clipping selection", pageNumber);
    requestUpdate();
    return;
  }

  if (buildViewportWidth == 0 || buildViewportHeight == 0) {
    LOG_ERR("CLIP", "Cannot anchor clipping before the reader viewport is initialized");
    requestUpdate();
    return;
  }
  const uint32_t layoutSignature = readerRenderSpecSignature(readerSpec(buildViewportWidth, buildViewportHeight));

  int marginTop, marginRight, marginBottom, marginLeft;
  renderer.getOrientedViewableTRBL(&marginTop, &marginRight, &marginBottom, &marginLeft);
  marginTop += SETTINGS.screenMargin;
  marginLeft += SETTINGS.screenMargin;

  std::string chapterTitle;
  const int tocIndex = epub->getTocIndexForSpineIndex(currentSpineIndex);
  if (tocIndex >= 0) chapterTitle = epub->getTocItem(tocIndex).title;
  std::string bookTitle = epub->getTitle();
  std::string author = epub->getAuthor();

  pageSnapshotArmed_ = true;  // closing the selection redraws this page
  auto activity = makeUniqueNoThrow<ClipSelectionActivity>(renderer, mappedInput, std::move(pages), marginLeft,
                                                           marginTop, effectiveReaderFontId(), initialX, initialY);
  if (!activity) {
    LOG_ERR("CLIP", "Failed to allocate clipping selection activity");
    requestUpdate();
    return;
  }
  if (dragX >= 0) activity->continueDragFrom(dragX, dragY);
  startActivityForResult(std::move(activity), [this, spineIndex, pageNumber, pageCount, layoutSignature,
                                               bookTitle = std::move(bookTitle), author = std::move(author),
                                               chapterTitle = std::move(chapterTitle)](const ActivityResult& result) {
    if (result.isCancelled) {
      requestUpdate();
      return;
    }
    const auto& clipping = std::get<ClippingResult>(result.data);
    if (clipping.action == ClippingResult::Action::Unavailable) {
      clippingMessage = StrId::STR_LOW_MEMORY_RETRY;
      showClippingMessage = true;
      clippingMessageTime = millis();
      requestUpdate();
      return;
    }
    const uint16_t startPage = static_cast<uint16_t>(pageNumber + clipping.startPageOffset);
    const uint16_t endPage = static_cast<uint16_t>(pageNumber + clipping.endPageOffset);
    if (section && currentSpineIndex == spineIndex && endPage < section->pageCount) {
      section->currentPage = endPage;
      currentPageVisibleOffset = section->getVisibleTextOffsetForPage(endPage);
    }
    if (clipping.action == ClippingResult::Action::Bookmark) {
      addBookmark();
      showBookmarkMessage = true;
      bookmarkMessageTime = millis();
      requestUpdate();
      return;
    }
    if (clipping.action == ClippingResult::Action::Lookup) {
      // The framebuffer still holds the selection bar and handles; the panel repaints the page under them.
      openDictionaryWordSelect(/*pageOnScreen=*/false, clipping.firstWordX, clipping.firstWordY, clipping.text);
      return;
    }
    if (clipping.action == ClippingResult::Action::Translate) {
      // Repaint the page first so the selection card is gone from the panel's background.
      pendingTranslationText = clipping.text;
      openPanelAfterRender(PanelAfterRender::Translation);
      return;
    }
    const uint16_t paragraphIndex =
        section ? section->getParagraphIndexForPage(startPage).value_or(UINT16_MAX) : UINT16_MAX;
    invalidatePageSnapshot();
    const auto addResult = CLIPPINGS.addClipping(
        spineIndex, startPage, endPage, pageCount, clipping.startWordIndex, clipping.endWordIndex, clipping.wordCount,
        chapterTitle.c_str(), paragraphIndex, clipping.text, layoutSignature, clipping.startOffset, clipping.endOffset);
    bool exported = false;
    if (addResult == ClippingStore::AddResult::Added) {
      exported = ClippingsManager::saveClipping(bookTitle, author, chapterTitle, startPage + 1, clipping.text);
    }
    clippingMessage = addResult == ClippingStore::AddResult::LimitReached ? StrId::STR_CLIPPING_LIMIT_REACHED
                      : exported                                          ? StrId::STR_CLIPPING_SAVED
                      : addResult == ClippingStore::AddResult::Added      ? StrId::STR_CLIPPING_EXPORT_FAILED
                                                                          : StrId::STR_CLIPPING_FAILED;
    showClippingMessage = true;
    clippingMessageTime = millis();
    requestUpdate();
  });
}

void EpubReaderActivity::openClippings() {
  if (!CLIPPINGS.hasClippings()) {
    requestUpdate();
    return;
  }
  auto list = makeUniqueNoThrow<EpubReaderClippingListActivity>(renderer, mappedInput);
  if (!list) {
    LOG_ERR("CLIP", "OOM: clipping list");
    return;
  }
  startActivityForResult(std::move(list), [this](const ActivityResult& result) {
    if (!result.isCancelled) {
      if (const auto* progress = std::get_if<ProgressChangeResult>(&result.data)) {
        applyProgressChange(*progress);
        return;
      }
    }
    requestUpdate();
  });
}

void EpubReaderActivity::readerLoop() {
  if (panelPageReady.exchange(false, std::memory_order_acquire)) {
    const auto panel = panelAfterRender.exchange(PanelAfterRender::None, std::memory_order_relaxed);
    if (panel == PanelAfterRender::Footnotes) openFootnotesPanel();
    if (panel == PanelAfterRender::Translation) openTranslationPanel();
    return;
  }
  // Cancel any in-flight background image warm the moment the user touches a button -- BEFORE
  // any handler below can request a render, push a subactivity, or pop this activity (push/pop
  // block on the RenderLock the warm's render() call is still holding; the warm polls this
  // stamp per decode block, so the wait stays in the milliseconds).
  if (mappedInput.wasAnyPressed()) {
    imageWarmInputStamp_.fetch_add(1, std::memory_order_relaxed);
    const bool refineWasPending =
        pendingImageRefine_.exchange(NO_IMAGE_REFINE, std::memory_order_relaxed) != NO_IMAGE_REFINE;
    requestedImageRefine_.store(NO_IMAGE_REFINE, std::memory_order_relaxed);
    // The image's pixel cache (up to 96 KB) was kept for that refine alone. Free it now, or it
    // stays resident under whatever the press opens next -- the reader menu found 7 KB free.
    // Try, never wait: a render still holding the lock frees it on its own way out.
    if (refineWasPending) {
      RenderLock lock{RenderLock::Try{}};
      if (lock.held()) ImageBlock::releaseRenderCache();
    }
  }

  // The radio stopped for a chapter build: once the render task has let go of the lock, that page
  // is on screen; once the build tick below has finished the chapter, no parser is left alive and
  // the radio may start again.
  if (radioReleasedForBuild.load()) {
    RenderLock lock{RenderLock::Try{}};
    if (lock.held() && !(section && section->isBuilding())) {
      radioReleasedForBuild = false;
      bleturner::afterPaint();
    }
  }

  // The remote linked, or failed to, after the status bar showed its note: paint the page again.
  {
    RenderLock lock{RenderLock::Try{}};
    if (lock.held() && linkNoteTitle.repaint(bleturner::linkNote())) requestUpdate();
  }

  // Someone else turned the screen while this reader was stacked (the control
  // center's orientation tile). Reflow before the next render, or the page
  // would be drawn with a layout built for the previous frame size.
  if (appliedOrientation != SETTINGS.orientation) {
    // Reflow only once the setting has stopped moving. Each reflow repaginates the whole chapter,
    // so rotating through an intermediate orientation used to cost one full rebuild per step --
    // reported in #209 as repeated "Indexing..." for a single shortcut. Deliberately does NOT
    // return while waiting: input must keep being handled, and the reader simply keeps drawing
    // the old layout for the settle window.
    if (pendingOrientation != SETTINGS.orientation) {
      pendingOrientation = SETTINGS.orientation;
      pendingOrientationSinceMs = millis();
    } else if (millis() - pendingOrientationSinceMs >= kOrientationSettleMs) {
      pendingOrientation = 0xFF;
      applyOrientation(SETTINGS.orientation);
      requestUpdate();
      return;
    }
  } else if (pendingOrientation != 0xFF) {
    // The setting swung back to what is already applied before the window elapsed. Nothing needs
    // reflowing, and a pending value left behind would carry its old timestamp: the next change
    // back to that same orientation would find the settle window already "elapsed" and apply
    // immediately, which is exactly the coalescing this is meant to provide.
    pendingOrientation = 0xFF;
  }

  // An image page is shown immediately in BW, horizontal or vertical; refine it to grayscale only
  // after the reader leaves the page idle. The render lock keeps this behind the foreground render,
  // and any input above cancels the pending refinement before it can be queued.
  constexpr unsigned long IMAGE_REFINE_IDLE_MS = 150;
  uint32_t pendingRefine = pendingImageRefine_.load(std::memory_order_relaxed);
  // Held back while a vertical chapter still builds between frames: the refine decodes the image
  // again in the heap the layout needs. It runs once the chapter is done.
  if (pendingRefine != NO_IMAGE_REFINE && (section || verticalSection) && lastRenderCompleteMs != 0 &&
      !verticalBuildInProgress_.load(std::memory_order_relaxed) &&
      millis() - lastRenderCompleteMs >= IMAGE_REFINE_IDLE_MS && !RenderLock::peek()) {
    const uint32_t currentKey = (static_cast<uint32_t>(currentSpineIndex) << 16) | static_cast<uint16_t>(shownPage(0));
    if (pendingRefine == currentKey &&
        pendingImageRefine_.compare_exchange_strong(pendingRefine, NO_IMAGE_REFINE, std::memory_order_relaxed)) {
      // A refine only adds gray tones to the picture already on the glass. When the B/W pass could
      // not decode an image for lack of heap, there is none: draw the whole page again, once.
      if (ImageBlock::renderHadDecodeFailure() && imageRetryKey_.load(std::memory_order_relaxed) != currentKey) {
        imageRetryKey_.store(currentKey, std::memory_order_relaxed);
        imageRetryRequested_.store(true, std::memory_order_relaxed);
        requestUpdate();
        return;
      }
      requestedImageRefine_.store(currentKey, std::memory_order_relaxed);
      requestUpdate();
      return;
    }
  }
  stepSpxBuild();
  stepLookupPrescan();
  stepDictionaryIndexing();
  stepCharScan();

  // Idle glyph prewarm for the pages after the current one. The scan pass draws nothing (FCM scan
  // mode suppresses pixels), so the displayed framebuffer is untouched; endScanAndPrewarm loads
  // only glyphs not already cached. Deferred while a render/build owns the CPU or the heap is at
  // the render floor. Cross-chapter prewarm is deliberately out of scope (next spine's section
  // isn't loaded). A TTF reader font accumulates several pages ahead at once; an SD-card font
  // warms one page, debounced past rapid page-flipping to spare the SD bus.
  {
    RenderLock lock{RenderLock::Try{}};
    auto* fcm = renderer.getFontCacheManager();
    // Never ahead of input: a press or release this frame, a held key, a latched turn or a held
    // finger is handled first. Checked last, so idle frames with nothing to warm skip the reads.
    const auto inputWaiting = [this] {
      float touchX = 0.0f;
      float touchY = 0.0f;
      return mappedInput.wasAnyPressed() || mappedInput.wasAnyReleased() || pendingManualTurn != 0 ||
             buttonContactClosed() || (gpio.hasTouch() && gpio.isTouchHeldAt(touchX, touchY));
    };
    if (lock.held() && fcm && section && !section->isBuilding() && renderer.hasFrameBuffer() &&
        overlay == Overlay::None && lastRenderCompleteMs != 0 && ESP.getFreeHeap() > RENDER_MIN_FREE_HEAP &&
        ESP.getMaxAllocHeap() > BACKGROUND_BUILD_MIN_MAX_ALLOC) {
      if (idlePrewarmSpine != currentSpineIndex || idlePrewarmPage != section->currentPage) {
        // Look ahead in the direction the reader last moved; page 0 (e.g. a chapter jump) reads forward.
        idlePrewarmBackward = section->currentPage > 0 &&
                              (currentSpineIndex < idlePrewarmSpine ||
                               (currentSpineIndex == idlePrewarmSpine && section->currentPage < idlePrewarmPage));
        idlePrewarmSpine = currentSpineIndex;
        idlePrewarmPage = section->currentPage;
        idlePrewarmOffset = 0;
      }
      // MUST be the effective font, not the raw setting: render() recomputes and stores each
      // line's word x-positions, so scanning with a different font rewrites the page's layout.
      // With a CJK-only family selected (UDDigiKyokasho) every Latin glyph and the space measure
      // zero, which collapsed all word gaps on the page.
      const int fontId = effectiveReaderFontId();
      const int maxLookahead = fcm->getIdleLookaheadPages(fontId);
      const unsigned long debounceMs = maxLookahead > 1 ? 0UL : 400UL;
      const int step = idlePrewarmOffset + 1;
      const int targetPage = idlePrewarmBackward ? section->currentPage - step : section->currentPage + step;
      if (idlePrewarmOffset < maxLookahead && millis() - lastRenderCompleteMs > debounceMs && !inputWaiting()) {
        const auto p = targetPage >= 0 && targetPage < static_cast<int>(section->pageCount)
                           ? section->loadPage(targetPage)
                           : nullptr;
        if (!p) {
          idlePrewarmOffset = maxLookahead;
        } else {
          const auto t0 = millis();
          // Laying out a page is work, not idle time: keep the clock up for it (upstream #4469).
          HalPowerManager::Lock powerLock;
          // Accumulating only for a multi-page lookahead; one SD page keeps the warm-and-clear scope.
          auto scope = fcm->createPrewarmScope(maxLookahead > 1);
          // Same suppressRuby the real render will use: with furigana off the annotation glyphs
          // are never drawn, so scanning them spends SD reads and cache RAM on nothing.
          p->render(renderer, fontId, 0, 0, !useFurigana());  // scan only, no pixels
          if (scope.endScanAndPrewarm()) {
            LOG_DBG("ERS", "Idle prewarm: page %d in %lums", targetPage, millis() - t0);
            ++idlePrewarmOffset;
          } else {
            idlePrewarmOffset = maxLookahead;  // the cache is full: stop until the next page turn
          }
        }
      }
    }
  }

  // Lazily resume a partial's extension build once the reader nears its watermark. Far from
  // it the rebuild is all cost (whole-chapter re-layout from page 0) and no benefit this
  // session, so reopening a partial deliberately does NOT start it (see the deferral in
  // render()); crossing this margin is the signal that the reader will actually need pages
  // past the watermark soon. Uses the last render's viewport so pagination matches the
  // partial being extended.
  //
  // One non-blocking acquire, not peek()-then-lock: the two are not atomic, so the render task
  // could take the mutex in between and turn the guarded acquire into a full block (#3652).
  {
    RenderLock lock{RenderLock::Try{}};
    if (lock.held() && section && !section->isBuilding() && section->isPartial() && buildViewportWidth > 0 &&
        !partialRebuildStartFailed && !bleturner::holdsHeap() && overlay == Overlay::None &&
        section->currentPage + PARTIAL_REBUILD_START_MARGIN >= static_cast<int>(section->pageCount)) {
      // Reuse the last render's viewport so the extension paginates identically to the partial.
      const ReaderRenderSpec buildSpec = readerSpec(buildViewportWidth, buildViewportHeight);
      // Starting can inflate the chapter in the lent framebuffer; redraw the page it whitened.
      const uint32_t loansBefore = renderer.frameBufferLoanCount();
      const bool started = startSectionBuild(buildSpec);
      if (renderer.frameBufferLoanCount() != loansBefore) {
        pageBufferStale = true;
        requestUpdate();
      }
      if (!started) {
        // Not fatal: the partial keeps serving its pages; crossing the watermark falls back to
        // the blocking extension in render(). Don't retry every tick.
        partialRebuildStartFailed = true;
        LOG_ERR("ERS", "Failed to start deferred partial extension build");
      } else {
        LOG_DBG("ERS", "Reader near partial watermark (%d/%d), resuming extension build", section->currentPage,
                section->pageCount);
      }
    }
  }

  // A vertical chapter build continues here after render() showed the reader's page: one slice per
  // tick, so a menu or lookup press is handled before the next one. No heap gate, unlike the
  // horizontal build below: this build is already under way and guards its own allocations, and
  // pausing it would only keep its working set resident longer. Under an open toolbar or panel only
  // while it has nothing to draw: a page served mid-build, or the loading notice, is drawn straight
  // into the framebuffer the overlay paints over. A held button or finger goes first.
  // Not in a frame that brought a press or release either: the input below acts first, and a menu
  // opening must not wait behind a slice or the render a finished build requests.
  if (verticalBuildInProgress_.load(std::memory_order_relaxed) && !inputHeld() && !mappedInput.wasAnyPressed() &&
      !mappedInput.wasAnyReleased()) {
    RenderLock lock{RenderLock::Try{}};
    const bool drawsNothing =
        verticalSection && verticalSection->pendingPageRequest() < 0 && !verticalSection->buildNoticePending();
    if (lock.held() && (overlay == Overlay::None || drawsNothing)) {
      const Overlay overlayBefore = overlay;
      const uint32_t loansBefore = renderer.frameBufferLoanCount();
      tickVerticalBuild();
      // An image probe that lent the framebuffer hands it back white. Under an overlay nothing is
      // repainted now: the page is redrawn when the overlay closes (closeOverlayToPage()).
      if (overlayBefore != Overlay::None && renderer.frameBufferLoanCount() != loansBefore) {
        pageBufferStale = true;
      }
    }
  }
  // A Text panel change closed during a vertical build is saved once the build ends (see
  // closeOverlayToPage()).
  if (textSettingsDirty && canSaveTextSettings()) saveTextSettingsIfDirty();

  // Drive any in-progress incremental section build forward, off the page-turn critical path.
  // No window condition: stopping once the build was BUILD_WINDOW_AHEAD pages past the reader
  // left isBuilding() true for the rest of the session, so the chapter never finalized and the
  // status bar kept its "~" forever. Two pages per tick, only when the render lock is free and
  // the heap gate is open.
  {
    RenderLock lock{RenderLock::Try{}};
    // The heap gate is re-read inside the lock: a render that won the lock race can expand
    // retained glyph buffers, invalidating a pre-lock reading.
    // Not under an open toolbar or panel: those repaint straight onto the page in the framebuffer.
    // A button is down: the next loop frames act on it first.
    if (lock.held() && overlay == Overlay::None && backgroundBuildWanted() && !buttonContactClosed()) {
      if (buildTickHeapGate()) {
        // A build step can lend the framebuffer (image probes), which hands it back white while
        // the panel still shows the page; redraw so nothing is later painted over the blank buffer.
        const uint32_t loansBefore = renderer.frameBufferLoanCount();
        const bool built =
            section->buildSomeMore(BACKGROUND_BUILD_PAGES_PER_TICK, BACKGROUND_BUILD_BUDGET_MS, &buttonContactClosed);
        if (renderer.frameBufferLoanCount() != loansBefore) {
          pageBufferStale = true;
          requestUpdate();
        }
        if (!built) {
          LOG_ERR("ERS", "Background section build failed");
          backgroundBuildFailedSpine = currentSpineIndex;
          nextPageNumber = section->currentPage;
          section.reset();
          requestUpdate();
        } else if (section->isBuildComplete() && applyDeferredReposition()) {
          // The chapter re-paginated since the saved progress (settings changed): we now know the
          // real page count, so re-render at the remapped page. No-op for an unchanged resume.
          requestUpdate();
        }
      } else if (millis() - buildHeapPausedSinceMs_ >= BACKGROUND_BUILD_STALL_MS) {
        LOG_INF("ERS", "Background build stalled on heap (free=%u maxAlloc=%u); suspending it", ESP.getFreeHeap(),
                ESP.getMaxAllocHeap());
        suspendSectionBuild();
        // Not a failure: the partial serves its pages and crossing its watermark extends it in
        // render(). Only the lazy background restart, which would stall the same way, stays off.
        partialRebuildStartFailed = true;
        // Redraw with the heap back: a picture the page deferred is decoded by the warm that
        // follows a render, and nothing else would render until the next key press.
        requestUpdate();
        buildHeapPaused = false;
      }
    }
  }

  // End-of-Book screen reached (currentSpineIndex == spine count) means the book is
  // finished. Two independent finished-book features key off this same condition.
  const bool atEndOfBook = currentSpineIndex > 0 && currentSpineIndex >= epub->getSpineItemsCount();

  clearEndOfBookOptionsIfNeeded();

  // Drop this book from the Recent Books list; if the reader then pages back into the book,
  // re-add it. So removal only sticks if the reader leaves while still on the End-of-Book
  // screen. Acts only on the transition (guarded by recentsEntryRemoved) — no per-frame writes.
  if (SETTINGS.removeReadBooksFromRecents) {
    if (atEndOfBook && !recentsEntryRemoved) {
      // Only treat the book as "removed by us" if it was actually in the list, so the
      // re-add branch below doesn't insert a book the feature never removed.
      recentsEntryRemoved = RECENT_BOOKS.removeByPath(epub->getPath());
    } else if (!atEndOfBook && recentsEntryRemoved) {
      // Re-add (goes to front of the list via addBook — accepted ordering side effect).
      RECENT_BOOKS.addBook(epub->getPath(), epub->getTitle(), epub->getAuthor(), epub->getThumbBmpPath());
      recentsEntryRemoved = false;
    }
  }

  // Arm the move here so ANY exit path (Back, Home, file browser) relocates the book into
  // /Read/ in onExit(); paging back off the end screen disarms it (book not actually
  // finished). If removeReadBooksFromRecents also fired, RecentBooksStore::updatePath in the
  // move path becomes a safe no-op since the entry was already removed.
  if (atEndOfBook) {
    pendingReadFolderMove = SETTINGS.moveFinishedToReadFolder && !isInReadFolder(epub->getPath());
  } else {
    pendingReadFolderMove = false;
  }

  const auto touch = ReaderUtils::detectTouchPageTurn(
      renderer, mappedInput, ReaderUtils::isRtlBookLanguage(epub->getLanguage()), useReversedPageTurn());

  if (showBookmarkMessage && (millis() - bookmarkMessageTime) >= ReaderUtils::BOOKMARK_MESSAGE_DURATION_MS) {
    showBookmarkMessage = false;
    requestUpdate();
  }

  if (showDictionaryMessage && (millis() - dictionaryMessageTime) >= ReaderUtils::BOOKMARK_MESSAGE_DURATION_MS) {
    showDictionaryMessage = false;
    requestUpdate();
  }

  if (showFontDamagedMessage && (millis() - fontDamagedMessageTime) >= ReaderUtils::BOOKMARK_MESSAGE_DURATION_MS) {
    showFontDamagedMessage = false;
    requestUpdate();
  }

  // The toolbar reader menu owns all input while shown, ahead of the automatic page turn
  // below: the More panel's rate popup switches automatic turning on and leaves the panel
  // open, so the timer must neither flip the page under it nor eat the panel's next
  // Confirm/Back release.
  applyPendingOverlayClose();
  // Input while a close is owed goes to the page; a page it turns must be rendered, not the snapshot.
  if (overlayClosePending_ && (mappedInput.wasAnyPressed() || mappedInput.wasAnyReleased())) {
    closeSnapshotStale_ = true;
  }
  if (overlay != Overlay::None && !overlayClosePending_) {
    if (usesToolbarMenu()) {
      // Hold the interval at zero elapsed so closing the panel starts a fresh one.
      lastPageTurnTime = millis();
      handleOverlayInput();
      return;
    }
    // The style was switched off while an overlay was up (Settings reached via
    // the More panel); fall back to the clean page.
    {
      RenderLock lock;  // the render task may be inside renderOverlay()
      overlay = Overlay::None;
      toolbarUi.reset();
    }
    discardOverlayPage();
    requestUpdate();
    return;
  }

  switch (mappedInput.homeButtonAction()) {
    case HomeButtonAction::FileBrowser:
    case HomeButtonAction::ReaderMenu:
    case HomeButtonAction::Bookmark:
    case HomeButtonAction::Sync:
    case HomeButtonAction::Dictionary:
    case HomeButtonAction::Footnotes:
    case HomeButtonAction::CreateClipping:
      automaticPageTurnActive = false;
      break;
    default:
      break;
  }

  if (automaticPageTurnActive) {
    const bool touchStopsAutoTurn = ReaderUtils::isTouchMenuGesture(renderer, mappedInput);
    if (mappedInput.wasReleased(MappedInputManager::Button::Confirm) ||
        mappedInput.wasReleased(MappedInputManager::Button::Back) || touchStopsAutoTurn) {
      automaticPageTurnActive = false;
      if (touchStopsAutoTurn) haptic_feedback::touchAction();
      // updates chapter title space to indicate page turn disabled
      requestUpdate();
      return;
    }

    if (!section) {
      requestUpdate();
      return;
    }

    // Skips page turn if renderingMutex is busy
    if (RenderLock::peek()) {
      lastPageTurnTime = millis();
      return;
    }

    if ((millis() - lastPageTurnTime) >= pageTurnDuration) {
      notePageTurn(true, pageTurn(true));
      return;
    }
  }

  if (showClippingMessage && (millis() - clippingMessageTime) >= ReaderUtils::BOOKMARK_MESSAGE_DURATION_MS) {
    showClippingMessage = false;
    requestUpdate();
  }

  // While the end-of-book suggestion menu is up it owns Confirm/Back/navigation, so it
  // gets this tick's input first and the long-press shortcuts below stay inert behind it
  // -- a hold there must not drop a bookmark onto the suggestion screen or paint the
  // dictionary word picker over it. Anything the menu does not handle (long-press Back to
  // the file browser, say) still falls through to the regular handlers.
  if (handleEndOfBookMenu()) {
    return;
  }
  const bool endOfBookMenuOpen = endOfBookMenuActive();

  const unsigned long confirmHoldMs = confirmLongPressThreshold();
  // wasLongPressed() suppresses the release that follows it, so leave it unpolled while
  // the end-of-book menu owns Confirm -- otherwise the menu never sees that release.
  const bool confirmLongPressed = !endOfBookMenuOpen && confirmHoldMs != 0 &&
                                  mappedInput.wasLongPressed(MappedInputManager::Button::Confirm, confirmHoldMs);
  const bool confirmReleased = mappedInput.wasReleased(MappedInputManager::Button::Confirm);
  if (confirmLongPressed) {
    switch (SETTINGS.longPressMenuFunction) {
      case CrossPointSettings::LP_MENU_BOOKMARK:
        addBookmark();
        showBookmarkMessage = true;
        bookmarkMessageTime = millis();
        requestUpdate();
        break;
      case CrossPointSettings::LP_MENU_KOSYNC:
        if (launchKOReaderSync()) {
          return;
        }
        break;
      case CrossPointSettings::LP_MENU_DICTIONARY:
        openDictionaryWordSelect(/*pageOnScreen=*/true);
        return;
      case CrossPointSettings::LP_MENU_CREATE_CLIPPING:
        startClipSelection();
        return;
      case CrossPointSettings::LP_MENU_FOOTNOTES:
        if (footnoteDepth > 0) {
          restoreSavedPosition();
        } else {
          openFootnoteSelect(false);
        }
        return;
      case CrossPointSettings::LP_MENU_READER_MENU:
      case CrossPointSettings::LP_MENU_DISABLED:
      default:
        break;
    }
  }

  if (!endOfBookMenuOpen) {
    switch (mappedInput.homeButtonAction()) {
      case HomeButtonAction::Bookmark:
        if (!showBookmarkMessage) {
          addBookmark();
          showBookmarkMessage = true;
          bookmarkMessageTime = millis();
          requestUpdate();
        }
        return;
      case HomeButtonAction::Sync:
        launchKOReaderSync();
        return;
      case HomeButtonAction::Dictionary:
        if (!showDictionaryMessage) {
          // The page is on screen for a Home-key hold exactly as it is for a Confirm hold, so
          // word selection starts on it rather than re-rendering (upstream calls this with no
          // argument; this fork's overload takes the flag).
          openDictionaryWordSelect(/*pageOnScreen=*/true);
        }
        return;
      case HomeButtonAction::CreateClipping:
        startClipSelection();
        return;
      case HomeButtonAction::ReaderMenu:
        if (usesToolbarMenu() && (section || verticalSection)) {
          openOverlay(Overlay::Toolbar);
        } else {
          openReaderMenu();
        }
        return;
      default:
        break;
    }
  }

  // A long press on a word looks it up. Deliberately not behind
  // longPressMenuFunction: that setting assigns the *key* hold (Confirm, or the
  // Home key on boards without one), and a press on the glass is a different
  // gesture that means "what is this word". Ahead of the link and menu zones so
  // a hold never reads as the tap those handle. Japanese books go the same way
  // (#278): their own vertical panel opens on the word under the finger, which
  // segments rather than splitting on spaces.
  const bool tapLooksUp = ReaderUtils::tapLooksUp(mappedInput);
  if (!atEndOfBook && mappedInput.hasTouch()) {
    int pressX = 0;
    int pressY = 0;
    if (mappedInput.wasScreenLongPress(pressX, pressY)) {
      // A long press on highlighted text removes that clipping; anywhere else it looks the word up,
      // or, when a tap already does that, starts a clipping with the finger still down.
      // Buzzed while the finger is still down, so the reader feels when a hold took over from a tap.
      if (section && CLIPPINGS.hasClippings()) {
        auto page = section->loadPage(section->currentPage);
        if (page && clippingAtPoint(*page, pressX, pressY) >= 0) {
          haptic_feedback::touchAction(/*longPress=*/true);
          startClipSelection(pressX, pressY);
          return;
        }
      }
      if (verticalSection && CLIPPINGS.hasClippings()) {
        bool onClipping = false;
        {
          RenderLock lock(*this);
          const VerticalPage* vpage = verticalSection->getPage();
          onClipping = vpage && verticalClippingAtPoint(*vpage, pressX, pressY) >= 0;
        }
        if (onClipping) {
          haptic_feedback::touchAction(/*longPress=*/true);
          startClipSelection(pressX, pressY);
          return;
        }
      }
      if (tapLooksUp) {
        if (textAtPoint(pressX, pressY)) {
          haptic_feedback::touchAction(/*longPress=*/true);
          startClipSelection(pressX, pressY, pressX, pressY);
        }
      } else {
        haptic_feedback::touchAction(/*longPress=*/true);
        openDictionaryWordSelect(/*pageOnScreen=*/true, pressX, pressY);
      }
      return;
    }
  }

  // Link taps take priority over the reader-menu and page-turn zones.
  if (!atEndOfBook && !currentPageLinks.empty() && SETTINGS.touchReaderControls && mappedInput.hasTouch()) {
    int touchX = 0;
    int touchY = 0;
    if (mappedInput.wasScreenTapped(touchX, touchY)) {
      const auto* link = EpubReaderUtils::linkAtPoint(currentPageLinks, touchX, touchY, currentPageLinkMarginLeft,
                                                      currentPageLinkMarginTop);
      if (link) {
        navigateToHref(link->href, true);
        haptic_feedback::touchAction();
        return;
      }
    }
  }

  // A tap on a word looks it up, ahead of the menu's centre tap; a tap on empty space still opens the menu.
  // In the menu's zone a near miss still means the word: a full line around text, not half, so only
  // clearly empty space opens the menu.
  // A tap the page could not answer for in time may have been on a word, so it does not open the
  // menu. A lookup is not opened either: it would wait for the render lock through a chapter build.
  bool tapUnanswered = false;
  if (!atEndOfBook && tapLooksUp) {
    int tapX = 0;
    int tapY = 0;
    if (mappedInput.wasScreenTapped(tapX, tapY) &&
        textAtPoint(tapX, tapY, ReaderUtils::isInTouchMenuZone(renderer, tapX, tapY) ? 2 : 1, &tapUnanswered)) {
      openDictionaryWordSelect(/*pageOnScreen=*/true, tapX, tapY);
      return;
    }
  }

  const bool touchMenu = !tapUnanswered && ReaderUtils::isTouchMenuGesture(renderer, mappedInput);
  if (confirmReleased || touchMenu) {
    if (touchMenu && !ignoreNextConfirmRelease) haptic_feedback::touchAction();
    if (ignoreNextConfirmRelease) {
      // Entered the reader with Confirm still held (opened from the file browser); the
      // release ending that press must not also open the menu.
      ignoreNextConfirmRelease = false;
    } else if (usesToolbarMenu() && (section || verticalSection)) {
      // Toolbar style: the page is on screen and in the framebuffer, so paint the
      // toolbar over it (one refresh) instead of pushing a full-screen menu.
      pendingManualTurn = 0;
      openOverlay(Overlay::Toolbar);
    } else {
      openReaderMenu();
    }
    return;  // no build step before the menu shows
  }

  // Short press Back restores position when viewing a footnote (takes priority over navigation)
  if (footnoteDepth > 0 && mappedInput.wasReleased(MappedInputManager::Button::Back) &&
      mappedInput.getHeldTime() < ReaderUtils::GO_BACK_OR_HOME_MS) {
    restoreSavedPosition();
    return;
  }

  if (handleBackNavigation()) return;

  if (SETTINGS.shortPwrBtn == CrossPointSettings::SHORT_PWRBTN::CREATE_CLIPPING && mappedInput.wasPowerSingleClick() &&
      !mappedInput.wasReleased(MappedInputManager::Button::Down)) {
    startClipSelection();
    return;
  }

  // auto [prevTriggered, nextTriggered] = ReaderUtils::detectPageTurn(mappedInput);

  if (!endOfBookMenuOpen && mappedInput.sideActionFired(CrossPointSettings::SIDE_BTN_CREATE_CLIPPING)) {
    startClipSelection();
    return;
  }

  // Handle short power button press for footnotes
  if ((!endOfBookMenuOpen && mappedInput.homeButtonAction() == HomeButtonAction::Footnotes) ||
      (SETTINGS.shortPwrBtn == CrossPointSettings::SHORT_PWRBTN::FOOTNOTES && mappedInput.wasPowerSingleClick() &&
       !gpio.wasReleased(HalGPIO::BTN_DOWN)) ||
      (!endOfBookMenuOpen && mappedInput.sideActionFired(CrossPointSettings::SIDE_BTN_FOOTNOTES))) {
    // Inside a footnote the click is REPURPOSED: instead of opening the panel again it jumps back
    // to the reference it was read from. That repurposing is the whole of what
    // pwrBtnFootnoteBack ("Quick-return from footnotes") names, so it is what the setting gates --
    // switched off, the click keeps one meaning everywhere and opens the panel, and Back (handled
    // above) remains the way out of a footnote.
    if (footnoteDepth > 0 && SETTINGS.pwrBtnFootnoteBack) {
      restoreSavedPosition();
    } else {
      openFootnotesPanel();
    }
    return;
  }

  // Manual turns can't outrun the panel, so the guard below refuses to start a
  // turn while a render is in flight or inside a short post-turn gap. But the
  // press itself shouldn't be lost: it's latched into pendingManualTurn and
  // executed here, on the first idle tick after the guard clears.
  constexpr unsigned long kMinManualTurnGapMs = 200;
  // A vertical chapter build holds the RenderLock for its whole duration (seconds), so the guard
  // below would latch every press for that entire window and replay it only once the build ends.
  // That shadowed the build's own mid-build page-request path -- reachable in principle from
  // pageTurn(), but unreachable in practice for a button press, which is the only way a reader
  // turns a page. Let presses through while a build runs; pageTurn() routes them to the build,
  // which serves each page as it is laid out.
  const bool buildServingTurns = verticalBuildInProgress_.load(std::memory_order_relaxed);
  const bool turnGuardActive =
      !buildServingTurns && (RenderLock::peek() || (millis() - lastPageTurnTime) < kMinManualTurnGapMs);
  if (pendingManualTurn != 0 && !turnGuardActive) {
    if (!section && !verticalSection) {
      // The section was dropped after the latch (re-layout, build failure,
      // bookmark jump): the queued turn no longer names a page. Both kinds must be
      // tested -- a vertical book leaves `section` null always, so testing it alone
      // discarded EVERY latched turn in vertical mode, which is every turn pressed
      // while a render (or the chapter index that runs in its tail) was in flight.
      pendingManualTurn = 0;
      return;
    }
    const bool forward = pendingManualTurn > 0;
    pendingManualTurn = 0;
    const bool succeeded = pageTurn(forward);
    notePageTurn(forward, succeeded);
    if (succeeded && pendingManualTurnTouch) haptic_feedback::touchAction();
    pendingManualTurnTouch = false;
    return;
  }

  // Handle short power button press for word lookup
  if (mappedInput.wasPowerAction(CrossPointSettings::SHORT_PWRBTN::WORD_LOOKUP) ||
      ReaderUtils::wordLookupSideToggle(mappedInput)) {
    openDictionaryWordSelect(/*pageOnScreen=*/true);
    return;
  }

  auto [prevTriggered, nextTriggered, fromTilt] = ReaderUtils::detectPageTurn(mappedInput, useReversedPageTurn());
  prevTriggered = prevTriggered || touch.prev;
  nextTriggered = nextTriggered || touch.next;
  if (!prevTriggered && !nextTriggered) {
    return;
  }

  // At end of the book with no suggestion menu, forward button goes home and back
  // button returns to last page
  if (handleEndOfBookPageTurn(prevTriggered, nextTriggered)) return;

  if (gpio.wasReleased(HalGPIO::BTN_POWER) && gpio.wasReleased(HalGPIO::BTN_DOWN)) {
    return;
  }

  const unsigned long heldMs = (touch.prev || touch.next) ? touch.heldMs : mappedInput.getHeldTime();
  const bool longPress = !fromTilt && heldMs >= ReaderUtils::SKIP_HOLD_MS;
  if (longPress && SETTINGS.longPressButtonBehavior == SETTINGS.CHAPTER_SKIP) {
    const int curPage = shownPage(0);
    // Holding Prev on the book's first page goes nowhere and must not replace a useful origin.
    if (nextTriggered || ((section || verticalSection) && curPage > 0) || currentSpineIndex > 0) {
      rememberJumpOrigin();
    }
    if (!nextTriggered && (section || verticalSection) && curPage > 0) {
      if (verticalSection)
        verticalSection->currentPage = 0;
      else
        section->currentPage = 0;
      requestUpdate();
      return;
    }

    // We don't want to delete the section mid-render, so grab the semaphore
    {
      RenderLock lock(*this);
      nextPageNumber = 0;
      if (nextTriggered) {
        currentSpineIndex++;
      } else if (currentSpineIndex > 0) {
        currentSpineIndex--;
      }
      section.reset();
      dropVerticalSection();
    }
    // A skip is navigation, not reading: it never counts toward session dwell.
    notePageTurn(false, true);
    if (touch.prev || touch.next) haptic_feedback::touchAction(true);
    requestUpdate();
    return;
  }

  if (longPress && SETTINGS.longPressButtonBehavior == SETTINGS.ORIENTATION_CHANGE) {
    const uint8_t newOrientation =
        nextTriggered ? (SETTINGS.orientation - 1 + SETTINGS.ORIENTATION_COUNT) % SETTINGS.ORIENTATION_COUNT
                      : (SETTINGS.orientation + 1) % SETTINGS.ORIENTATION_COUNT;
    applyOrientation(newOrientation);
    if (touch.prev || touch.next) haptic_feedback::touchAction(true);
    requestUpdate();
    return;
  }

  // No current section, attempt to rerender the book
  if (!section && !verticalSection) {
    requestUpdate();
    return;
  }

  // Refuse to START a turn while a render is in flight, OR within a short window
  // of the last turn. render() runs on its own task (renderTaskLoop) concurrently
  // with input; a slow AA/image page display lags behind fast taps, and a second
  // turn firing before the first commits its differential baseline writes the
  // panel twice -> two overlapping page segments. RenderLock::peek() catches a
  // render that has already taken the lock (mirrors the automatic-turn guard),
  // but there is a brief window between requesting a turn and the render task
  // acquiring the lock where peek() is still false — a mashed second tap slips
  // through there, which is what still triggered after slow image pages. The
  // lastPageTurnTime gap bridges that startup latency; after it, peek() takes
  // over for the rest of the (variable-length) render. The press is latched, not
  // dropped: the consume block above runs it on the first idle tick, so one
  // eager tap during a slow render still turns the page. Latching (assign, not
  // increment) means mashing collapses to a single queued turn.
  if (turnGuardActive) {
    pendingManualTurn = prevTriggered ? -1 : 1;
    pendingManualTurnTouch = touch.prev || touch.next;
    return;
  }

  const bool succeeded = pageTurn(!prevTriggered);
  notePageTurn(!prevTriggered, succeeded);
  if (succeeded && (touch.prev || touch.next)) haptic_feedback::touchAction();
}

// Translate an absolute percent into a spine index plus a normalized position
// within that spine so we can jump after the section is loaded.
void EpubReaderActivity::jumpToPercent(int percent) {
  if (!epub) {
    return;
  }

  const size_t bookSize = epub->getBookSize();
  if (bookSize == 0) {
    return;
  }

  // Normalize input to 0-100 to avoid invalid jumps.
  percent = clampPercent(percent);
  rememberJumpOrigin();

  // Page-based jump matching the displayed page-based progress: percent -> absolute page
  // index -> containing spine + fraction within it.
  updateChapterPageSpan(lastViewportWidth, lastViewportHeight);
  if (bookPagesTotal > 0 && !spinePagesEffective.empty()) {
    const int targetPage = std::clamp((percent * bookPagesTotal + 50) / 100, 1, bookPagesTotal);
    int acc = 0;
    int targetSpine = static_cast<int>(spinePagesEffective.size()) - 1;
    int pageInSpine = spinePagesEffective.back();
    for (size_t i = 0; i < spinePagesEffective.size(); i++) {
      if (targetPage <= acc + spinePagesEffective[i]) {
        targetSpine = static_cast<int>(i);
        pageInSpine = targetPage - acc;
        break;
      }
      acc += spinePagesEffective[i];
    }
    // Fraction within the spine; the real page resolves after the section loads (estimated
    // counts may differ slightly from the built section's).
    pendingSpineProgress =
        (spinePagesEffective[targetSpine] > 0)
            ? static_cast<float>(pageInSpine - 1) / static_cast<float>(spinePagesEffective[targetSpine])
            : 0.0f;
    pendingSpineProgress = std::clamp(pendingSpineProgress, 0.0f, 1.0f);
    RenderLock lock(*this);
    currentSpineIndex = targetSpine;
    nextPageNumber = 0;
    pendingPercentJump = true;
    section.reset();
    dropVerticalSection();
    return;
  }

  // Fallback (no page model yet): convert percent into a byte-like absolute position across the spine sizes.
  // Use an overflow-safe computation: (bookSize / 100) * percent + (bookSize % 100) * percent / 100
  size_t targetSize =
      (bookSize / 100) * static_cast<size_t>(percent) + (bookSize % 100) * static_cast<size_t>(percent) / 100;
  if (percent >= 100) {
    // Ensure the final percent lands inside the last spine item.
    targetSize = bookSize - 1;
  }

  const int spineCount = epub->getSpineItemsCount();
  if (spineCount == 0) {
    return;
  }

  int targetSpineIndex = spineCount - 1;
  size_t prevCumulative = 0;

  const int found = epub->getSpineIndexForSize(targetSize);
  if (found >= 0) {
    targetSpineIndex = found;
    prevCumulative = (found > 0) ? epub->getCumulativeSpineItemSize(found - 1) : 0;
  }

  const size_t cumulative = epub->getCumulativeSpineItemSize(targetSpineIndex);
  const size_t spineSize = (cumulative > prevCumulative) ? (cumulative - prevCumulative) : 0;
  // Store a normalized position within the spine so it can be applied once loaded.
  pendingSpineProgress =
      (spineSize == 0) ? 0.0f : static_cast<float>(targetSize - prevCumulative) / static_cast<float>(spineSize);
  if (pendingSpineProgress < 0.0f) {
    pendingSpineProgress = 0.0f;
  } else if (pendingSpineProgress > 1.0f) {
    pendingSpineProgress = 1.0f;
  }

  // Reset state so render() reloads and repositions on the target spine.
  {
    RenderLock lock(*this);
    clearDeferredReposition();
    currentSpineIndex = targetSpineIndex;
    nextPageNumber = 0;
    pendingPercentJump = true;
    section.reset();
    dropVerticalSection();
  }
}

void EpubReaderActivity::openReaderMenu() {
  requestVerticalBuildNotice();
  pendingManualTurn = 0;
  if (usesToolbarMenu()) {
    // Reached from a child activity's result handler (footnotes, bookmarks,
    // go-to-percent... cancelled back to the menu), so the framebuffer holds
    // that screen, not the page: re-render the page and let renderBook() put
    // the toolbar on top. The in-reader fast path is openOverlay().
    // Build the toolbar before committing to it: a low heap here is routine (the
    // first visit to a page with an image has just spent tens of KB extracting and
    // decoding it), and leaving overlay set with no toolbar would draw nothing.
    if (!toolbarUi) {
      toolbarUi = makeUniqueNoThrow<ReaderToolbarUi>(renderer);
      if (!toolbarUi) {
        LOG_ERR("ERS", "OOM: reader toolbar, staying on the page");
        return;
      }
    }
    overlay = Overlay::Toolbar;
    focusedTool = 0;
    panelHoldJumped = false;
    panelCursorShown = !mappedInput.hasTouch();
    toolbarUi->begin();
    discardOverlayPage();
    requestUpdate();
    return;
  }
  const auto span = sectionPageSpan();
  const int sectionPage = span.page;
  const int sectionPageCount = span.count;
  // The menu header shows the same ToC-chapter-wide numbering and page-based book
  // progress as the status bar.
  updateChapterPageSpan(lastViewportWidth, lastViewportHeight);
  float bookProgress = 0.0f;
  if (bookPagesTotal > 0) {
    bookProgress = 100.0f * static_cast<float>(bookPagesBefore + sectionPage) / static_cast<float>(bookPagesTotal);
  } else if (epub->getBookSize() > 0 && (section || verticalSection) && sectionPageCount > 0) {
    const float chapterProgress = static_cast<float>(sectionPage - 1) / static_cast<float>(sectionPageCount);
    bookProgress = epub->calculateProgress(currentSpineIndex, chapterProgress) * 100.0f;
  }
  const int currentPage = chapterPagesBefore + sectionPage;
  const int totalPages = std::max(chapterPagesTotal, currentPage);
  const int bookProgressPercent = clampPercent(static_cast<int>(bookProgress + 0.5f));
  // Word Lookup is about the text's language, not its layout direction, so it must not be
  // gated by verticalOverride==0 (explicitly reading a Japanese book horizontally shouldn't
  // hide the dictionary) -- but a book whose EPUB metadata doesn't declare a CJK language
  // should still get it if the user has explicitly forced vertical mode on for it, since
  // that's the same signal useVerticalText() already treats as sufficient evidence of
  // Japanese content. Previously this used isJapaneseBook() alone, so a mis-tagged EPUB with
  // vertical text manually forced on would render vertically but never show Word Lookup at all.
  const bool isCjkContent = isCjkBook() || verticalOverride == 1;
  const bool hasWordLookup = isCjkContent && (verticalSection || section) && DictIndex::isAvailable();
  bool hasPageText = false;
  if (verticalSection) {
    // getPage() faults the page into the section's SINGLE shared page slot -- the same slot the
    // render task re-faults from render()'s prewarm and image-warm tail, which runs for seconds
    // while holding the render mutex. Faulting it from this (main) task unlocked runs
    // readPage() on one std::vector<VerticalGlyph> from two tasks: clear() in one while the
    // other is mid-push_back frees the buffer under it, and the damage detonates on the NEXT
    // clear() as a free() of a non-heap pointer (crash report: heap_caps_free assert inside
    // getPage -> ~basic_string). The lock must also span every use of the returned pointer.
    RenderLock lock(*this);
    const VerticalPage* page = verticalSection->getPage();
    hasPageText = page && !PageTextExtractor::fromVerticalPage(*page).empty();
  } else if (section && section->currentPage >= 0 && section->currentPage < section->pageCount) {
    hasPageText = !section->getTextFromSectionFile().empty();
  }
  refreshSectionFootnotesIfBuilt();
  char jumpBackTarget[8];
  formatJumpBackTarget(jumpBackTarget, sizeof(jumpBackTarget));
  startActivityForResult(
      std::make_unique<EpubReaderMenuActivity>(
          renderer, mappedInput, epub->getTitle(), currentPage, totalPages, bookProgressPercent, SETTINGS.orientation,
          !sectionFootnotes.empty() || !currentPageFootnotes.empty(), !cachedBookmarks.empty(), hasWordLookup,
          useVerticalText(), useFurigana(), hasPageText, /*imageReaderMinimal=*/false, /*mangaMode=*/false,
          /*hideGenericLookup=*/hideGenericLookup(), /*showPanelsOnlyToggle=*/false, /*panelsOnlyEnabled=*/false,
          /*scrubOnEnter=*/shownPageHasImages_, CLIPPINGS.hasClippings(), jumpOrigin ? jumpBackTarget : nullptr,
          recentPageLabels()),
      [this](const ActivityResult& result) {
        const auto& menu = std::get<MenuResult>(result.data);
        applyOrientation(menu.orientation);
        toggleAutoPageTurn(menu.pageTurnOption);
        applyLanguageOverride(menu.languageOverride);
        applyVerticalFuriganaOverride(menu.verticalOverride, menu.furiganaOverride);
        if (!result.isCancelled) {
          pendingRecentPageIndex = menu.recentPageIndex;
          onReaderMenuConfirm(static_cast<EpubReaderMenuActivity::MenuAction>(menu.action));
        }
        requestUpdate();
      });
}

// Shared by the reader menu's own result (menu.verticalOverride/furiganaOverride, always the
// unchanged state it was opened with) and the toolbar panels. -1 means "unset/no book context
// for this toggle" and is a no-op; each override only applies, and only resets the section, when
// it actually differs from the book's current effective state.
void EpubReaderActivity::applyVerticalFuriganaOverride(const int8_t verticalOverrideIn,
                                                       const int8_t furiganaOverrideIn) {
  if (verticalOverrideIn >= 0 && verticalOverrideIn != (useVerticalText() ? 1 : 0)) {
    // Choosing what the global setting would pick clears the book's own choice, so a toggle and
    // back returns the book to Automatic.
    const bool matchesGlobal = isCjkBook() && verticalOverrideIn == (globalVerticalText() ? 1 : 0);
    verticalOverride = matchesGlobal ? int8_t{-1} : verticalOverrideIn;
    dropSectionsKeepingPosition();
    // Forcing vertical text on a non-CJK book is the same signal the book's script covers at
    // open: the companion font follows it.
    sdFontSystem.setCjkFallbackNeeded(renderer, fontScript());
    syncBookFonts();
  }
  if (furiganaOverrideIn >= 0 && furiganaOverrideIn != (useFurigana() ? 1 : 0)) {
    furiganaOverride = furiganaOverrideIn;
  }
}

void EpubReaderActivity::rememberTextProfile() {
  verticalModeBefore_ = profileVerticalMode();
  furiganaBefore_ = SETTINGS.furigana;
  furiganaSizeBefore_ = SETTINGS.furiganaSize;
  textProfileVisitOpen_ = true;
}

void EpubReaderActivity::followTextProfileChanges() {
  if (!textProfileVisitOpen_) return;
  textProfileVisitOpen_ = false;
  RenderLock lock(*this);  // the render task reads both overrides
  if (profileVerticalMode() != verticalModeBefore_) verticalOverride = -1;
  if (SETTINGS.furigana != furiganaBefore_) furiganaOverride = -1;
  if (SETTINGS.furiganaSize != furiganaSizeBefore_) furiganaSizeOverride = -1;
}

void EpubReaderActivity::dropSectionsKeepingPosition() {
  // Every other section reset in this file takes the render lock: the render task can
  // still be inside its (multi-second, section-touching) warm tail when this result
  // lands, and freeing the section under it is a use-after-free.
  RenderLock lock(*this);
  // Already dropped: the position recorded then is still the one to restore.
  if (!section && !verticalSection) return;
  // Carry the reading position across the mode change; the rebuild on the other side has
  // nothing else to resume from. A page NUMBER does not survive: the two modes paginate the
  // same chapter differently. Two things that do are recorded here, in order of preference:
  //   - the content offset, an exact anchor, since both layouts count source positions
  //     identically (VerticalPage::visibleTextOffset);
  //   - page + chapter total, whose ratio the rebuild remaps proportionally when no offset
  //     can be read (vertical: the cachedChapterTotalPageCount block in render();
  //     horizontal: applyDeferredReposition()).
  cachedVisibleTextOffset.reset();
  if (verticalSection) {
    cachedSpineIndex = currentSpineIndex;
    nextPageNumber = verticalSection->currentPage;
    cachedChapterTotalPageCount = verticalSection->pageCount;
    cachedVisibleTextOffset = visibleOffsetForPage(verticalSection->currentPage);
  } else if (section) {
    cachedSpineIndex = currentSpineIndex;
    nextPageNumber = section->currentPage;
    // estimatedTotalPages(), not pageCount: mid-build the watermark sits barely ahead of
    // currentPage, so the ratio would be ~1.0 and land the reader at the chapter's end.
    cachedChapterTotalPageCount = section->estimatedTotalPages();
    cachedVisibleTextOffset = visibleOffsetForPage(section->currentPage);
  }
  section.reset();
  dropVerticalSection();
}

void EpubReaderActivity::applyLanguageOverride(const int8_t choice) {
  if (choice < 0 || choice >= cjk::LANGUAGE_CHOICE_COUNT || choice == static_cast<int8_t>(languageOverride)) return;
  // Held across the section drop and the process-wide switches below (punctuation mode,
  // dictionary folder), so no render builds the new section with the old mode in between.
  RenderLock lock(*this);
  languageOverride = static_cast<uint8_t>(choice);
  saveLanguageChoice();
  // The language decides direction, line breaking, dictionary folder and font, so the layout is
  // rebuilt. Cached vertical layouts bake the punctuation mode and quote forms in and are keyed by
  // font and viewport only, so a Japanese cache would serve the book now read as Chinese.
  dropSectionsKeepingPosition();
  Storage.removeDir((epub->getCachePath() + "/vsections").c_str());
  applyLanguageState();
  LOG_INF("ERS", "Book language override: %u -> %s", languageOverride, effectiveLanguage().c_str());
}

void EpubReaderActivity::applyLanguageState() {
  // The book's language picks its dictionaries: index the new ones, not the old.
  dictIndexer_.reset();
  dictIndexFolders_.clear();
  dictIndexNext_ = 0;
  dictIndexListed_ = false;
  refreshBookScript();
  // A forced-vertical flag left over from a different language no longer applies.
  if (verticalOverride == 1 && !isCjkBook()) {
    LOG_INF("ERS", "Clearing forced-vertical flag on a non-CJK book");
    verticalOverride = -1;
  }
  // CJK books (or forced vertical text) need the proper-size companion font; plain Latin books
  // must not pay its SD load / RAM (user-reported).
  sdFontSystem.setCjkFallbackNeeded(renderer, fontScript());
  syncBookFonts();
  // Word lookup reads the converted dictionary of the book's language, and traditional Chinese
  // sets its vertical punctuation differently from Japanese. Both are process-wide and decided
  // here, before any layout or lookup runs.
  DictIndex::setLanguageFolder(DictIndex::installedFolderFor(cjk::dictFolderFor(effectiveLanguage(), fontScript())));
  Kinsoku::setCentredPunctuation(bookScript() == CjkScript::TraditionalChinese);
}

namespace {
// Print sink for the language sniff: feeds the sample and stops the stream once it has enough.
class SniffSink : public Print {
 public:
  cjk::ScriptSniff sniff;
  size_t fed = 0;
  // A Latin chapter never reaches enough(): cap what one item costs instead of inflating it whole.
  static constexpr size_t kMaxBytesPerItem = 24 * 1024;
  size_t write(const uint8_t b) override { return write(&b, 1); }
  size_t write(const uint8_t* buffer, const size_t size) override {
    if (sniff.enough() || fed >= kMaxBytesPerItem) return 0;  // a short write ends the stream (allowEarlyStop)
    sniff.feed(buffer, size);
    fed += size;
    return size;
  }
};
}  // namespace

void EpubReaderActivity::sniffLanguageIfNeeded() {
  if (!epub || languageOverride != cjk::LANG_AUTO || detectedLanguage != 0) return;
  // The tag is enough -- unless it is Chinese without a script, where it is only a default, or
  // Hong Kong Chinese, which may be Cantonese.
  if (cjk::scriptForLanguage(epub->getLanguage()) != CjkScript::None &&
      !cjk::isUnscriptedChinese(epub->getLanguage()) && !cjk::isHongKongChinese(epub->getLanguage())) {
    return;
  }
  const int spineCount = epub->getSpineItemsCount();
  if (currentSpineIndex < 0 || currentSpineIndex >= spineCount) return;
  // The sink is ~50 bytes; the stream reads an item in 1KB chunks and stops after a few hundred
  // CJK characters or 24 KB. Up to three items are read, each judged on its own: an English
  // copyright page ahead of the first chapter must not outvote the chapter, and a cover page
  // with no text decides nothing. The first CJK verdict wins; Latin is settled only when every
  // item that held text was Latin and at least one did. Nothing is written down otherwise (a
  // failed read, a book of images), so the next open looks again.
  auto sink = makeUniqueNoThrow<SniffSink>();
  if (!sink) return;
  constexpr uint32_t kTextEnoughToJudge = 300;  // letters and CJK characters
  CjkScript found = CjkScript::None;
  int itemsWithText = 0;
  int latinItems = 0;
  for (int spine = currentSpineIndex; spine < spineCount && spine < currentSpineIndex + 3; spine++) {
    sink->sniff = cjk::ScriptSniff{};
    sink->fed = 0;
    epub->readItemContentsToStream(epub->getSpineItem(spine).href, *sink, 1024, /*allowEarlyStop=*/true);
    const cjk::ScriptSniff& sn = sink->sniff;
    found = sn.verdict();
    if (found != CjkScript::None) break;
    if (sn.han + sn.kana + sn.latin >= kTextEnoughToJudge) {
      itemsWithText++;
      latinItems++;
    }
  }
  const cjk::ScriptSniff& sn = sink->sniff;
  const bool judged = found != CjkScript::None || (latinItems > 0 && latinItems == itemsWithText);
  switch (found) {
    case CjkScript::Japanese:
      detectedLanguage = cjk::LANG_JA;
      break;
    case CjkScript::SimplifiedChinese:
      // Cantonese particles decide it before the script does: a short sample may hold none of
      // the traditional-only characters the script count looks for.
      detectedLanguage = sn.isCantonese() ? cjk::LANG_YUE : cjk::LANG_ZH_HANS;
      break;
    case CjkScript::TraditionalChinese:
      detectedLanguage = sn.isCantonese() ? cjk::LANG_YUE : cjk::LANG_ZH_HANT;
      break;
    default:
      detectedLanguage = LANGUAGE_SNIFFED_NONE;
      break;
  }
  LOG_INF("ERS", "Language sniff: tag '%s' -> %u (han %u kana %u latin %u%s)", epub->getLanguage().c_str(),
          detectedLanguage, sn.han, sn.kana, sn.latin, judged ? "" : ", not saved");
  if (judged) saveLanguageChoice();
}

std::string EpubReaderActivity::effectiveLanguage() const {
  if (const char* forced = cjk::languageTagForChoice(languageOverride)) return forced;
  if (!epub) return {};
  const std::string& tag = epub->getLanguage();
  if (cjk::isUnscriptedChinese(tag)) {
    // Plain "zh": the text decides between the two scripts; anything else it found (a page of
    // English front matter) leaves the tag's own default standing.
    return detectedLanguage == cjk::LANG_ZH_HANT || detectedLanguage == cjk::LANG_YUE
               ? cjk::languageTagForChoice(detectedLanguage)
               : tag;
  }
  if (cjk::isHongKongChinese(tag) && detectedLanguage == cjk::LANG_YUE) return "yue";
  if (cjk::scriptForLanguage(tag) != CjkScript::None) return tag;
  if (const char* sniffed = cjk::languageTagForChoice(detectedLanguage)) return sniffed;
  return tag;
}

// language.bin beside progress.bin: [0] the user's Book Language choice, [1] the sniff result,
// [2] the sniff's version. Separate from progress.bin, whose layout other readers of it depend on.
// A sniff result from an older version is dropped so the book is judged again (it could not
// tell Cantonese); the user's own choice is kept.
namespace {
constexpr uint8_t kLanguageSniffVersion = 1;
}

void EpubReaderActivity::loadLanguageChoice() {
  languageOverride = cjk::LANG_AUTO;
  detectedLanguage = 0;
  if (!epub) return;
  HalFile f;
  if (!Storage.openFileForRead("ERS", (epub->getCachePath() + "/language.bin").c_str(), f)) return;
  uint8_t data[3] = {0, 0, 0};
  const int n = f.read(data, sizeof(data));
  if (n < 1) return;
  if (data[0] < cjk::LANGUAGE_CHOICE_COUNT) languageOverride = data[0];
  if (n < 3 || data[2] != kLanguageSniffVersion) return;
  if (data[1] < cjk::LANGUAGE_CHOICE_COUNT || data[1] == LANGUAGE_SNIFFED_NONE) detectedLanguage = data[1];
}

void EpubReaderActivity::saveLanguageChoice() const {
  if (!epub) return;
  HalFile f;
  if (!Storage.openFileForWrite("ERS", (epub->getCachePath() + "/language.bin").c_str(), f)) {
    LOG_ERR("ERS", "Cannot save language choice");
    return;
  }
  const uint8_t data[3] = {languageOverride, detectedLanguage, kLanguageSniffVersion};
  f.write(data, sizeof(data));
}

void EpubReaderActivity::applyProgressChange(const ProgressChangeResult& sync) {
  rememberJumpOrigin();
  // Preferred path: a bookmark carrying an exact content offset. It is immune to
  // re-pagination, so resolve by content instead of trusting a page number saved under
  // possibly-different settings.
  if (sync.hasVisibleTextOffset && sync.spineIndex >= 0 && sync.spineIndex < epub->getSpineItemsCount()) {
    RenderLock lock(*this);
    clearDeferredReposition();
    if (useVerticalText()) {
      if (verticalSection && currentSpineIndex == sync.spineIndex) {
        const auto page = verticalSection->getPageForVisibleTextOffset(sync.visibleTextOffset);
        verticalSection->currentPage = page.value_or(std::max(0, sync.page));
      } else {
        // Another chapter: the vertical load resolves the offset as it does a saved position.
        currentSpineIndex = sync.spineIndex;
        cachedSpineIndex = sync.spineIndex;
        cachedVisibleTextOffset = sync.visibleTextOffset;
        cachedChapterTotalPageCount = sync.totalPages;
        nextPageNumber = std::max(0, sync.page);  // hint until the offset resolves
        section.reset();
        dropVerticalSection();
      }
      requestUpdate();
      return;
    }
    if (section && currentSpineIndex == sync.spineIndex) {
      // Already in this chapter and laid out: resolve straight away, no reload.
      const auto page = section->getPageForVisibleTextOffset(sync.visibleTextOffset);
      section->currentPage = page.value_or(std::max(0, sync.page));
    } else {
      // Different chapter: reload and let render() build to the offset before drawing.
      currentSpineIndex = sync.spineIndex;
      pendingOffsetJump = sync.visibleTextOffset;
      nextPageNumber = std::max(0, sync.page);  // hint until the offset resolves
      section.reset();
    }
    requestUpdate();
    return;
  }

  int targetSpineIndex = sync.spineIndex;
  int targetPage = sync.page;
  const int activeTotalPages = chapterPageTotal(0);
  const bool cachedPageMatchesActiveSection = (section || verticalSection) && sync.totalPages > 0 &&
                                              currentSpineIndex == sync.spineIndex && sync.page >= 0 &&
                                              sync.page < sync.totalPages && activeTotalPages == sync.totalPages;

  if (!cachedPageMatchesActiveSection && sync.hasSavedProgress) {
    const int totalPages = activeTotalPages > 0 ? activeTotalPages : cachedChapterTotalPageCount;
    CrossPointPosition fallback =
        ProgressMapper::toCrossPoint(epub, {sync.xpath, sync.percentage}, renderer, currentSpineIndex, totalPages);
    targetSpineIndex = fallback.spineIndex;
    targetPage = fallback.pageNumber;
  }

  // Any explicit selection supersedes the session-start resume/reflow anchor,
  // including a selection that is already active.
  RenderLock lock(*this);
  clearDeferredReposition();

  if (currentSpineIndex != targetSpineIndex) {
    currentSpineIndex = targetSpineIndex;
    nextPageNumber = targetPage;
    section.reset();
    dropVerticalSection();
  } else if (verticalSection && verticalSection->currentPage != targetPage) {
    RenderLock lock(*this);
    // A page saved under another layout can be past this chapter's end. A still-building
    // section lays out the rest on demand; a finished one must clamp.
    const int lastPage = verticalSection->isBuilding() ? targetPage : verticalSection->pageCount - 1;
    verticalSection->currentPage = std::max(0, std::min(targetPage, lastPage));
  } else if (section && section->currentPage != targetPage) {
    const int lastPage = section->isBuilding() ? targetPage : section->pageCount - 1;
    section->currentPage = std::max(0, std::min(targetPage, lastPage));
  } else if (!section && !verticalSection) {
    nextPageNumber = targetPage;
  }
  requestUpdate();
}

void EpubReaderActivity::onReaderMenuConfirm(EpubReaderMenuActivity::MenuAction action) {
  // Menu-launched sub-screens return one level to the reader menu when
  // cancelled (Back button or back gesture, identical on touch and button
  // devices), instead of dropping to the reading surface. Home-gesture exits
  // never run these handlers (ActivityManager replaces the stack), so they
  // cannot re-open the menu.
  auto progressChangeResultHandler = [this](const ActivityResult& result) {
    loadCachedBookmarks();
    if (result.isCancelled) {
      openReaderMenu();
    } else {
      const auto& sync = std::get<ProgressChangeResult>(result.data);

      applyProgressChange(sync);
    }
  };

  switch (action) {
    case EpubReaderMenuActivity::MenuAction::READER_SETTINGS: {
      // Free the layout before the settings screens allocate; the next render reloads or rebuilds
      // it. Toolbar style only: the list menu reopens before that render and needs the section.
      if (usesToolbarMenu()) dropSectionsKeepingPosition();
      // Push settings opened on the Reader tab; Back pops straight back into the book. Font or
      // margin changes are picked up on return: the SD font system reloads to the new selection
      // and the next render's section-cache parameter check rebuilds the layout if needed.
      // Book Language comes back in a MenuResult, read via get_if since ReaderSettingsActivity
      // sets none when it showed no such row.
      auto readerSettings = std::make_unique<ReaderSettingsActivity>(
          renderer, mappedInput, /*initialCategory=*/1,
          /*finishOnBack=*/true, bookScript(), effectiveLanguage(),
          /*mangaMode=*/false,
          /*hideMangaOnlySettings=*/true, StrId::STR_NONE_OPT, static_cast<int8_t>(languageOverride));
      readerSettings->setBookTextProfile(bookTextProfile_);
      readerSettings->setBookLayout(useVerticalText(), epub->pageProgressionRtl());
      readerSettings->setHyphenationPack(hyphpacks::packFor(epub->getLanguage()), epub->getPath());
      rememberTextProfile();
      startActivityForResult(std::move(readerSettings), [this](const ActivityResult& result) {
        // Before Book Language, which can switch the book to another script and profile.
        followTextProfileChanges();
        if (const auto* menu = std::get_if<MenuResult>(&result.data)) {
          applyLanguageOverride(menu->languageOverride);
        }
        // A Tategaki/Zhipai change applies to the open book unless it has its own choice.
        if ((section || verticalSection) && useVerticalText() != (verticalSection != nullptr)) {
          dropSectionsKeepingPosition();
        }
        sdFontSystem.ensureLoaded(renderer);
        sdFontSystem.setCjkFallbackNeeded(renderer, fontScript());
        syncBookFonts();
        // Reading Orientation now only changes via this screen (removed from the reader's
        // own quick menu, which used to apply it straight from the popup via
        // applyOrientation(menu.orientation)): pick up a change the same way onEnter()
        // does, or it would silently wait for the book's next full open to take effect.
        ReaderUtils::applyOrientation(renderer, SETTINGS.orientation);
        // Return to the reader MENU (where the user came from), not the page. The list menu
        // is built before the next render and reads the section, so after a switch from the
        // toolbar style dropped it, go back to the page instead.
        if (!usesToolbarMenu() && !section && !verticalSection) {
          requestUpdate();
          return;
        }
        openReaderMenu();
      });
      break;
    }
    case EpubReaderMenuActivity::MenuAction::SELECT_CHAPTER: {
      const int tocIdx = currentTocIndex();
      // Release the section while the chapter list is up (mirrors the
      // TEXT_SETTINGS path): picking a chapter resets it anyway, and its
      // tens-of-KB footprint is the difference between the chapter list
      // holding its CJK glyph arena (RAM-only repaints) and re-reading
      // glyphs from SD on every row step. Cancel restores via the same
      // cached-position rebuild TEXT_SETTINGS uses.
      {
        RenderLock lock;
        if (section) {
          rememberCurrentContentOffset();
          cachedSpineIndex = currentSpineIndex;
          cachedChapterTotalPageCount = section->pageCount;
          nextPageNumber = section->currentPage;
        }
        section.reset();
      }
      startActivityForResult(std::make_unique<ChapterListActivity>(renderer, mappedInput,
                                                                   std::make_unique<EpubChapterSource>(epub, tocIdx)),
                             [this](const ActivityResult& result) {
                               if (result.isCancelled) {
                                 openReaderMenu();
                                 return;
                               }
                               const auto& chapterResult = std::get<ChapterResult>(result.data);
                               rememberJumpOrigin();
                               RenderLock lock(*this);

                               clearDeferredReposition();
                               currentSpineIndex = chapterResult.spineIndex;

                               // If anchor is not empty, it will be used later to calculate the page number.
                               pendingAnchor = chapterResult.anchor;

                               // Otherwise page 0 will be used.
                               nextPageNumber = 0;

                               section.reset();
                               dropVerticalSection();
                             });
      break;
    }
    case EpubReaderMenuActivity::MenuAction::FOOTNOTES: {
      // The menu is still in the framebuffer; the panel floats over the page, so it opens once
      // render() has put the page back.
      openPanelAfterRender(PanelAfterRender::Footnotes);
      break;
    }
    case EpubReaderMenuActivity::MenuAction::BLUETOOTH:
    case EpubReaderMenuActivity::MenuAction::NIGHT_MODE:
      // Handled in-place by EpubReaderMenuActivity so its On/Off value updates
      // without closing the menu.
      break;
    case EpubReaderMenuActivity::MenuAction::FRONTLIGHT:
      // Handled in-place by EpubReaderMenuActivity using the live frontlight HAL.
      break;
    case EpubReaderMenuActivity::MenuAction::GO_TO_PERCENT: {
      const int initialPercent = bookPercentFor(chapterPosition());
      startActivityForResult(std::make_unique<EpubReaderPercentSelectionActivity>(renderer, mappedInput, initialPercent,
                                                                                  /*scrubOnEnter=*/shownPageHasImages_),
                             [this](const ActivityResult& result) {
                               if (result.isCancelled) {
                                 openReaderMenu();
                               } else {
                                 jumpToPercent(std::get<PercentResult>(result.data).percent);
                               }
                             });
      break;
    }
    case EpubReaderMenuActivity::MenuAction::DICTIONARY: {
      // The menu was the last thing drawn, so the panel has to paint the page itself.
      openDictionaryWordSelect(/*pageOnScreen=*/false);
      break;
    }
    case EpubReaderMenuActivity::MenuAction::DISPLAY_QR: {
      std::string pageText;
      if (verticalSection) {
        RenderLock lock(*this);  // shared page slot -- see openReaderMenu()
        const VerticalPage* page = verticalSection->getPage();
        if (page) {
          pageText = PageTextExtractor::fromVerticalPage(*page);
        }
      } else if (section && section->currentPage >= 0 && section->currentPage < section->pageCount) {
        pageText = section->getTextFromSectionFile();
      }
      if (!pageText.empty()) {
        startActivityForResult(std::make_unique<QrDisplayActivity>(renderer, mappedInput, pageText),
                               [this](const ActivityResult& result) {});
        break;
      }
      // If no text (e.g. an image-only page) or page loading failed, just close menu
      requestUpdate();
      break;
    }
    case EpubReaderMenuActivity::MenuAction::GO_HOME: {
      onGoHome();
      return;
    }
    case EpubReaderMenuActivity::MenuAction::DELETE_CACHE: {
      {
        RenderLock lock(*this);
        if (epub && (section || verticalSection)) {
          // The progress file lives in the cache being cleared, so it is written afterwards; its
          // content offset is read first, while the chapter is still loaded, so the book reopens on
          // the same text however the rebuilt cache lays it out.
          const int spine = currentSpineIndex;
          const int page = shownPage(0);
          const int total = chapterPageTotal(0);
          const auto offset = visibleOffsetForPage(page);
          const auto percent = static_cast<uint8_t>(pageBasedPercent(spine, page + 1));
          section.reset();
          dropVerticalSection();
          epub->clearCache();
          epub->setupCacheDir();
          if (!EpubReaderUtils::saveProgress(*epub, spine, page, total, verticalOverride,
                                             EpubReaderUtils::packFurigana(furiganaOverride, furiganaSizeOverride),
                                             percent, offset)) {
            LOG_ERR("ERS", "Failed to save progress before cache clear");
          }
        }
      }
      onGoHome();
      return;
    }
    case EpubReaderMenuActivity::MenuAction::SCREENSHOT: {
      {
        RenderLock lock(*this);
        pendingScreenshot = true;
      }
      requestUpdate();
      break;
    }
    case EpubReaderMenuActivity::MenuAction::SYNC: {
      launchKOReaderSync();
      break;
    }
    case EpubReaderMenuActivity::MenuAction::BOOKMARKS: {
      startActivityForResult(std::make_unique<EpubReaderBookmarksActivity>(renderer, mappedInput, epub, epub->getPath(),
                                                                           /*scrubOnEnter=*/shownPageHasImages_),
                             progressChangeResultHandler);
      break;
    }
    case EpubReaderMenuActivity::MenuAction::WORD_LOOKUP: {
      openWordLookupPanel(/*pageOnScreen=*/false);
      break;
    }
    case EpubReaderMenuActivity::MenuAction::TRANSLATE_PAGE: {
      openPanelAfterRender(PanelAfterRender::Translation);
      break;
    }
    case EpubReaderMenuActivity::MenuAction::TOGGLE_VERTICAL:
    case EpubReaderMenuActivity::MenuAction::TOGGLE_FURIGANA:
      break;
    case EpubReaderMenuActivity::MenuAction::SAVE_CLIPPING: {
      startClipSelection();
      break;
    }
    case EpubReaderMenuActivity::MenuAction::VIEW_CLIPPINGS: {
      openClippings();
      break;
    }
    case EpubReaderMenuActivity::MenuAction::TOGGLE_BOOKMARK: {
      addBookmark();
      break;
    }
    case EpubReaderMenuActivity::MenuAction::JUMP_BACK: {
      jumpBack();
      break;
    }
    case EpubReaderMenuActivity::MenuAction::RECENT_PAGES: {
      goToRecentPage(pendingRecentPageIndex);
      pendingRecentPageIndex = -1;
      break;
    }
  }
}

unsigned long EpubReaderActivity::confirmLongPressThreshold() const {
  // The setting is hidden on these boards, so a stale stored value must not act.
  if (BoardConfig::hasTouch()) return 0;
  switch (SETTINGS.longPressMenuFunction) {
    case CrossPointSettings::LP_MENU_BOOKMARK:
    case CrossPointSettings::LP_MENU_DICTIONARY:
    case CrossPointSettings::LP_MENU_CREATE_CLIPPING:
    case CrossPointSettings::LP_MENU_FOOTNOTES:
      return ReaderUtils::BOOKMARK_HOLD_MS;
    case CrossPointSettings::LP_MENU_KOSYNC:
      return KOREADER_STORE.hasCredentials() ? ReaderUtils::GO_HOME_MS : 0;
    case CrossPointSettings::LP_MENU_READER_MENU:
    case CrossPointSettings::LP_MENU_DISABLED:
    default:
      return 0;
  }
}

bool EpubReaderActivity::mapSyncedPosition(CrossPointPosition& out, int& percent) {
  syncedPosition::Position position;
  const size_t bookSize = epub ? epub->getBookSize() : 0;
  if (bookSize == 0 || !syncedPosition::load(epub->getPath(), position)) return false;
  {
    // The mapper may lay out a section to count its pages, as the progress sync does.
    RenderLock lock(*this);
    GfxRenderer::FrameBufferLoan loan(renderer);
    out = ProgressMapper::toCrossPoint(epub, {position.progress, position.percentage}, renderer, -1, 0);
  }
  if (out.totalPages <= 1 && out.hasVisibleTextOffset) {
    // A chapter never laid out here: its pages are unknown, so the server's share is the closest.
    percent = static_cast<int>(position.percentage * 100.0f);
  } else {
    const size_t before = out.spineIndex > 0 ? epub->getCumulativeSpineItemSize(out.spineIndex - 1) : 0;
    const size_t spineSize = epub->getCumulativeSpineItemSize(out.spineIndex) - before;
    const float inSpine =
        out.totalPages > 0 ? static_cast<float>(out.pageNumber) / static_cast<float>(out.totalPages) : 0.0f;
    percent = static_cast<int>((static_cast<float>(before) + inSpine * static_cast<float>(spineSize)) * 100.0f /
                               static_cast<float>(bookSize));
  }
  // Read past it here since it was fetched: going there would be going back.
  const SavedSpot saved = readSavedSpot(epub->getCachePath());
  if (saved.valid && !aheadOf(out, saved)) {
    syncedPosition::dismiss(epub->getPath());
    return false;
  }
  return true;
}

// A book whose language has hyphenation rules only as a download, read with hyphenation on.
bool EpubReaderActivity::offerHyphenationPack() {
  if (!epub || !SETTINGS.hyphenationEnabled) return false;
  const LanguageEntry* pack = hyphpacks::packFor(epub->getLanguage());
  if (pack == nullptr || hyphpacks::isInstalled(*pack) || hyphpacks::wasOffered(*pack)) return false;
  const std::string name = hyphpacks::displayName(*pack);
  char heading[64];
  snprintf(heading, sizeof(heading), tr(STR_HYPHENATION_PACK_TITLE_FORMAT), name.c_str());
  auto confirmation = makeUniqueNoThrow<ConfirmationActivity>(
      renderer, mappedInput, heading, tr(STR_HYPHENATION_PACK_PROMPT), tr(STR_NOT_NOW), tr(STR_DOWNLOAD));
  if (!confirmation) {
    LOG_ERR("ERS", "OOM: hyphenation pack prompt");
    return false;
  }
  hyphpacks::markOffered(*pack);
  startActivityForResult(std::move(confirmation), [this, pack](const ActivityResult& result) {
    if (result.isCancelled || !epub) return;  // still offered on the Hyphenation row
    // The reader closes, saving its position, and the download screen reopens the book.
    auto download = makeUniqueNoThrow<HyphenationPackDownloadActivity>(renderer, mappedInput, *pack, epub->getPath());
    if (!download) {
      LOG_ERR("ERS", "OOM: hyphenation pack download");
      return;
    }
    activityManager.replaceActivity(std::move(download));
  });
  return true;
}

bool EpubReaderActivity::writeSyncedPosition() {
  CrossPointPosition mapped;
  int percent = -1;
  if (!mapSyncedPosition(mapped, percent)) return false;
  // Keep the book's own vertical-text and furigana choices, stored beside the position (fork layout only:
  // in a stock record those bytes are the text offset).
  const SavedSpot saved = readSavedSpot(epub->getCachePath());
  const int8_t vertical = saved.vertical;
  const int8_t furigana = saved.furigana;
  std::optional<uint32_t> offset;
  if (mapped.hasVisibleTextOffset) offset = mapped.visibleTextOffset;
  if (!EpubReaderUtils::saveProgress(*epub, mapped.spineIndex, mapped.pageNumber, 0, vertical, furigana, 0xFF,
                                     offset)) {
    return false;
  }
  syncedPosition::dismiss(epub->getPath());
  return true;
}

int EpubReaderActivity::syncedPositionPercent() {
  CrossPointPosition mapped;
  int percent = -1;
  return mapSyncedPosition(mapped, percent) ? percent : -1;
}

bool EpubReaderActivity::startShortcutSync() {
  // No book after a failed load (its error dialog is up): the plain Insights sync runs instead.
  return epub && KOREADER_STORE.hasCredentials() && launchKOReaderSync(/*withClockAndInsights=*/true);
}

bool EpubReaderActivity::launchKOReaderSync(const bool withClockAndInsights) {
  // Without a KOReader server, sync only sends queued plugin events. With no plugin listening there
  // is nothing to send, so stay in the reader instead of joining WiFi for nothing.
  if (!KOREADER_STORE.hasCredentials()) {
    bool pluginListening = false;
    for (uint8_t e = 0; e < static_cast<uint8_t>(pluginevents::Event::COUNT); ++e) {
      pluginListening = pluginListening || pluginevents::anySubscriber(static_cast<pluginevents::Event>(e));
    }
    if (!pluginListening) return false;
  }

  flushReaderSession();

  // Without a KOReader server the sync activity only brings the device online
  // and drains that outbox; a failed join exits back to the reader with the
  // events still queued.
  if (!KOREADER_STORE.hasCredentials()) {
    activityManager.replaceActivity(std::make_unique<KOReaderSyncActivity>(
        renderer, mappedInput, epub->getPath(), getCurrentPosition(), SavedProgressPosition{}, "",
        /*pluginEventsOnly=*/true));
    return true;
  }

  const int currentPage = shownPage(nextPageNumber);
  const int totalPages = chapterPageTotal(cachedChapterTotalPageCount);

  // Pre-compute local KO position and chapter name while Epub is still in RAM.
  // getCurrentPosition() carries the spine index, page, total, visible text offset and
  // paragraph index that KOReaderSyncActivity used to take as separate arguments.
  CrossPointPosition localPos = getCurrentPosition();
  SavedProgressPosition localKoPos;
  const int tocIdx = epub->getTocIndexForSpineIndex(currentSpineIndex);
  std::string localChapterName = (tocIdx >= 0) ? epub->getTocItem(tocIdx).title : "";
  const std::string savedEpubPath = epub->getPath();

  // Persist current position so the reader resumes at the right page on return.
  // goToReader() depends on this file, so abort the sync if the write fails.
  if (!saveProgress(currentSpineIndex, currentPage, totalPages, verticalOverride, furiganaOverride)) {
    LOG_ERR("KOSync", "Aborting sync because current progress could not be saved");
    pendingSyncSaveError = true;
    requestUpdate();
    return true;  // acted: surfaced a save error to the user
  }

  // Release Epub and Section to free ~65KB RAM for the TLS handshake.
  LOG_DBG("KOSync", "Releasing epub for sync (heap before: %u)", (unsigned)ESP.getFreeHeap());
  {
    RenderLock lock(*this);
    if (verticalSection) {
      nextPageNumber = verticalSection->currentPage;
    } else if (section) {
      nextPageNumber = section->currentPage;
    }
    discardOverlayPage();
    ImageBlock::releaseRenderCache();
    // The image extractor holds a raw pointer into this epub (see onEnter);
    // clear it before the early release, mirroring onExit(), or a later image
    // render would call through a dangling context.
    ImageBlock::setExtractor(nullptr, nullptr);
    section.reset();
    dropVerticalSection();
    // Mapped here, with the sections already gone, so the mapper works at the lowest heap point
    // of the release. No rendering may run while it borrows the framebuffer.
    {
      GfxRenderer::FrameBufferLoan loan(renderer);
      localKoPos = ProgressMapper::toSavedProgress(epub, localPos);
    }
    // onReaderExit() can no longer save the back-stack once epub is gone.
    if (footnoteDepth > 0) saveLinkStack();
    if (jumpOrigin) saveJumpOrigin();
    saveRecentPages();
    // Exit skips this once epub is gone, which would leave this book's settings in place.
    restoreGlobalReaderSettings();
    rememberBookOnceRendered();
    epub.reset();
    // Also release the resident font caches (SD font slab + advance tables -- tens of KB on a
    // Japanese book). Freeing the Epub alone leaves those pinned, fragmenting the heap so WiFi +
    // the TLS handshake dip below MIN_HEAP_FOR_TLS and OOM. The Translate Page path (same
    // handshake) already does this; the reader re-warms fonts lazily on return.
    releaseReloadableMemory();
  }
  LOG_DBG("KOSync", "Epub released (heap after: %u)", (unsigned)ESP.getFreeHeap());

  auto sync = makeUniqueNoThrow<KOReaderSyncActivity>(renderer, mappedInput, savedEpubPath, localPos,
                                                      std::move(localKoPos), std::move(localChapterName));
  if (!sync) {
    LOG_ERR("KOSync", "OOM: sync activity");
    activityManager.goToReader(savedEpubPath);  // the book is released: reopen it
    return true;
  }
  if (withClockAndInsights) sync->alsoSyncClockAndInsights();
  activityManager.replaceActivity(std::move(sync));
  return true;  // acted: launched the sync activity
}

void EpubReaderActivity::applyOrientation(const uint8_t orientation) {
  // Also runs when SETTINGS already holds the new value but this layout was
  // built for the old one — that is what an external change looks like here.
  if (SETTINGS.orientation == orientation && appliedOrientation == orientation) {
    return;
  }

  // Preserve current reading position so we can restore after reflow.
  {
    RenderLock lock(*this);
    if (verticalSection) {
      cachedSpineIndex = currentSpineIndex;
      cachedChapterTotalPageCount = verticalSection->pageCount;
      nextPageNumber = verticalSection->currentPage;
    } else if (section) {
      rememberCurrentContentOffset();
      cachedSpineIndex = currentSpineIndex;
      cachedChapterTotalPageCount = section->pageCount;
      nextPageNumber = section->currentPage;
    }

    // Persist the selection so the reader keeps the new orientation on next launch.
    // Already equal when an external change (the control center tile) got here first.
    if (SETTINGS.orientation != orientation) {
      SETTINGS.orientation = orientation;
      SETTINGS.saveToFile();
    }

    // Update renderer orientation to match the new logical coordinate system.
    ReaderUtils::applyOrientation(renderer, SETTINGS.orientation);
    appliedOrientation = orientation;

    // Reset section to force re-layout in the new orientation.
    section.reset();
    dropVerticalSection();
  }
}

void EpubReaderActivity::toggleAutoPageTurn(const uint8_t selectedPageTurnOption) {
  if (selectedPageTurnOption == 0 || selectedPageTurnOption >= std::size(PAGE_TURN_RATES)) {
    automaticPageTurnActive = false;
    return;
  }

  lastPageTurnTime = millis();
  // calculates page turn duration by dividing by number of pages
  pageTurnDuration = (1UL * 60 * 1000) / PAGE_TURN_RATES[selectedPageTurnOption];
  automaticPageTurnActive = true;

  const uint8_t statusBarHeight = UITheme::getInstance().getStatusBarHeight();
  // resets cached section so that space is reserved for auto page turn indicator when None or progress bar only
  if (statusBarHeight == 0 || statusBarHeight == UITheme::getInstance().getProgressBarHeight()) {
    // Preserve current reading position so we can restore after reflow.
    RenderLock lock(*this);
    if (verticalSection) {
      cachedSpineIndex = currentSpineIndex;
      cachedChapterTotalPageCount = verticalSection->pageCount;
      nextPageNumber = verticalSection->currentPage;
    } else if (section) {
      rememberCurrentContentOffset();
      cachedSpineIndex = currentSpineIndex;
      cachedChapterTotalPageCount = section->pageCount;
      nextPageNumber = section->currentPage;
    }
    section.reset();
    dropVerticalSection();
  }
}

bool EpubReaderActivity::pageTurn(bool isForwardTurn) {
  // A "Bluetooth failed" note has been read: the page this turn paints shows the title again.
  bleturner::acknowledgeLinkNote();

  lastTurnForward_.store(isForwardTurn, std::memory_order_relaxed);

  // A vertical chapter is still building on the render task: pageCount is 0 until the build
  // ends, so the normal path below would misread every press as "past the last page", block
  // on the RenderLock for the rest of the build, and then jump to the NEXT SPINE (observed on
  // device: one press during the build teleported the reader to the end of the book). Route
  // the turn to the build's page-request hook instead -- the page shows as soon as it exists.
  //
  // FIRST, ahead of the RenderLock below: the render task holds that lock for the whole build,
  // so taking it here would freeze the loop task until the chapter finishes -- exactly the wait
  // this branch exists to avoid. Nothing here needs it. The branch only writes atomics the build
  // polls, and the section cannot be destroyed while its own build is running on it.
  if (verticalBuildInProgress_.load(std::memory_order_relaxed)) {
    const std::lock_guard<std::mutex> turnGuard(buildTurnMutex_);
    const int shown = earlyDisplayedPage_.load(std::memory_order_relaxed);
    if (shown >= 0 && verticalSection) {
      if (isForwardTurn) {
        // Served by the build itself, the moment the page is laid out (the next slice reads it back
        // if it already is). Not drawn by render() between slices: a full page render's glyph and
        // font working set next to the build's own ran the heap out mid-build (device log: OOM on
        // the page index after three turns).
        verticalSection->requestPageDuringBuild(shown + 1);
        // Also kept here: a page behind the build's frontier is served by a read-back that a tight
        // heap refuses, and the turn would then be lost. tickVerticalBuild() lands on it at the end.
        midBuildTurnTarget_ = shown + 1;
      } else {
        // Backward needs a page already written, which means a cache read-back the build's own
        // working set cannot fund. Say so instead of ignoring the press.
        verticalSection->requestBuildNotice();
      }
    }
    lastPageTurnTime = millis();
    return isForwardTurn && shown >= 0 && verticalSection;
  }

  // A page turn is authoritative: do not let a resume/reflow position captured
  // at session start snap the reader back after the incremental build completes.
  {
    RenderLock lock(*this);
    clearDeferredReposition();
  }
  // Tilt- and auto-page-turn calls reach here without a button press, so the loop()-side stamp
  // bump didn't fire -- cancel a running image warm before the chapter-boundary branches below
  // block on the RenderLock it holds.
  imageWarmInputStamp_.fetch_add(1, std::memory_order_relaxed);
  pendingImageRefine_.store(NO_IMAGE_REFINE, std::memory_order_relaxed);
  requestedImageRefine_.store(NO_IMAGE_REFINE, std::memory_order_relaxed);

  const int curPage = shownPage(0);
  const int pgCount = builtPageCount(0);
  bool moved = true;

  if (isForwardTurn) {
    // Advance within the section while there are (or may still be) more pages: either a built
    // page ahead, or the section is still building (windowed), in which case more pages exist
    // beyond the current watermark and render()'s ensure-built pump will lay them out. Only when
    // the section is fully built AND we're on its last page do we move to the next spine -- using
    // the live pageCount alone would mistake the build watermark for the end of a giant spine.
    if (curPage < pgCount - 1 || (section && !verticalSection && section->isBuilding())) {
      if (verticalSection)
        verticalSection->currentPage++;
      else if (section)
        section->currentPage++;
    } else {
      // We don't want to delete the section mid-render, so grab the semaphore
      {
        RenderLock lock(*this);
        nextPageNumber = 0;
        currentSpineIndex++;
        section.reset();
        dropVerticalSection();
      }
    }
  } else {
    if (curPage > 0) {
      if (verticalSection)
        verticalSection->currentPage--;
      else if (section)
        section->currentPage--;
    } else if (currentSpineIndex > 0) {
      // We don't want to delete the section mid-render, so grab the semaphore
      {
        RenderLock lock(*this);
        nextPageNumber = 0;
        pendingPageJump = std::numeric_limits<uint16_t>::max();
        currentSpineIndex--;
        section.reset();
        dropVerticalSection();
      }
    } else {
      moved = false;  // already on the first page of the book
    }
  }
  lastPageTurnTime = millis();
  requestUpdate();
  return moved;
}

namespace {
// Below this largest free block a failed protected open is treated as memory, not the book. The
// same figure loadBook() uses to decide the heap needs clearing before a book loads.
constexpr uint32_t LOW_HEAP_REOPEN_BYTES = 64 * 1024;
}  // namespace

// Failed protected open: show the standard option dialog (wrapped message)
// instead of silently falling back to the previous screen. Exact error
// strings are set by openProtectedBook (ContentProtection.cpp).
bool EpubReaderActivity::handleLoadFailure() {
  if (loadProtectionError.empty()) return false;
  // loadBook() may have unloaded the resident fonts to give the book one clean region of heap.
  // onReaderEnter(), which puts them back, never runs for a book that did not open, and under a
  // CJK interface the dialog below needs the companion for its own text.
  sdFontSystem.ensureLoaded(renderer);
  const std::string& perr = loadProtectionError;
  // Most failures to open a protected book on this device are a fragmented heap, not the book: the
  // decryption needs blocks a long session no longer has. Reopen it on a fresh heap instead of
  // calling it unreadable. After the restart the heap is whole, so a book that still fails gets
  // the dialog below and this cannot loop. Touch boards do not restart and fall through.
  const bool expiry = perr == "access expired" || perr == "loan date unverified";
  if (!expiry && ESP.getMaxAllocHeap() < LOW_HEAP_REOPEN_BYTES) {
    LOG_INF("ERS", "Protected open failed on a low heap (maxAlloc=%u); reopening after a restart",
            ESP.getMaxAllocHeap());
    APP_STATE.openEpubPath = bookPath;
    APP_STATE.saveToFile();
    silentRestartToReader();
  }
  StrId msg = StrId::STR_DRM_PROTECTED_FILE;
  bool offerSync = false;
  if (perr == "access expired") {
    msg = StrId::STR_LOAN_EXPIRED;
  } else if (perr == "loan date unverified") {
    msg = StrId::STR_LOAN_TIME_UNVERIFIED;
    offerSync = true;
  }
  const char* options[2] = {I18N.get(offerSync ? StrId::STR_CLOCK_SYNC_NOW : StrId::STR_OK_BUTTON),
                            I18N.get(StrId::STR_OK_BUTTON)};
  loadFailurePopup.showMessage("", I18N.get(msg), options, offerSync ? 2 : 1, 0, [this, offerSync](const int index) {
    if (offerSync && index == 0) {
      beginLoanTimeSync();
      return;
    }
    finish();
  });
  requestUpdate();
  return true;  // stay alive; the popup's Back dismiss lands in loop()'s !epub finish
}

bool EpubReaderActivity::handleLoadFailureInput() {
  if (!loadFailurePopup.isActive()) return false;
  loadFailurePopup.handleInput(mappedInput, [this] { requestUpdate(); });
  return true;
}

void EpubReaderActivity::beginLoanTimeSync() {
  auto wifi = makeUniqueNoThrow<WifiSelectionActivity>(renderer, mappedInput);
  if (!wifi) {
    LOG_ERR("ERS", "OOM: Wi-Fi selection for loan time sync");
    finish();
    return;
  }
  startActivityForResult(std::move(wifi), [this](const ActivityResult& result) {
    if (result.isCancelled || WiFi.status() != WL_CONNECTED) {
      finish();
      return;
    }
    GUI.drawPopup(renderer, tr(STR_SYNCING_TIME));
    const bool synced = trustedtime::syncNow(5000);
    WiFi.disconnect(false);
    delay(30);
    if (!synced) {
      // Reopening would hit the same unverified-time refusal: offer a retry.
      const char* options[2] = {I18N.get(StrId::STR_RETRY), I18N.get(StrId::STR_OK_BUTTON)};
      loadFailurePopup.showMessage("", I18N.get(StrId::STR_CLOCK_SYNC_FAIL), options, 2, 0, [this](const int index) {
        if (index == 0) {
          beginLoanTimeSync();
          return;
        }
        finish();
      });
      requestUpdate();
      return;
    }
    APP_STATE.openEpubPath = bookPath;
    APP_STATE.saveToFile();
    // Reboot straight back into this book with a clean heap (no-op on touch
    // boards, which fall through to the in-place relaunch below).
    silentRestartToReader();
    activityManager.goToReader(bookPath);
  });
}

bool EpubReaderActivity::remoteShortcut(const bool readerMenu) {
  if (!section && !verticalSection) return false;
  automaticPageTurnActive = false;
  if (readerMenu) {
    openReaderMenu();
  } else {
    startClipSelection();
  }
  return true;
}

bool EpubReaderActivity::isAtEndOfBook() const { return epub && currentSpineIndex >= epub->getSpineItemsCount(); }

std::string EpubReaderActivity::prepareEndOfBookCover(const int height) {
  if (!epub) return "";
  const std::string path = epub->getThumbBmpPath(height);
  if (FsHelpers::hasCompleteBmp("ERS", path)) return path;
  // The JPEG decoder wants ~52 KB free, and at the end of a book the reading font and its glyph
  // caches still hold part of that. The ticket draws in the built-in UI fonts, so lend the decode
  // the SD fonts' memory and put them back afterwards: Back returns to the last page, which must
  // draw in the font it was laid out in.
  const bool lendFonts = ESP.getFreeHeap() < END_OF_BOOK_COVER_FREE_HEAP;
  if (lendFonts) {
    LOG_INF("ERS", "Low heap for the end-of-book cover (free=%u); releasing resident fonts", ESP.getFreeHeap());
    sdFontSystem.releaseAllResidentFonts(renderer);
  }
  // A failed conversion is not recorded anywhere: the next finished book simply tries again.
  const bool made = epub->generateThumbBmp(height);
  if (lendFonts) sdFontSystem.ensureLoaded(renderer);
  return made ? path : "";
}

void EpubReaderActivity::onReturnFromEndOfBook() {
  currentSpineIndex = std::max(epub->getSpineItemsCount() - 1, 0);
  nextPageNumber = 0;
  pendingPageJump = std::numeric_limits<uint16_t>::max();
}

// Whether a background build tick has anything to do. No look-ahead window: this fork keeps
// ticking until the chapter finalizes, or isBuilding() stays true for the session and the page
// total never stops being an estimate. Not while the radio holds the heap, and not in a spine
// whose background build failed.
bool EpubReaderActivity::backgroundBuildWanted() const {
  return section && section->isBuilding() && !bleturner::holdsHeap() && currentSpineIndex != backgroundBuildFailedSpine;
}

void EpubReaderActivity::onLeaving() { readerLeaving.store(true, std::memory_order_relaxed); }

// TODO: Failure handling

void EpubReaderActivity::render(RenderLock&& lock) {
  // Recorded on every exit, after any vertical build this render starts has set its flag.
  struct RelayoutTaken {
    std::atomic<uint32_t>& taken;
    uint32_t seen;
    ~RelayoutTaken() { taken.store(seen); }
  } relayoutTaken{relayoutsTaken_, relayoutsRequested_.load()};
  if (leavingReader()) return;  // nobody will see this frame
  // Here rather than in renderContents(), so vertical pages get the reading waveform too.
  const ReaderUtils::ReaderRefreshScope readerRefresh;
  // Presses from here on are what the speculative tail gives way to (nextTurnAlreadyRequested,
  // the image warm). Sampled at the START: a menu press made while this page was still
  // refreshing came before the tail began, and the tail then warmed the next page for seconds
  // while the menu waited (device log: 6.4s from press to menu).
  renderInputStamp_ = imageWarmInputStamp_.load(std::memory_order_relaxed);
  // Overlay work the loop task could not do while this task held the lock.
  switch (const OwedOverlayOp owed = takeOwedOverlayOp()) {
    case OwedOverlayOp::PaintFirstOpen:
    case OwedOverlayOp::PaintOver: {
      // The page is still in the framebuffer: paint the chrome over it instead of rendering it.
      const bool firstOpen = owed == OwedOverlayOp::PaintFirstOpen;
      if (overlayDrawn() && toolbarUi && usesToolbarMenu() && (section || verticalSection) && !pageBufferStale) {
        paintOverlayOnPage(firstOpen);
        return;
      }
      break;
    }
    case OwedOverlayOp::Close:
      // The loop drops overlay and toolbarUi once this returns; draw the page back now.
      if (restorePageUnderOverlay()) return;
      break;  // render the clean page below
    case OwedOverlayOp::None:
      break;
  }
  // Cleared before the epub guard: a page without links must not leave the previous
  // page's rectangles tappable.
  currentPageLinks.clear();
  // The book did not open: the only thing to draw is the dialog saying why.
  if (loadFailurePopup.isActive()) {
    renderer.clearScreen();
    loadFailurePopup.processRender(renderer, mappedInput);
    return;
  }

  if (!epub) return;
  // A radio start in flight takes ~50 KB while the stack comes up: the page waits for it rather than
  // take the heap beside it (X3: abort() in a page restore at free 22,676 B). About 20 ms, once a visit.
  bleturner::settleStart();
  // Runs under the render task's RenderLock; catches every requestUpdate()
  // exit from the overlay while its deferred chrome refresh is still pending.
  settleOverlayRefresh();

  // The old page snapshot must not compete with chapter builds for heap.
  // An open overlay gets a fresh snapshot after the new page is rendered.
  discardOverlayPage();

  const auto showPendingSyncSaveError = [this]() {
    if (!pendingSyncSaveError) return;
    pendingSyncSaveError = false;
    GUI.drawPopup(renderer, tr(STR_SAVE_PROGRESS_FAILED));
  };

  // A section build failure (e.g. an invalid/corrupt EPUB that fails XML parsing) leaves the
  // "Indexing" popup on screen with no way forward. Surface an explicit error instead of hanging.
  // clearScreen first so the error popup doesn't overlay the stale "Indexing" popup.
  const auto showBuildError = [this](const char* message = nullptr) {
    renderer.clearScreen();
    const auto labels = mappedInput.mapLabels(tr(STR_BACK), "", "", "");
    GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
    GUI.drawPopup(renderer, message ? message : tr(STR_INDEX_FAILED));
    automaticPageTurnActive = false;
  };

  // edge case handling for sub-zero spine index
  if (currentSpineIndex < 0) {
    currentSpineIndex = 0;
  }
  // based bounds of book, show end of book screen
  if (currentSpineIndex > epub->getSpineItemsCount()) {
    currentSpineIndex = epub->getSpineItemsCount();
  }

  // Show end of book screen
  if (currentSpineIndex == epub->getSpineItemsCount()) {
    // Save progress at spine=spineCount so the library shows 100%.
    saveProgress(currentSpineIndex, 0, 1, verticalOverride, furiganaOverride);
    renderEndOfBook("ERS");
    automaticPageTurnActive = false;
    showPendingSyncSaveError();
    return;
  }

  // Apply screen viewable areas and additional padding
  int orientedMarginTop, orientedMarginRight, orientedMarginBottom, orientedMarginLeft;
  renderer.getOrientedViewableTRBL(&orientedMarginTop, &orientedMarginRight, &orientedMarginBottom,
                                   &orientedMarginLeft);
  orientedMarginTop += SETTINGS.screenMargin;
  orientedMarginLeft += SETTINGS.screenMargin;
  orientedMarginRight += SETTINGS.screenMargin;

  orientedMarginBottom += readerBottomReserve(useVerticalText());

  const uint16_t viewportWidth = renderer.getScreenWidth() - orientedMarginLeft - orientedMarginRight;
  const uint16_t viewportHeight = renderer.getScreenHeight() - orientedMarginTop - orientedMarginBottom;
  lastViewportWidth = viewportWidth;
  lastViewportHeight = viewportHeight;
  // Capture for loop()'s lazy partial-extension start (must match this render's layout params).
  buildViewportWidth = viewportWidth;
  buildViewportHeight = viewportHeight;

  const ReaderRenderSpec renderSpec = readerSpec(viewportWidth, viewportHeight);

  // Reflow a resident section when a layout-affecting setting changed under it.
  // The reader menu is pushed on top of this activity, so editing e.g. screenMargin
  // never null-resets the section: the new margin moves the draw origin (oL/oR) but
  // the cached line layout keeps the old viewport width, so justified text overflows
  // one side until the book is reopened. Detect the change and reflow in place,
  // preserving the reading position the same way applyOrientation() does. This runs
  // in the render task, which already holds the render lock, so no RenderLock here.
  [[maybe_unused]] bool reflowingInPlace = false;
  {
    if ((section || verticalSection) && renderSpec != sectionLayoutSpec) {
      LOG_DBG("ERS", "Layout params changed; reflowing section in place");
      reflowingInPlace = verticalSection != nullptr;
      // Anchor the position by content before the sections go: a reflow re-paginates, so the
      // page number about to be recorded below is only the fallback. Vertical can answer this
      // now too, so a font or spacing change no longer costs vertical readers their place.
      rememberCurrentContentOffset();
      if (verticalSection) {
        cachedSpineIndex = currentSpineIndex;
        cachedChapterTotalPageCount = verticalSection->pageCount;
        nextPageNumber = verticalSection->currentPage;
      } else if (section) {
        cachedSpineIndex = currentSpineIndex;
        cachedChapterTotalPageCount = section->pageCount;
        nextPageNumber = section->currentPage;
      }
      section.reset();
      dropVerticalSection();
      // The relayout repaints THIS page with its lines shifted under whatever the panel
      // already shows. A mid-cycle FAST erases the old glyphs with the weak DU transition
      // only, leaving the previous layout crisply superimposed (photographed on device
      // after a cache-version bump relaid the book out). Force the absolute HALF pass.
      pagesUntilFullRefresh = 1;
    }
    sectionLayoutSpec = renderSpec;
  }

  // Low-heap floor for the resume-into-book path. A sleep wake reboots straight into the reader
  // (lastSleepFromReader) and renders on whatever fragmented heap the boot produced -- unlike
  // opening from home, which the reporter confirms is always clean. On the X3 the wider 528px
  // viewport packs more glyphs per page (bigger prewarm + font slab) than the X4's 480px, so a
  // marginal render that survives on X4 (device log: maxAlloc bottoms at ~16-34K here) OOMs
  // partway on X3: missing glyph chunks, then the dictionary can't claim its caches on top of
  // the resident font buffers ("no matches"), then home titles fail -- all cleared by going
  // home, which frees this activity. Reclaiming the font decompressor's hot-group + glyph slab
  // now coalesces the heap before the render/prewarm and the following word lookup, matching
  // what the cache-MISS build path already does. Gated so normal reading (maxAlloc 34K+ in the
  // log) is untouched; fonts reload lazily on the next prewarm.
  if (auto* fcm = renderer.getFontCacheManager()) {
    const uint32_t maxAlloc = ESP.getMaxAllocHeap();
    // Release only on evidence that the heap is inadequate, not merely low: a render that served
    // every glyph proves this level works, and releasing anyway hands the next render a cold font
    // cache. forceFontReleaseCheck_ keeps the unconditional release for the first render after
    // entering the activity -- the resume path the floor exists for, where a fragmented boot heap
    // otherwise loses glyph chunks mid-render.
    //
    // ...or once the heap has decayed past the point where the bulk prewarm can run. maxAlloc decays
    // monotonically while reading and never recovers on its own; this release is the only thing that
    // coalesces it. Below the prewarm floor every page costs ~40 on-demand SD glyph loads (~300ms)
    // instead of one prewarm (~90-150ms), so one rebuild buys many warm turns. Do not widen this back
    // to a bare 40K floor: that fires on nearly every turn for no gain.
    bool starvedSinceLastRender = forceFontReleaseCheck_;
    if (auto* fd = fcm->getDecompressor()) {
      const uint32_t starvedNow = fd->getStarvedGlyphCount();
      starvedSinceLastRender = starvedSinceLastRender || starvedNow != starvedGlyphsAtLastRender_;
      starvedGlyphsAtLastRender_ = starvedNow;
    }
    forceFontReleaseCheck_ = false;
    const bool cannotPrewarm = maxAlloc < PREWARM_MIN_ALLOC_READ;
    if (maxAlloc < RESUME_HEAP_FLOOR && (starvedSinceLastRender || cannotPrewarm)) {
      LOG_INF("ERS", "Low heap before render (maxAlloc=%u < %u); releasing font memory", maxAlloc, RESUME_HEAP_FLOOR);
      releaseReloadableMemory();
      LOG_INF("ERS", "After font release: maxAlloc=%u", ESP.getMaxAllocHeap());
    }
  }

  // --- Vertical text mode path ---
  if (useVerticalText()) {
    if (failedVerticalSpineIndex == currentSpineIndex) {
      // This spine index already failed to build this session (typically a transient low-heap
      // allocation failure) -- show a real error instead of silently re-attempting the same
      // expensive (multi-second) build every render, which looks like an infinite "Indexing" hang.
      renderer.clearScreen();
      renderer.drawCenteredText(UI_12_FONT_ID, 300, tr(STR_PAGE_LOAD_ERROR), true, EpdFontFamily::BOLD);
      renderStatusBar();
      renderer.displayBuffer();
      automaticPageTurnActive = false;
      showPendingSyncSaveError();
      return;
    }

    // A build that render() left running and loop() finished between frames: the section holds the
    // finished chapter in RAM. It takes the positioning below exactly as a build that ran to the
    // end here, rather than a reload -- a degraded build stamps its file stale for the NEXT open,
    // and reloading it now would start the whole build over.
    // Only for the section whose build finished: dropVerticalSection() clears it, and a null section
    // has nothing to place.
    const bool finishedBetweenFrames = verticalBuildFinished_ && verticalSection != nullptr;
    verticalBuildFinished_ = false;
    if (!verticalSection || (finishedBetweenFrames && !verticalSection->isBuilding())) {
      if (!finishedBetweenFrames) {
        LOG_DBG("ERS", "Loading vertical section, index: %d", currentSpineIndex);
        prewarmedVPage_ = -1;  // fresh section: whatever sits in the mini-font cache is stale
        // makeUniqueNoThrow, not bare new: with -fno-exceptions a failed new aborts the firmware
        // instead of returning null, and this allocation can land on a badly fragmented heap.
        verticalSection = makeUniqueNoThrow<VerticalSection>(epub, currentSpineIndex, renderer);
        if (!verticalSection) {
          LOG_ERR("ERS", "OOM allocating VerticalSection");
          // Mark this spine failed so render() stops retrying the same allocation every frame --
          // the same guard the build-failure path uses to avoid an infinite indexing/error loop.
          failedVerticalSpineIndex = currentSpineIndex;
          renderer.clearScreen();
          renderer.drawCenteredText(UI_12_FONT_ID, 300, tr(STR_PAGE_LOAD_ERROR), true, EpdFontFamily::BOLD);
          renderStatusBar();
          renderer.displayBuffer();
          automaticPageTurnActive = false;
          showPendingSyncSaveError();
          return;
        }
        sectionFootnotes.clear();  // vertical sections don't collect footnotes
      }

      const int fontId = effectiveReaderFontId();
      if (finishedBetweenFrames) {
        LOG_DBG("ERS", "Vertical chapter finished between frames (%u pages)", verticalSection->pageCount);
      } else if (!verticalSection->loadSectionFile(readerSpec(viewportWidth, viewportHeight),
                                                   /*retryDegraded=*/true)) {
        LOG_DBG("ERS", "Vertical cache not found, building...");
        // A vertical relayout in place (font size, spacing) shows the reader's page through the early
        // render within a few seconds, and that render already takes the HALF pass set above. A popup
        // first costs a whole panel refresh before the build can start.
        const bool skipIndexingPopup = reflowingInPlace && !pendingPercentJump && !pendingPageJump.has_value();
        if (!skipIndexingPopup) GUI.drawPopup(renderer, tr(STR_INDEXING));
        // Same force every horizontal Indexing-popup site applies: the popup paints FAST, and a
        // rebuilt layout replaces it with shifted content -- HALF-clear or both ghost under the page.
        pagesUntilFullRefresh = 1;

        // Building a chapter's vertical section is the single most memory-intensive step in the
        // reader (whole-chapter text extraction + XML parsing + layout, observed on a real device
        // needing 50-100+ KB of headroom for image-heavy Japanese chapters). FontDecompressor's
        // "hot group" buffer (up to ~64KB, retained across renders for reuse -- see
        // FontDecompressor.cpp) is dead weight at this exact moment since nothing has been drawn
        // yet; free it (and the persistent glyph slab) to hand that headroom to the
        // extraction/layout step that needs it most.
        releaseReloadableMemory();

        // Early first render: show the reader's page the moment it is laid out (a couple of
        // seconds in) instead of after the whole chapter builds (~17s for a 431-page book).
        // Percent jumps need the final pageCount and keep the classic wait-for-the-build
        // path. Rebuilds with saved progress carry cachedChapterTotalPageCount; the remap
        // below only moves the page when the final count actually differs (a reflow), so the
        // saved page number is an exact early target for unchanged layouts and a close
        // estimate otherwise -- the post-build render corrects the rare off-by-a-few case
        // with its one refresh. A target beyond the final page count (e.g. the "last page"
        // sentinel when paging backwards) simply never fires the hook -- classic path again.
        // Seed earlyDisplayedPage_ with the target page (not -1) BEFORE the build starts, so a
        // page turn pressed in the first seconds -- before the early-render hook has fired --
        // still has a valid baseline to offset from and records its request, instead of being
        // silently dropped. Percent jumps set no hook (they need the final pageCount), so they
        // keep -1 and mid-build turns stay inert there, matching the classic wait path.
        int earlyTarget = -1;
        if (!pendingPercentJump) {
          earlyTarget = pendingPageJump.has_value() ? *pendingPageJump : (nextPageNumber > 0 ? nextPageNumber : 0);
          verticalSection->setEarlyRenderHook(this, &EpubReaderActivity::earlyRenderVerticalPageThunk, earlyTarget);
          verticalSection->setBuildNoticeHook(this, &EpubReaderActivity::buildNoticeThunk);
        }

        earlyPageActuallyDisplayed_ = false;
        earlyDisplayedPage_.store(earlyTarget, std::memory_order_relaxed);
        midBuildTurnTarget_ = -1;
        verticalBuildInProgress_.store(true, std::memory_order_relaxed);
        // Lay out only until the reader's page is on screen (the early render fires inside a
        // slice), then hand the rest to loop()'s ticks (tickVerticalBuild): between slices the
        // menu and word lookup open at once instead of after the whole chapter. A percent jump has
        // no early target and still waits here for the final page count.
        // After a size change, first lay out only the page that starts where the reader was and
        // show it; the full build below then breaks a page at the same offset, so its copy of that
        // page matches and is not drawn again. PSRAM boards only: the preview repeats the setup.
        const bool anchored = reflowingInPlace && earlyTarget >= 0 && !pendingPageJump.has_value() &&
                              cachedVisibleTextOffset.has_value() && HalMemory::hasPsram();
        anchorPreviewShown_.store(false, std::memory_order_relaxed);
        anchorRealPage_.store(-1, std::memory_order_relaxed);
        if (anchored) {
          anchorSeedPage_ = earlyTarget;
          verticalSection->setAnchor(*cachedVisibleTextOffset, /*previewOnly=*/true, nullptr);
          anchorPreviewBuild_ = true;
          if (verticalSection->startBuild(readerSpec(viewportWidth, viewportHeight))) {
            while (verticalSection->buildSomeMore(BACKGROUND_BUILD_BUDGET_MS, &leavingReader) ==
                       VerticalSection::BuildStep::InProgress &&
                   !leavingReader()) {
            }
          }
          anchorPreviewBuild_ = false;
          anchorPreviewShown_.store(earlyPageActuallyDisplayed_, std::memory_order_relaxed);
          verticalSection->setAnchor(*cachedVisibleTextOffset, /*previewOnly=*/false, &anchorPageThunk);
          if (leavingReader()) {
            verticalBuildInProgress_.store(false, std::memory_order_relaxed);
            return;
          }
        }
        VerticalSection::BuildStep step = verticalSection->startBuild(readerSpec(viewportWidth, viewportHeight))
                                              ? VerticalSection::BuildStep::InProgress
                                              : VerticalSection::BuildStep::Failed;
        while (step == VerticalSection::BuildStep::InProgress && !(earlyTarget >= 0 && earlyPageActuallyDisplayed_) &&
               !leavingReader()) {
          step = verticalSection->buildSomeMore(BACKGROUND_BUILD_BUDGET_MS, &leavingReader);
        }
        // The page after it too, briefly, so the first forward turn is served from a written page.
        const uint32_t aheadStart = millis();
        while (step == VerticalSection::BuildStep::InProgress && earlyTarget >= 0 &&
               verticalSection->pageCount < earlyTarget + 2 && millis() - aheadStart < 200 && !inputHeld() &&
               !leavingReader()) {
          step = verticalSection->buildSomeMore(BACKGROUND_BUILD_BUDGET_MS, &inputHeld);
        }
        if (step == VerticalSection::BuildStep::InProgress) {
          LOG_DBG("ERS", "Page %d shown; laying out the rest of chapter %d between frames", earlyTarget,
                  currentSpineIndex);
          showPendingSyncSaveError();
          return;
        }
        verticalBuildInProgress_.store(false, std::memory_order_relaxed);
        const bool built = step == VerticalSection::BuildStep::Done;
        if (!built) {
          LOG_ERR("ERS", "Failed to build vertical section");
          failedVerticalSpineIndex = currentSpineIndex;
          dropVerticalSection();
          showPendingSyncSaveError();
          return;
        }

        // Mid-build page turns moved the displayed page; the position the user READ to is
        // the truth now, not the pre-build progress restore.
        const int shown = earlyDisplayedPage_.load(std::memory_order_relaxed);
        if (shown >= 0) {
          pendingPageJump.reset();
          nextPageNumber = shown;
        }
      } else {
        LOG_DBG("ERS", "Vertical cache found");
      }

      // An explicit jump (bookmark, chapter list, percent) is a deliberate navigation and must
      // outrank the position being carried across a re-pagination. Recorded before the branch
      // below consumes it.
      const bool hadExplicitPageJump = pendingPageJump.has_value();
      if (pendingPageJump.has_value()) {
        if (verticalSection->pageCount == 0) {
          verticalSection->currentPage = 0;
        } else if (*pendingPageJump >= verticalSection->pageCount) {
          verticalSection->currentPage = verticalSection->pageCount - 1;
        } else {
          verticalSection->currentPage = *pendingPageJump;
        }
        pendingPageJump.reset();
      } else {
        // Left UNCLAMPED on purpose: nextPageNumber is numbered in whatever pagination saved it
        // (a horizontal layout, or this one before a settings change), and vertical pagination is
        // typically much shorter. Clamping first would collapse "page 204 of 213" onto the last
        // vertical page and the remap below would then read that as ~96% of the OLD count -- the
        // position drifted backwards on every switch. Clamp once, after the remap.
        verticalSection->currentPage = nextPageNumber;
      }
      // A TOC or footnote target inside the chapter. Resolved after the position below, which it
      // outranks like any explicit jump.
      const std::string anchor = std::move(pendingAnchor);
      pendingAnchor.clear();

      // The carried position, for the chapter it was saved in. An explicit jump or a percent jump
      // outranks the saved content offset (its page number still gets the page-count rescale).
      if (currentSpineIndex == cachedSpineIndex) {
        const bool useOffset = !hadExplicitPageJump && !pendingPercentJump;
        verticalSection->currentPage =
            repaginatedPage(verticalSection->currentPage, verticalSection->pageCount,
                            useOffset && cachedVisibleTextOffset
                                ? verticalSection->getPageForVisibleTextOffset(*cachedVisibleTextOffset)
                                : std::nullopt,
                            cachedChapterTotalPageCount);
      } else {
        verticalSection->currentPage = clampPage(verticalSection->currentPage, verticalSection->pageCount);
      }
      cachedVisibleTextOffset.reset();
      cachedChapterTotalPageCount = 0;

      if (!anchor.empty()) {
        if (const auto page = verticalSection->getPageForAnchor(anchor)) {
          LOG_DBG("ERS", "Resolved anchor '%s' to vertical page %d", anchor.c_str(), *page);
          verticalSection->currentPage = *page;
        } else {
          LOG_DBG("ERS", "Anchor '%s' not found in vertical section %d", anchor.c_str(), currentSpineIndex);
        }
      }

      if (pendingPercentJump && verticalSection->pageCount > 0) {
        verticalSection->currentPage = pageForSpineProgress(pendingSpineProgress, verticalSection->pageCount);
      }
      pendingPercentJump = false;
    }

    // While the chapter is still building, the early page's bookkeeping is the baseline mid-build
    // turns offset from: a render then (the menu opening over the page) draws normally and leaves it.
    const bool stillBuilding = verticalSection->isBuilding();
    if (!stillBuilding && earlyPageActuallyDisplayed_ &&
        earlyDisplayedPage_.exchange(-1, std::memory_order_relaxed) == verticalSection->currentPage) {
      earlyPageActuallyDisplayed_ = false;
      lastRenderedVPage_ = verticalSection->currentPage;
      saveProgress(currentSpineIndex, verticalSection->currentPage, verticalSection->pageCount, verticalOverride,
                   furiganaOverride);
      LOG_DBG("ERS", "Keeping early-rendered page %d; skipping duplicate refresh", verticalSection->currentPage);
      // The build lent the framebuffer after the page was drawn and handed it back white. The panel
      // still shows the page, but a transparent sleep screen draws over the buffer: repaint it.
      if (renderer.frameBufferLoanCount() != earlyPageLoanCount_) earlyPageNeedsRepaint_ = true;
      // Under an open toolbar or panel the page and chrome on screen stay as they are; the status bar
      // catches up with the next page drawn.
      if (!overlayDrawn()) repaintEarlyPageIfNeeded();
      showPendingSyncSaveError();
      return;
    }
    if (!stillBuilding) {
      earlyPageActuallyDisplayed_ = false;
      earlyDisplayedPage_.store(-1, std::memory_order_relaxed);
    } else if (earlyPageActuallyDisplayed_ && verticalSection->currentPage >= verticalSection->pageCount) {
      // An anchored preview showed a page the full build has not written yet. The screen already
      // shows it; drawing now would put "out of bounds" in the framebuffer.
      LOG_DBG("ERS", "Page %d not laid out yet (%u so far); keeping the early page", verticalSection->currentPage,
              verticalSection->pageCount);
      showPendingSyncSaveError();
      return;
    }
    // A page drawn between build slices (the menu over it) is the early render's situation: the
    // build's working set is resident, so the glyph prewarm keeps the build-phase floor.
    duringEarlyBuildRender_ = stillBuilding;

    renderer.clearScreen();

    if (verticalSection->pageCount == 0) {
      renderer.drawCenteredText(UI_12_FONT_ID, 300, tr(STR_EMPTY_CHAPTER), true, EpdFontFamily::BOLD);
      renderStatusBar();
      renderer.displayBuffer();
      automaticPageTurnActive = false;
      showPendingSyncSaveError();
      return;
    }

    if (verticalSection->currentPage < 0 || verticalSection->currentPage >= verticalSection->pageCount) {
      LOG_DBG("ERS", "Vertical page out of bounds: %d (max %d, building=%d)", verticalSection->currentPage,
              verticalSection->pageCount, stillBuilding);
      renderer.drawCenteredText(UI_12_FONT_ID, 300, tr(STR_OUT_OF_BOUNDS), true, EpdFontFamily::BOLD);
      renderStatusBar();
      renderer.displayBuffer();
      automaticPageTurnActive = false;
      showPendingSyncSaveError();
      return;
    }

    updateBookmarkFlag();

    bool imagePageDisplayed = false;
    bool textPageHasImages = false;
    bool imagePageRefreshAsync = false;  // its B/W refresh is still running: wait after the tail
    {
      const auto* vpage = verticalSection->getPage();
      if (!vpage) {
        if (verticalSection->lastReadHeapRefused()) {
          // Transient low heap, NOT corruption: the on-disk cache is valid. Clearing it here
          // would force an expensive rebuild (which needs far more heap and would fail too).
          // Reclaim the font memory to recover headroom and re-render; the retry then fits.
          LOG_ERR("ERS", "Vertical page read refused on low heap; keeping cache and retrying");
          releaseReloadableMemory();
          requestUpdate();
          automaticPageTurnActive = false;
          showPendingSyncSaveError();
          return;
        }
        LOG_ERR("ERS", "Failed to get vertical page");
        verticalSection->clearCache();
        dropVerticalSection();
        requestUpdate();
        automaticPageTurnActive = false;
        showPendingSyncSaveError();
        return;
      }

      currentPageFootnotes.clear();
      // The overlay and the full-frame gray pass share the renderer's single stored-BW slot, and
      // finishPageRender() snapshots the new page for an open toolbar. Release the old snapshot
      // first, as the horizontal path does: a low-heap re-store returns before freeing it, which
      // would leak ~48 KB and lose the panel-to-toolbar restore.
      discardOverlayPage();
      // Per page render, as renderContents() scopes it: a PNG deferred to the warm task must not
      // stay memoized as failed when the redraw after its decode comes round.
      ImageBlock::clearRenderFailures();
      const auto start = millis();
      if (vpage->isImagePage()) {
        const int reserve = readerBottomReserve(/*verticalMode=*/false);
        // Release ImageBlock's pixel-cache RAM slot on every exit from this branch. renderContents()
        // (the horizontal path) has always had this guard; vertical never did, so any time the slot
        // DID engage here its 6x16KB stayed resident for good. Observed on device: the heap fell
        // 132KB -> 30KB across a single image page and never recovered, after which maxAlloc sat at
        // 8692 and everything downstream failed -- "Page record needs 8424 bytes, refusing read"
        // spinning every 30ms, and image re-extraction unable to obtain its 32KB inflate window.
        // Latent for as long as the slot's heap gate kept declining; a leak the moment it stopped.
        struct PxcSlotGuard {
          ~PxcSlotGuard() { ImageBlock::releaseRenderCache(); }
        } pxcSlotGuard;

        // NOT releasing font memory here: measured, it returns ~2.7KB (and 0 when the caches are
        // already cold), nowhere near the ~65KB the slot's gate needs, while costing a glyph and
        // kern-table reload on the next text page. The gate is cleared by not leaking, not by this.
        const auto drawImagePage = [&]() {
          // Rotated image pages hand render() the natural dims and (0, 0): it switches to the
          // adjacent orientation, fits and centres there. Disabled for one commit (0d4d1aa0) while
          // render() had no rotation support and silently drew nothing; restored with it.
          if (vpage->imageRotated) {
            ImageBlock imgBlock(vpage->imagePath, vpage->imageSrcPath, vpage->imageWidth, vpage->imageHeight);
            imgBlock.setRotated(true, static_cast<int16_t>(reserve));
            imgBlock.render(renderer, 0, 0);
          } else {
            int iw = vpage->imageWidth;
            int ih = vpage->imageHeight;
            // Shared with warmNextPageImageCache so a background-warmed cache has EXACTLY the
            // dimensions this render asks for.
            ImageBlock::fitWithin(viewportWidth, viewportHeight, iw, ih);
            ImageBlock fitBlock(vpage->imagePath, vpage->imageSrcPath, static_cast<int16_t>(iw),
                                static_cast<int16_t>(ih));
            const int imgX = orientedMarginLeft + (viewportWidth - iw) / 2;
            const int imgY = orientedMarginTop + (viewportHeight - ih) / 2;
            fitBlock.render(renderer, imgX, imgY);
          }
        };

        ImagePageSpec spec;
        spec.page = verticalSection->currentPage;
        spec.refineOnly = takeRequestedImageRefine(spec.page);
        spec.asyncBw = canShowImagePageAsync();
        imagePageRefreshAsync = spec.asyncBw && !spec.refineOnly;
        spec.gray.strips = renderer.supportsStripGrayscale();
        // Each strip re-reads the WHOLE pixel cache (it is row-major in image space, so a physical
        // band can't seek to its rows): 160-row strips make a 480px page 3 strips instead of 6.
        spec.gray.stripRows = 160;
        presentImagePage(
            spec,
            [&] {
              drawImagePage();
              renderStatusBar();
            },
            drawImagePage, [&] { return imageWantsGrayPass(vpage->imagePath); });
        imagePageDisplayed = true;
      } else {
        textPageHasImages = VerticalTextBlock(*vpage).hasImages();
        ImagePageSpec spec;
        spec.page = verticalSection->currentPage;
        spec.refineOnly = textPageHasImages && takeRequestedImageRefine(spec.page);
        if (!spec.refineOnly) renderedVPage_ = verticalSection->currentPage;  // see the post-render warm block
        const bool vGlyphsWarm = spec.refineOnly || prewarmedVPage_ == verticalSection->currentPage;
        if (textPageHasImages) {
          // Shown like any page with images: B/W now, the grays (text too when AA is on) once the
          // reader rests on the page, so flipping through costs one refresh each.
          spec.asyncBw = canShowImagePageAsync();
          imagePageRefreshAsync = spec.asyncBw && !spec.refineOnly;
          spec.gray.strips = renderer.supportsStripGrayscale();
          spec.gray.stripRows = 160;
          presentImagePage(
              spec,
              [&] {
                renderVerticalPageBody(*vpage, vGlyphsWarm);
                renderStatusBar();
              },
              [&] {
                renderVerticalPageBody(*vpage, /*glyphsAlreadyWarm=*/true,
                                       /*imagesOnly=*/!SETTINGS.textAntiAliasing);
              },
              [] { return true; });
          ImageBlock::releaseRenderCache();
          if (spec.refineOnly) return;
          imagePageDisplayed = true;
        } else if (!restorePageSnapshot()) {
          renderVerticalPageBody(*vpage, vGlyphsWarm);
          savePageSnapshot();
        }
        pageSnapshotArmed_ = false;  // a panel opened from this page arms it again
        // Re-assert the claim for the page the body just prewarmed (it cleared it above).
        if (!vGlyphsWarm) prewarmedVPage_ = verticalSection->currentPage;
      }
      // The image pixel cache outlives the page only for a gray refine already queued for it,
      // which reuses and then frees it. Otherwise it would sit resident for good: an image page
      // with no gray tones queues no refine, and a text page never touches the slot at all.
      if (pendingImageRefine_.load(std::memory_order_relaxed) != imageRefineKey(verticalSection->currentPage)) {
        ImageBlock::releaseRenderCache();
      }
      LOG_DBG("ERS", "Rendered vertical page in %dms", millis() - start);
      // Drawn between two build slices: hand the build its headroom back, as the early render does.
      // The glyph caches this render filled would otherwise fragment the heap the layout continues
      // in (device log: text dropped, 475 pages for 368, after a menu and three turns mid-build).
      duringEarlyBuildRender_ = false;
      if (verticalSection->isBuilding()) {
        releaseRenderFontMemory();
        ImageBlock::releaseRenderCache();
        verticalSection->releasePageCache();
      }
      // The idle image refine (readerLoop) counts its wait from here.
      lastRenderCompleteMs = millis();
    }

    // Async: start the waveform and return, so runPostRenderTail() below runs DURING the panel's
    // ~500ms refresh rather than after it. Worth ~450ms per turn.
    //
    // Contract: nothing between here and waitRefreshComplete() may touch the framebuffer. The tail
    // is safe (its glyph warm renders in scan mode, which draws nothing); popups, screenshots and
    // the image warm are not, and run after the wait.
    shownPageHasImages_ = imagePageDisplayed;
    // Text anti-aliasing: gray planes after the B/W base, as renderPage() does. Not while the chapter
    // is still being laid out (the build holds the heap the strip scratch needs), and not on a page
    // with inline images, whose idle refine adds the text grays along with the images'.
    const auto grayscale = renderer.grayscaleCapabilities();
    const bool textAa = !imagePageDisplayed && !textPageHasImages && SETTINGS.textAntiAliasing &&
                        grayscale.supported() && grayscale.base != HalDisplay::GrayscaleBase::Combined &&
                        !verticalBuildInProgress_.load(std::memory_order_relaxed);
    // An async B/W refresh is a valid base for the planes only where the panel says so (asyncBase);
    // elsewhere (the X4 Pro's UC8279) AA pages take the blocking displayGrayscaleBase() below.
    const bool overlapRefresh =
        !imagePageDisplayed && renderer.supportsAsyncRefresh() && (!textAa || grayscale.asyncBase);
    const uint32_t grayInputStamp = imageWarmInputStamp_.load(std::memory_order_relaxed);
    if (!imagePageDisplayed) {  // image pages already displayed (double-fast + grayscale planes)
      renderStatusBar();
      // A cleanup refresh is never overlapped: its preconditioning must run before the planes.
      if (textAa && (pagesUntilFullRefresh <= 1 || !overlapRefresh)) {
        ReaderUtils::displayGrayBaseWithRefreshCycle(renderer, pagesUntilFullRefresh);
      } else {
        ReaderUtils::displayWithRefreshCycle(renderer, pagesUntilFullRefresh, overlapRefresh);
      }
    }
    // A blocking base (no overlap window): the grays go up right behind it, ahead of the tail's
    // next-page work, so they land as soon after the text as on a horizontal page. The pass checks
    // for input between its steps, so a turn pressed meanwhile is not held behind it.
    if (textAa && !overlapRefresh) {
      imageWarmStampSnapshot_ = grayInputStamp;
      renderVerticalGrayPlanes(/*withText=*/true, /*withImages=*/false);
    }
    // A vertical page counts as rendered too: the book becomes Continue Reading / Recent once
    // it has shown one (rememberBookOnceRendered).
    markPageRendered();
    runPostRenderTail(viewportWidth, viewportHeight, /*vertical=*/true, 0, 0);

    // End of the overlap window. Everything past this point may draw: the popups below, the
    // screenshot's framebuffer read, and the image warm's cache decode.
    if (overlapRefresh || imagePageRefreshAsync) renderer.waitRefreshComplete();

    if (textAa && overlapRefresh) {
      imageWarmStampSnapshot_ = grayInputStamp;  // a key pressed since the render abandons the grays
      renderVerticalGrayPlanes(/*withText=*/true, /*withImages=*/false);
    }

    finishPageRender(viewportWidth, viewportHeight);
    return;
  }

  // --- Horizontal text mode path (existing) ---
  if (failedSectionSpineIndex == currentSpineIndex) {
    // This spine index already failed to build this session -- show a real error instead of
    // silently re-attempting the same expensive build every render (see failedVerticalSpineIndex).
    renderer.clearScreen();
    renderer.drawCenteredText(UI_12_FONT_ID, 300, tr(STR_PAGE_LOAD_ERROR), true, EpdFontFamily::BOLD);
    renderStatusBar();
    renderer.displayBuffer();
    automaticPageTurnActive = false;
    showPendingSyncSaveError();
    return;
  }

  if (!section) {
    idlePrewarmOffset = 0;
    const auto filepath = epub->getSpineItem(currentSpineIndex).href;
    LOG_DBG("ERS", "Loading file: %s, index: %d", filepath.c_str(), currentSpineIndex);
    prewarmedHPage_ = -1;  // fresh section: any page warmed for the previous one is stale
    // makeUniqueNoThrow, not bare new: with -fno-exceptions a failed new aborts the firmware
    // instead of returning null, and this allocation can land on a badly fragmented heap.
    section = makeUniqueNoThrow<Section>(epub, currentSpineIndex, renderer);
    buildGeneration_++;
    if (!section) {
      LOG_ERR("ERS", "OOM allocating Section");
      // Mark this spine failed so render() stops retrying the same allocation every frame --
      // the same guard the build-failure path uses to avoid an infinite indexing/error loop.
      failedSectionSpineIndex = currentSpineIndex;
      renderer.clearScreen();
      renderer.drawCenteredText(UI_12_FONT_ID, 300, tr(STR_PAGE_LOAD_ERROR), true, EpdFontFamily::BOLD);
      renderStatusBar();
      renderer.displayBuffer();
      automaticPageTurnActive = false;
      showPendingSyncSaveError();
      return;
    }

    // Fresh section, fresh chance: a failed lazy extension start in a previous
    // section must not suppress watermark-triggered rebuilds for this one.
    partialRebuildStartFailed = false;

    // A finalized cache serves every page as-is. A partial cache (suspended build from a
    // previous session) serves its pages instantly too, but a build must still run to lay
    // out the rest -- it re-parses from the top in the background (HTML already cached,
    // pages are deterministic) and finalizes, so the partial machinery retires itself.
    const bool cacheLoaded = section->loadSectionFile(renderSpec);
    if (cacheLoaded) {
      // Matching render params means identical pagination, so the saved page number is valid
      // as-is: consume any pending settings-change reposition. Without this, a chapter total
      // saved while the section was still building (i.e. a watermark, not the real count)
      // would remap the resume page against the finalized count and teleport the reader.
      cachedChapterTotalPageCount = 0;
      cachedVisibleTextOffset.reset();
    }
    const bool cacheComplete = cacheLoaded && !section->isPartial();
    // Land this render by content offset when one applies. An explicit bookmark jump
    // (pendingOffsetJump) always wins -- it is a deliberate navigation to a stored content anchor.
    // Otherwise fall back to the settings-change reposition: read after the cache-hit reset above,
    // a spec match means the saved page number still names the same content so there is nothing to
    // reposition, while a page jump or fragment anchor is a deliberate navigation that outranks it.
    const bool explicitOffsetJump = pendingOffsetJump.has_value();
    const std::optional<uint32_t> offsetJump =
        explicitOffsetJump ? pendingOffsetJump
        : (pendingPageJump.has_value() || !pendingAnchor.empty() || currentSpineIndex != cachedSpineIndex)
            ? std::nullopt
            : cachedVisibleTextOffset;
    if (!cacheComplete) {
      if (section->isPartial()) {
        LOG_DBG("ERS", "Partial cache found (%d pages), resuming build...", section->pageCount);
      } else {
        LOG_DBG("ERS", "Cache not found, building...");
      }

      // Jumps that need the final pagination or the anchor map -- explicit page jumps,
      // fragment anchors, percent jumps, and cross-setting progress repositioning -- can't
      // resolve their landing page until the whole chapter is laid out, so they take the full
      // (blocking) build with the indexing popup. Everything else -- plain forward reads, resume,
      // and explicit page jumps -- only needs a specific page, so it builds incrementally to that
      // page and finishes the rest in loop(). The settings-change reposition (cachedChapterTotal*)
      // is NOT a full-build trigger: it's deferred to applyDeferredReposition() once the real page
      // count is known, so it never blocks the first page.
      // Only a percent jump truly needs the whole chapter up front (percent -> page needs the final
      // page count). Anchor jumps (TOC / chapter select / footnotes) resolve incrementally below --
      // the anchor is recorded as its page is laid out, so a chapter-top anchor lands on page 0
      // without indexing the whole chapter.
      const bool needsFullBuild = pendingPercentJump;
      if (needsFullBuild) {
        GUI.drawPopup(renderer, tr(STR_INDEXING));
        // The popup's own refresh is a plain FAST, so force the page that replaces it onto the HALF
        // ghost-cleanup path -- otherwise the "INDEXING" text ghosts under the rendered page.
        pagesUntilFullRefresh = 1;
        // No popup redraws while the framebuffer is lent to the build below;
        // the panel holds the popup displayed above (e-ink is persistent).
        const auto popupFn = [this]() {
          if (renderer.hasFrameBuffer()) GUI.drawPopup(renderer, tr(STR_INDEXING));
        };
        if (!makeRoomForChapterBuild()) {
          section.reset();
          showBuildError(tr(STR_BT_BUILD_REFUSED));
          return;
        }
        // Lend the framebuffer's 48 KB to the blocking full build; restored
        // (white) at scope exit, and the page render below redraws everything.
        GfxRenderer::FrameBufferLoan loan(renderer);
        if (!section->createSectionFile(renderSpec, popupFn)) {
          LOG_ERR("ERS", "Failed to persist page data to SD");
          section.reset();
          loan.end();  // restore before anything draws
          showBuildError();
          return;
        }
        loan.end();
      } else {
        // Lay out just enough to show the landing page; loop() builds the rest behind it. Show the
        // indexing popup up front only when the build will actually be slow: a large spine (its
        // whole HTML must be inflated before page 1 can lay out -- the giant single-spine case), or
        // a deep resume/jump that must lay out many pages to reach the landing page. Tiny sections
        // build in a blink and stay popup-free.
        const int target = pendingPageJump.has_value() ? *pendingPageJump : (nextPageNumber < 0 ? 0 : nextPageNumber);
        const bool anchorJump = !pendingAnchor.empty();

        // Landing well inside a partial: the page (or anchor, via the on-disk map) is already
        // servable, so don't restart the extension build now -- it re-lays out the WHOLE chapter
        // from page 0 (minutes of background CPU + SD writes on a giant spine), pure waste when
        // the reader never nears the watermark this session. loop() starts it lazily once the
        // reader is within PARTIAL_REBUILD_START_MARGIN pages of the watermark.
        if (section->isPartial() &&
            (anchorJump ? section->getPageForAnchor(pendingAnchor).has_value()
                        : target + PARTIAL_REBUILD_START_MARGIN < static_cast<int>(section->pageCount))) {
          LOG_DBG("ERS", "Partial covers target %d of %d; deferring extension build", target, section->pageCount);
        } else {
          const size_t spineBytes =
              epub->getCumulativeSpineItemSize(currentSpineIndex) -
              (currentSpineIndex > 0 ? epub->getCumulativeSpineItemSize(currentSpineIndex - 1) : 0);
          // Popup only when the build will actually be slow: a big spine whose HTML still needs
          // inflating (the multi-second cost), or a deep page target. A reopen with cached HTML builds
          // fast, so no popup -- that's what made an already-indexed book look like it was reindexing.
          // A partial cache that already covers the target page shows it instantly: never popup.
          const bool willInflate = !section->hasHtmlCache();
          bool showPopup;
          if (anchorJump) {
            // An anchor jump's cost is bounded by the anchor's page, not `target`. An anchor already
            // in the on-disk map (partial or finalized cache) lands instantly: no popup. Otherwise it
            // lies beyond the indexed watermark and the build may lay out the whole spine to find it,
            // so gate on spine size alone -- laying out a big spine takes seconds even with cached
            // HTML. Ordinary chapter-top TOC jumps resolve on page 0 and stay popup-free.
            showPopup = !section->findAnchor(pendingAnchor).has_value() && spineBytes > BUILD_POPUP_BYTE_THRESHOLD;
          } else {
            const bool targetAvailable = target < static_cast<int>(section->pageCount);
            showPopup = !targetAvailable && ((spineBytes > BUILD_POPUP_BYTE_THRESHOLD && willInflate) ||
                                             target > BUILD_POPUP_PAGE_THRESHOLD);
          }
          if (showPopup) {
            GUI.drawPopup(renderer, tr(STR_INDEXING));
            // HALF-clear the popup when the page replaces it, else "INDEXING" ghosts under the page.
            pagesUntilFullRefresh = 1;
          }
          // Mid-build popup surfacing for slow builds the predictive gates can't
          // see (image extraction/probing inside a single page, or any chunk
          // overrunning the deadline). The parser fires the callback before the
          // first image probe; buildPopupPending gates it to this blocking phase
          // so a background build in loop() can never draw over a displayed page.
          buildPopupPending = !showPopup;
          // Building can need a large single contiguous allocation (e.g. the zip inflate window) --
          // free the font decompressor's buffers (hot group + glyph slab) first to hand that
          // headroom to the build, same rationale as the identical call on the vertical-mode build
          // path above.
          releaseReloadableMemory();

          if (!makeRoomForChapterBuild()) {
            section.reset();
            buildPopupPending = false;
            showBuildError(tr(STR_BT_BUILD_REFUSED));
            return;
          }

          const unsigned long buildStartMs = millis();
          bool started;
          {
            // Lend the framebuffer's 48 KB to startBuild only (the spine HTML
            // inflation peak). The chunk loop below runs without it so the popup
            // can draw mid-build; background chunks never had the loan either.
            GfxRenderer::FrameBufferLoan loan(renderer);
            started = startSectionBuild(renderSpec, [this] { showBuildPopup(); });
          }
          if (!started) {
            LOG_ERR("ERS", "Failed to start section build");
            failedSectionSpineIndex = currentSpineIndex;
            section.reset();
            buildPopupPending = false;
            showBuildError();
            return;
          }
          while (!section->isBuildComplete() &&
                 (anchorJump               ? !section->findAnchorDuringBuild(pendingAnchor)
                  : offsetJump.has_value() ? !section->buildReachedVisibleTextOffset(*offsetJump)
                                           : static_cast<int>(section->pageCount) <= target)) {
            // Anchor jump: build until the anchor's page is laid out (usually page 0), checking a
            // partial's on-disk anchor map too so an already-indexed anchor resolves immediately.
            // Re-pagination: build until the content the reader was on has been laid out. Costs the
            // same parse work as the old page target did -- it is the same content -- but it stops
            // at the right place, so the landing page is known before anything is drawn.
            // Otherwise: build until the target page exists. loop() builds the rest behind it.
            if (buildPopupPending && millis() - buildStartMs >= BUILD_POPUP_DEADLINE_MS) {
              // The predictive gates guessed fast but the build blew the silent budget.
              showBuildPopup();
            }
            // The render lock is held for the whole build, so the main loop
            // cannot power the EEGO A4 panel down; left powered it fuzzes.
            if (BoardConfig::isEegoA4()) display.controllerIdle();
            if (!section->buildSomeMore(BUILD_PAGES_PER_CHUNK)) {
              LOG_ERR("ERS", "Failed during incremental section build");
              failedSectionSpineIndex = currentSpineIndex;
              section.reset();
              buildPopupPending = false;
              showBuildError();
              return;
            }
          }
          buildPopupPending = false;
        }
      }
    } else {
      LOG_DBG("ERS", "Cache found, skipping build...");
    }

    section->loadSectionFootnotes(sectionFootnotes);
    if (!sectionFootnotes.empty()) {
      LOG_DBG("ERS", "Chapter footnotes: %u", static_cast<unsigned>(sectionFootnotes.size()));
    }

    if (pendingPageJump.has_value()) {
      // A jump past the watermark of a still-building section is legitimate -- render()'s
      // build pump lays out the rest. Only a finished section can clamp.
      if (section->isBuilding()) {
        section->currentPage = *pendingPageJump;
      } else if (section->pageCount == 0) {
        section->currentPage = 0;
      } else if (*pendingPageJump >= section->pageCount) {
        section->currentPage = section->pageCount - 1;
      } else {
        section->currentPage = *pendingPageJump;
      }
      pendingPageJump.reset();
    } else {
      section->currentPage = nextPageNumber;
      if (section->currentPage < 0) {
        section->currentPage = 0;
      }
    }

    // The chapter re-paginated, so nextPageNumber above named the old pagination's page.
    // The build loop stopped once this offset was laid out, so resolve it now, before the
    // first draw. Leaving it to applyDeferredReposition() is what made the stale page paint
    // first and then jump when the background build finished the chapter.
    if (offsetJump.has_value()) {
      if (const auto offsetPage = section->getPageForVisibleTextOffset(*offsetJump)) {
        section->currentPage = *offsetPage;
        // This anchor has now established the landing page. It must not be
        // applied again by applyDeferredReposition() after a background build
        // finishes, or it would undo page turns made during that build.
        clearDeferredReposition();
      }
    }
    if (explicitOffsetJump) {
      // An explicit bookmark/sync target supersedes any stale session-start
      // resume anchor even when its offset cannot be resolved (for example an
      // empty chapter).
      clearDeferredReposition();
    }
    pendingOffsetJump.reset();  // one-shot explicit jump: consumed on this render

    if (!pendingAnchor.empty()) {
      // Resolve from the pages laid out so far and/or the on-disk map (finalized or partial).
      const auto page = section->findAnchor(pendingAnchor);
      if (page) {
        section->currentPage = *page;
        LOG_DBG("ERS", "Resolved anchor '%s' to page %d", pendingAnchor.c_str(), *page);
      } else {
        LOG_DBG("ERS", "Anchor '%s' not found in section %d", pendingAnchor.c_str(), currentSpineIndex);
      }
      pendingAnchor.clear();
    }

    if (pendingPercentJump && section->pageCount > 0) {
      // Apply the pending percent jump now that we know the new section's page count.
      section->currentPage = pageForSpineProgress(pendingSpineProgress, section->pageCount);
      pendingPercentJump = false;
    }
  }

  // The two loops below build on until the page to show exists.
  if ((section->isPartial() || section->isBuilding()) && section->currentPage >= static_cast<int>(section->pageCount) &&
      !makeRoomForChapterBuild()) {
    section.reset();
    showBuildError(tr(STR_BT_BUILD_REFUSED));
    return;
  }

  // Extend the build to the requested page if needed (for partials and in-progress builds).
  // This runs every render, so it covers both the first page and any forward turn that gets
  // ahead of the background builder; pages already built do no work here.
  //
  // Crossing a partial's watermark before the extension rebuild has caught up means a
  // synchronous wait spanning the remaining prefix re-layout -- potentially tens of
  // seconds on a giant spine. Show the indexing popup so it isn't a silent freeze
  // (the page that replaces it takes the HALF ghost-cleanup path). Ordinary window
  // catch-ups on a non-partial build are a page or two and stay popup-free.
  if (section->isPartial() && section->currentPage >= static_cast<int>(section->pageCount)) {
    GUI.drawPopup(renderer, tr(STR_INDEXING));
    pagesUntilFullRefresh = 1;
  }
  while (section->isPartial() && section->currentPage >= static_cast<int>(section->pageCount)) {
    // Start a build to extend a partial toward the requested page.
    if (!section->isBuilding() && !startSectionBuild(renderSpec)) {
      LOG_ERR("ERS", "Failed to start partial extension build");
      section.reset();
      showBuildError();
      return;
    }
    // Extend until either the target page exists or the build completes.
    while (!section->isBuildComplete() && section->currentPage >= static_cast<int>(section->pageCount)) {
      if (!section->buildSomeMore(BUILD_PAGES_PER_CHUNK)) {
        LOG_ERR("ERS", "Failed during incremental section build");
        section.reset();
        showBuildError();
        return;
      }
    }
  }
  // For an in-progress incremental build, make sure the page we're about to show has been laid out.
  if (section->isBuilding()) {
    // Same reasoning as the partial extension above: a catch-up of a page or two is quick and
    // stays silent, but a long one is a multi-second freeze on a blank screen and needs to say
    // what it is doing. Toggling a book between vertical and horizontal is exactly that case:
    // the two modes use different viewport heights, so the cache fails its parameter check and
    // the rebuild starts at page 0 while the reader is deep in the chapter. That path showed no
    // indexing popup at all.
    constexpr int kSilentCatchUpPages = 4;
    if (section->currentPage - static_cast<int>(section->pageCount) > kSilentCatchUpPages) {
      GUI.drawPopup(renderer, tr(STR_INDEXING));
      // The popup refreshes FAST, so force the page replacing it onto the HALF ghost-cleanup
      // path or "INDEXING" ghosts under the text.
      pagesUntilFullRefresh = 1;
    }
    while (!section->isBuildComplete() && section->currentPage >= static_cast<int>(section->pageCount)) {
      if (!section->buildSomeMore(BUILD_PAGES_PER_CHUNK)) {
        LOG_ERR("ERS", "Failed during incremental section build");
        section.reset();
        showBuildError();
        return;
      }
    }
  }

  // The requested page is now as built as it will get. If it still lands past the end,
  // clamp to the last real page: the UINT16_MAX "last page" sentinel from backward chapter
  // navigation, an explicit jump beyond a finished chapter, or a stale saved position.
  // Guarded on !isBuilding() because a still-building section's pageCount is only the current
  // watermark (not the final count) and has already been driven far enough by the loops above.
  if (!section->isBuilding() && section->pageCount > 0 &&
      section->currentPage >= static_cast<int>(section->pageCount)) {
    section->currentPage = section->pageCount - 1;
  }

  // Apply a deferred settings-change reposition now that the real page count is known (a no-op for
  // a plain resume / unchanged pagination). If still building, this defers to loop() on completion.
  applyDeferredReposition();

  renderer.clearScreen();

  if (section->pageCount == 0) {
    LOG_DBG("ERS", "No pages to render");
    renderer.drawCenteredText(UI_12_FONT_ID, 300, tr(STR_EMPTY_CHAPTER), true, EpdFontFamily::BOLD);
    renderStatusBar();
    renderer.displayBuffer();
    pageBufferStale = false;
    automaticPageTurnActive = false;
    showPendingSyncSaveError();
    return;
  }

  if (section->currentPage < 0 || section->currentPage >= section->pageCount) {
    LOG_DBG("ERS", "Page out of bounds: %d (max %d)", section->currentPage, section->pageCount);
    renderer.drawCenteredText(UI_12_FONT_ID, 300, tr(STR_OUT_OF_BOUNDS), true, EpdFontFamily::BOLD);
    renderStatusBar();
    renderer.displayBuffer();
    automaticPageTurnActive = false;
    showPendingSyncSaveError();
    return;
  }

  updateBookmarkFlag();

  {
    // Unified page read: the in-progress build's in-RAM table if it has reached the page,
    // otherwise the on-disk file (finalized section, or a partial from a previous session).
    auto p = section->loadPage(section->currentPage);
    if (!p) {
      LOG_ERR("ERS", "Failed to load page %d of %u from SD - clearing section cache", section->currentPage,
              static_cast<unsigned>(section->pageCount));
      automaticPageTurnActive = false;
      // Retrying rebuilds a transiently corrupt section and usually recovers, but a page that keeps
      // failing would loop forever on a blank screen, so bound the retries before giving up.
      const bool giveUp = ++pageLoadRetryCount > MAX_PAGE_LOAD_RETRIES;
      // Abandon (not suspend) any active build BEFORE clearing: clearCache deletes the files,
      // and the destructor's suspend would otherwise commit tables into a deleted handle.
      section->abandonBuild();
      section->clearCache();
      section.reset();
      if (giveUp) {
        LOG_ERR("ERS", "Page load retry limit reached, aborting");
        pageLoadRetryCount = 0;  // Reset so a later user-initiated navigation can try afresh
        renderer.clearScreen();
        renderer.drawCenteredText(UI_12_FONT_ID, 300, tr(STR_PAGE_LOAD_ERROR), true, EpdFontFamily::BOLD);
        renderer.displayBuffer();
        showPendingSyncSaveError();
        return;
      }
      requestUpdate();  // Try again after clearing cache
      showPendingSyncSaveError();
      return;
    }
    pageLoadRetryCount = 0;  // Reset the retry counter once a page loads cleanly

    // A page that loads without error but draws nothing is indistinguishable from a render
    // fault on screen, so name it. Only the fault is logged -- this runs on every page turn.
    if (p->elements.empty()) {
      LOG_ERR("ERS", "Page %d of %u loaded with 0 elements (building=%d partial=%d complete=%d)", section->currentPage,
              static_cast<unsigned>(section->pageCount), section->isBuilding() ? 1 : 0, section->isPartial() ? 1 : 0,
              section->isBuildComplete() ? 1 : 0);
    }

    // Cache this page's content offset (read alongside the page, no extra file open) so
    // saveProgress and addBookmark can use it without reopening section.bin.
    currentPageVisibleOffset = p->visibleTextOffset;

    // Collect footnotes from the loaded page
    currentPageFootnotes = std::move(p->footnotes);
    if (!currentPageFootnotes.empty()) {
      LOG_DBG("ERS", "Page footnotes: %u (first '%s')", static_cast<unsigned>(currentPageFootnotes.size()),
              currentPageFootnotes[0].number);
    }
    currentPageLinks = std::move(p->links);
    currentPageLinkMarginLeft = orientedMarginLeft;
    currentPageLinkMarginTop = orientedMarginTop;

    const auto start = millis();
    const uint32_t currentKey =
        (static_cast<uint32_t>(currentSpineIndex) << 16) | static_cast<uint16_t>(section->currentPage);
    const bool grayscaleRefineOnly =
        requestedImageRefine_.exchange(NO_IMAGE_REFINE, std::memory_order_relaxed) == currentKey;
    renderContents(std::move(p), orientedMarginTop, orientedMarginRight, orientedMarginBottom, orientedMarginLeft,
                   /*glyphsAlreadyWarm=*/prewarmedHPage_ == section->currentPage, grayscaleRefineOnly);
    LOG_DBG("ERS", "Rendered page in %dms", millis() - start);
    lastRenderCompleteMs = millis();
    markPageRendered();
  }
  runPostRenderTail(viewportWidth, viewportHeight, /*vertical=*/false, orientedMarginLeft, orientedMarginTop);
  finishPageRender(viewportWidth, viewportHeight);
}

void EpubReaderActivity::finishPageRender(const uint16_t viewportWidth, const uint16_t viewportHeight) {
  if (pendingSyncSaveError) {
    pendingSyncSaveError = false;
    GUI.drawPopup(renderer, tr(STR_SAVE_PROGRESS_FAILED));
  }

  // The page is in the framebuffer: a panel picked from the menu may now open over it.
  if (panelAfterRender.load(std::memory_order_relaxed) != PanelAfterRender::None) {
    panelPageReady.store(true, std::memory_order_release);
  }

  if (pendingScreenshot) {
    pendingScreenshot = false;
    ScreenshotUtil::takeScreenshot(renderer);
  }

  if (showBookmarkMessage) {
    GUI.drawPopup(renderer, bookmarkRemoved ? tr(STR_BOOKMARK_REMOVED) : tr(STR_BOOKMARK_ADDED));
  }

  // Warm the NEXT page's image pixel cache while this page is on screen, so landing on a full-page
  // illustration is a cache read + FAST pass instead of a multi-second decode. Cancellable per
  // decode block the moment any input or queued render arrives.
  // Not while a vertical chapter is still building between frames: a decode needs the heap it lays out in.
  if (!verticalBuildInProgress_.load(std::memory_order_relaxed)) warmNextPageImageCache(viewportWidth, viewportHeight);

  if (showDictionaryMessage) {
    GUI.drawPopup(renderer, tr(STR_DICT_NO_DICT_SET));
  }

  // Glyphs of a damaged .cpfont draw as blanks; say why, once per loaded font.
  if (SdCardFont::takeCorruptGlyphNotice()) {
    showFontDamagedMessage = true;
    fontDamagedMessageTime = millis();
  }
  if (showFontDamagedMessage) {
    GUI.drawPopup(renderer, tr(STR_FONT_DAMAGED));
  }

  if (showClippingMessage) {
    GUI.drawPopup(renderer, I18N.get(clippingMessage));
  }

  pageBufferStale = false;  // the page is back in the framebuffer

  // Toolbar menu: overlay the toolbar / panel on top of the freshly rendered page.
  if (overlayDrawn() && usesToolbarMenu()) {
    // The page just re-rendered under the overlay: refresh the snapshot that
    // backs panel->toolbar restores (any previous copy is stale). Not while the
    // chapter is still being built in slices (a live Text/Page change) on a board
    // without PSRAM: the copy would take the heap the build needs, and the panels
    // re-render the page without one. With PSRAM the copy lives there.
    const bool building = verticalBuildInProgress_.load(std::memory_order_relaxed) ||
                          (verticalSection && verticalSection->isBuilding()) || (section && section->isBuilding());
    if (building && !HalMemory::hasPsram()) {
      discardOverlayPage();
    } else {
      overlayPageStored = renderer.storeBwBuffer(OVERLAY_SNAPSHOT_HEADROOM);
    }
    renderOverlay();
    owedOverlayOp_.store(static_cast<uint8_t>(OwedOverlayOp::None));  // painted: an owed paint would repeat it
    // An open option picker rides on top of the freshly drawn panel.
    if (overlayPopup.isActive()) overlayPopup.render(renderer);
    // FAST, same as openOverlay: HALF's inverting pass flashes the sheet
    // (white, in night mode) on every repaint under an open panel. Any AA
    // residue a FAST differential leaves under the chrome has not shown in
    // practice; restore a HALF cleanup here if text ever visibly ghosts
    // through the sheet (see #2190 for the mechanism).
    pushOverlayRefresh();
  }
}

int EpubReaderActivity::builtChapterPageCount(const int spineIndex, const uint16_t viewportWidth,
                                              const uint16_t viewportHeight) const {
  if (useVerticalText()) {
    VerticalSection built(epub, spineIndex, renderer);
    return built.loadSectionFile(readerSpec(viewportWidth, viewportHeight)) ? built.pageCount : -1;
  }
  // A partial file counts as unbuilt: its page count is only a watermark.
  Section built(epub, spineIndex, renderer);
  return built.loadSectionFile(readerSpec(viewportWidth, viewportHeight)) && !built.isPartial() ? built.pageCount : -1;
}

EpubReaderActivity::SilentBuildResult EpubReaderActivity::buildChapterSilently(const int spineIndex,
                                                                               const uint16_t viewportWidth,
                                                                               const uint16_t viewportHeight) {
  if (useVerticalText()) {
    VerticalSection next(epub, spineIndex, renderer);
    next.setBuildCancelHook(this, &EpubReaderActivity::imageWarmShouldCancel);
    if (next.createSectionFile(readerSpec(viewportWidth, viewportHeight))) {
      return SilentBuildResult::Built;
    }
    // A cancelled vertical build persists nothing: the next attempt starts clean.
    return next.lastBuildCancelled() ? SilentBuildResult::Cancelled : SilentBuildResult::Failed;
  }
  // The horizontal build is incremental: lay it out in short slices and check for input between
  // them. On a cancel the Section's destructor keeps the pages laid out so far as a partial file,
  // so the work is not lost (see Section::suspendBuild).
  constexpr uint32_t SLICE_MS = 50;
  const ReaderRenderSpec spec = readerSpec(viewportWidth, viewportHeight);
  Section next(epub, spineIndex, renderer);
  // Load an existing partial into THIS instance before building over it: suspendBuild() keeps the
  // larger of the old partial and the new pages only when it knows the partial is there, so a
  // cancelled retry never shrinks the persisted watermark.
  next.loadSectionFile(spec);
  if (!next.startBuild(spec)) return SilentBuildResult::Failed;
  while (!next.isBuildComplete()) {
    if (imageWarmShouldCancel(this)) return SilentBuildResult::Cancelled;
    if (!next.buildSomeMore(0, SLICE_MS)) return SilentBuildResult::Failed;
  }
  return SilentBuildResult::Built;
}

void EpubReaderActivity::silentIndexNextChapterIfNeeded(const uint16_t viewportWidth, const uint16_t viewportHeight) {
  const bool vertical = useVerticalText();
  if (!epub) return;
  // Fire over the last few pages, and on short chapters (image-only illustration chapters are
  // one page each -- with a penultimate-page-only trigger a run of them showed the Indexing popup
  // on every page turn). The window must be wide enough for SEVERAL attempts, not one: the heap
  // gate below rejects on transient fragmentation (observed: maxAlloc 69620 on one turn, 114676 two
  // turns later), so a single-attempt window loses the chapter to that sampling noise and the
  // transition pays a multi-second foreground build. Only the first attempt to pass does any work.
  constexpr int SILENT_INDEX_WINDOW_PAGES = 5;
  int currentPage = 0;
  int pageCount = 0;
  if (vertical) {
    if (!verticalSection) return;
    currentPage = verticalSection->currentPage;
    pageCount = verticalSection->pageCount;
  } else {
    // Never while this chapter is still building: the silent build would fight it for the heap
    // and the RenderLock, and loop() has more of this chapter to lay out first.
    if (!section || section->isBuilding()) return;
    currentPage = section->currentPage;
    pageCount = section->pageCount;
  }
  if (pageCount < 1 || currentPage < pageCount - SILENT_INDEX_WINDOW_PAGES) return;

  // A skip or cancel below set a backoff: retrying every tick releases the font caches each time
  // (cold glyphs on the next turn), and a reader paging through a chapter's closing pages would
  // restart the build on every turn so it never reaches the end. One attempt per window is plenty.
  if (silentIndexBackoffUntilMs_ != 0 && millis() < silentIndexBackoffUntilMs_) return;

  // The first unbuilt chapter ahead, looking past one already-built one-page chapter: a full-page
  // illustration is read in a second, too briefly for the build after it to run there, so the
  // chapter behind it has to be built from here.
  int nextSpineIndex = currentSpineIndex + 1;
  for (int ahead = 0;; ahead++) {
    if (nextSpineIndex < 0 || nextSpineIndex >= epub->getSpineItemsCount()) return;
    const int built = builtChapterPageCount(nextSpineIndex, viewportWidth, viewportHeight);
    if (built < 0) break;
    if (ahead > 0 || built > 1) return;
    nextSpineIndex++;
  }

  // Do NOT add a heap pre-gate above the release below. Free heap while reading sits near the
  // vertical floor (~95K) and the release is worth ~40-50K, so any pre-release check rejects
  // attempts that would have passed. Skipping a release costs ~250ms; the foreground build a missed
  // index causes costs 5-13s. The build runs at the worst heap moment -- right after a page render,
  // with the glyph slab warm and the current chapter resident -- so it gets the font memory first.
  // This is why the call runs BEFORE the idle glyph warm: the release empties the mini-font cache.
  releaseReloadableMemory();

  // Post-release gate. Vertical (the most memory-hungry build in the reader): if the largest
  // block is STILL small the build runs degraded -- observed at maxAlloc=63476: styled blocks
  // skipped, glyphs dropped, the section stamped stale the moment it was written. Leave it unbuilt:
  // a roomier tick retries, and the foreground open (which frees more first) builds it properly.
  constexpr uint32_t SILENT_VBUILD_MIN_ALLOC = 96 * 1024;
  constexpr uint32_t SILENT_INDEX_BACKOFF_MS = 1500;  // well under WINDOW * a turn (~600 ms)
  // Horizontal: below this the build would inflate in the lent framebuffer, leaving it white under
  // the page this tail has just drawn. The foreground build on arrival lends safely instead.
  const uint32_t minAlloc = vertical ? SILENT_VBUILD_MIN_ALLOC : Section::INFLATE_HEAP_NEEDED;
  if (ESP.getMaxAllocHeap() < minAlloc) {
    LOG_DBG("ERS", "Silent index skipped, heap too tight (maxAlloc=%u)", ESP.getMaxAllocHeap());
    silentIndexBackoffUntilMs_ = millis() + SILENT_INDEX_BACKOFF_MS;
    return;
  }
  silentIndexBackoffUntilMs_ = 0;

  LOG_DBG("ERS", "Silently indexing chapter %d (%s, maxAlloc=%u)", nextSpineIndex, vertical ? "vertical" : "horizontal",
          ESP.getMaxAllocHeap());
  // The build owns the render task for as long as it runs -- up to 18 s on a 282-page vertical
  // chapter, measured. Like every other tail task it yields the task back on a button press; the
  // foreground build that then runs early-renders, so the reader sees the page in seconds.
  imageWarmStampSnapshot_ = imageWarmInputStamp_.load(std::memory_order_relaxed);
  switch (buildChapterSilently(nextSpineIndex, viewportWidth, viewportHeight)) {
    case SilentBuildResult::Built:
      break;
    case SilentBuildResult::Cancelled:
      LOG_DBG("ERS", "Silent index of chapter %d cancelled by input", nextSpineIndex);
      silentIndexBackoffUntilMs_ = millis() + SILENT_INDEX_BACKOFF_MS;
      break;
    case SilentBuildResult::Failed:
      LOG_ERR("ERS", "Failed silent indexing for chapter: %d", nextSpineIndex);
      break;
  }
}

bool EpubReaderActivity::applyDeferredReposition() {
  if ((!cachedVisibleTextOffset.has_value() && cachedChapterTotalPageCount == 0) || !section || section->isBuilding()) {
    return false;
  }
  bool changed = false;
  // Re-derive the page from the saved content offset after a settings reflow.
  // Older 4/6-byte progress files retain the page-fraction fallback.
  if (currentSpineIndex == cachedSpineIndex) {
    const int newPage = repaginatedPage(
        section->currentPage, section->pageCount,
        cachedVisibleTextOffset ? section->getPageForVisibleTextOffset(*cachedVisibleTextOffset) : std::nullopt,
        cachedChapterTotalPageCount);
    if (newPage != section->currentPage) {
      section->currentPage = newPage;
      changed = true;
    }
    // Repaginated: even an unmoved page NUMBER now holds shifted content, and the panel still
    // shows the old layout. A mid-cycle FAST's weak DU erase leaves that old layout crisply
    // superimposed under the new one (photographed on device); take the absolute HALF pass.
    pagesUntilFullRefresh = 1;
  }
  clearDeferredReposition();
  return changed;
}

void EpubReaderActivity::clearDeferredReposition() {
  cachedChapterTotalPageCount = 0;
  cachedVisibleTextOffset.reset();
}

// Speculative + bookkeeping work that runs while the finished page is on screen. Order and gating
// here are load-bearing; see nextTurnAlreadyRequested() in the header for the rule.
void EpubReaderActivity::runPostRenderTail(const uint16_t viewportWidth, const uint16_t viewportHeight,
                                           const bool vertical, const int marginLeft, const int marginTop) {
  const bool skimming = nextTurnAlreadyRequested();

  // FIRST, and never gated. Builds the next chapter's section cache while the last pages of this
  // one are on screen; without it a chapter transition pays a multi-second foreground build with
  // an Indexing popup. It only does work on a chapter's closing pages -- which are exactly the
  // pages a reader skims through, so gating it on `skimming` suppressed it whenever it mattered.
  //
  // Must precede the warm below: it calls releaseAllFontMemory() before building, which empties
  // the mini-font cache and would discard a warm done first.
  //
  // Nothing speculative while this chapter's own vertical build is still running between frames:
  // its working set is resident, and every allocation here fragments the heap it lays out in
  // (device log: a tail running between slices left the build dropping text, 636 pages for 368).
  const bool chapterBuilding = verticalBuildInProgress_.load(std::memory_order_relaxed);
  if (!chapterBuilding) silentIndexNextChapterIfNeeded(viewportWidth, viewportHeight);

  // The build above can run for seconds. Input may have arrived after the first sample, so check
  // again before starting another speculative SD/font operation in front of that request.
  const bool skipPrewarm = skimming || chapterBuilding || nextTurnAlreadyRequested();

  // Warm the neighbouring page's glyphs so the next turn renders from RAM instead of paying the
  // scan plus SD bulk load at button time. Direction-adaptive: the next page after a forward
  // turn, the previous after a backward one.
  //
  // Gated on `skimming`: this prepares a page a rapidly-paging reader will skip past, and it runs
  // on the render task, so it delays the turn being waited on (~430ms, mostly the mini-kern
  // build).
  const bool forward = lastTurnForward_.load(std::memory_order_relaxed);
  if (vertical) {
    const bool pageChanged = renderedVPage_ != lastRenderedVPage_;
    lastRenderedVPage_ = renderedVPage_;
    const int warmTarget = forward ? renderedVPage_ + 1 : renderedVPage_ - 1;
    if (!skipPrewarm && pageChanged && warmTarget >= 0 && warmTarget < verticalSection->pageCount) {
      prewarmedVPage_ = -1;
      if (const VerticalPage* np = verticalSection->getPage(warmTarget); np && !np->isImagePage()) {
        if (prewarmVerticalPageGlyphs(*np)) prewarmedVPage_ = warmTarget;
      }
    }
  } else {
    prewarmedHPage_ = -1;
    // Warming loads an extra page transiently, so take the classic cold turn when the largest
    // free block is tight.
    constexpr uint32_t IDLE_WARM_MIN_ALLOC = 32 * 1024;
    const int warmTarget = forward ? section->currentPage + 1 : section->currentPage - 1;
    if (auto* fcm = renderer.getFontCacheManager(); fcm && !skipPrewarm &&
                                                    ESP.getMaxAllocHeap() >= IDLE_WARM_MIN_ALLOC && warmTarget >= 0 &&
                                                    warmTarget < section->pageCount) {
      if (auto np = section->loadPageAt(warmTarget)) {
        // createPrewarmScope() clears the cache in its constructor, freeing the MAX_PAGE_SLOTS
        // page-buffer slots, so for SD and built-in fonts each warm REPLACES the previous page's
        // glyphs even though release() keeps the result. A TTF font keeps its glyphs across scopes. The scan pass draws
        // nothing (GfxRenderer skips drawing while scanning), so the displayed framebuffer is
        // untouched and this is safe inside an async refresh window.
        auto scope = fcm->createPrewarmScope();
        np->render(renderer, effectiveReaderFontId(), marginLeft, marginTop, !useFurigana());
        scope.endScanAndPrewarm();
        scope.release();  // keep the warm resident for the upcoming turn
        prewarmedHPage_ = warmTarget;
      }
    }
  }

  // Never gated on `skimming`. The saved record is not write-only -- render()'s progress-sync path
  // restores position from it, so leaving it stale through a skim lets a sync snap the reader back
  // to the last page actually written.
  //
  // It IS gated on the position having changed: writeAtomic() is several FAT ops for 6 bytes, and
  // render() also runs for menu, bookmark and screenshot re-renders, which move nothing. Every
  // real page turn changes `page`, so durability is unaffected.
  //
  // Horizontal reports estimatedTotalPages(), not pageCount: during a partial build the estimate
  // is the meaningful total, and it moving is itself worth persisting. Compare against the same
  // value that gets stored, or the guard never settles.
  //
  // Also saved after following a link: footnote links and contents-page links cannot be told apart,
  // and after a contents link this is the page being read. Back returns through the link stack.
  const int page = vertical ? verticalSection->currentPage : section->currentPage;
  const int pageCount = vertical ? verticalSection->pageCount : section->estimatedTotalPages();
  if (currentSpineIndex != lastSavedSpineIndex || page != lastSavedPage || pageCount != lastSavedPageCount) {
    saveProgress(currentSpineIndex, page, pageCount, verticalOverride, furiganaOverride);
  }
}

bool EpubReaderActivity::nextTurnAlreadyRequested() const {
  // Reading this task's own notification VALUE without side effects: ulTaskNotifyValueClear with
  // zero bits to clear is a pure read (xTaskNotifyAndQuery is NOT -- even with eNoAction it
  // stamps the notification state). Same signal imageWarmShouldCancel() uses, minus its input
  // stamp, which is only meaningful once warmNextPageImageCache() has taken its snapshot.
  return mappedInput.anyButtonDownRaw() || ulTaskNotifyValueClear(nullptr, 0) > 0 ||
         imageWarmInputStamp_.load(std::memory_order_relaxed) != renderInputStamp_;
}

bool EpubReaderActivity::imageWarmShouldCancel(const void* ctx) {
  const auto* self = static_cast<const EpubReaderActivity*>(ctx);
  if (self->mappedInput.anyButtonDownRaw()) return true;
  if (self->imageWarmInputStamp_.load(std::memory_order_relaxed) != self->imageWarmStampSnapshot_) {
    return true;
  }
  // A queued render (page turn already requested before the warm started, subactivity render,
  // requestUpdateAndWait from another task) is a pending task notification on the render task.
  // The warm runs ON the render task, so read our own notification VALUE without side effects:
  // ulTaskNotifyValueClear with zero bits to clear is a pure read. (xTaskNotifyAndQuery is NOT
  // -- even with eNoAction it is still a notify and stamps the notification state.)
  return ulTaskNotifyValueClear(nullptr, 0) > 0;
}

bool EpubReaderActivity::imageWarmHeapOk() const {
  const uint32_t largest = ESP.getMaxAllocHeap();
  return largest >= IMAGE_WARM_MIN_ALLOC || (largest >= IMAGE_WARM_LOAN_MIN_ALLOC && renderer.hasFrameBuffer());
}

ImageBlock::WarmResult EpubReaderActivity::warmImageWithFramebufferLoan(const ImageBlock& block) {
  // The panel keeps showing the page while its framebuffer is lent, but menus and popups drawn
  // over it later read those bytes, so they wait on SD and come back after the decode.
  uint8_t* frame = renderer.getFrameBuffer();
  const size_t frameSize = renderer.getBufferSize();
  if (!frame) return ImageBlock::WarmResult::Failed;  // already lent: the loan below would be inert
  {
    HalFile stash;
    if (!Storage.openFileForWrite("IWARM", FRAMEBUFFER_STASH_PATH, stash) ||
        stash.write(frame, frameSize) != frameSize) {
      LOG_ERR("IWARM", "Could not stash the framebuffer; skipping %s", block.getImagePath().c_str());
      return ImageBlock::WarmResult::Failed;
    }
  }

  ImageBlock::WarmResult result;
  {
    GfxRenderer::FrameBufferLoan loan(renderer);
    result = block.warmCache(renderer, &imageWarmShouldCancel, this, /*decoderInLentFramebuffer=*/true);
  }

  frame = renderer.getFrameBuffer();
  HalFile stash;
  if (frame && Storage.openFileForRead("IWARM", FRAMEBUFFER_STASH_PATH, stash) &&
      stash.read(frame, frameSize) == static_cast<int>(frameSize)) {
    renderer.markFrameBufferContentsRestored();
  } else {
    LOG_ERR("IWARM", "Could not restore the stashed framebuffer; redrawing the page");
    requestUpdate();
  }
  return result;
}

void EpubReaderActivity::warmNextPageImageCache(const uint16_t viewportWidth, const uint16_t viewportHeight) {
  // From the render's start, not the warm's: a press during the page's refresh cancels it too.
  imageWarmStampSnapshot_ = renderInputStamp_;
  if (imageWarmShouldCancel(this)) {
    return;  // another render is already queued -- stay out of its way
  }
  if (!imageWarmHeapOk()) {
    return;
  }
  // The page on screen showed a placeholder for a PNG it could not decode in place (see
  // ImageBlock::render): decode it here first, then draw the page again.
  const bool currentPageDeferred = ImageBlock::consumeDeferredDecode();
  if (!currentPageDeferred) lastDeferredRedraw_ = {};
  int warmedCount = 0;
  // Redraw once per page: a cache the render then rejects anyway must not loop render -> warm.
  const auto redrawAfterDeferredDecode = [&](const int page, const bool vertical) {
    if (warmedCount == 0) return;
    const DeferredRedrawKey key{currentSpineIndex, page, vertical};
    if (key == lastDeferredRedraw_) return;
    lastDeferredRedraw_ = key;
    requestUpdate();
  };

  const int fontId = effectiveReaderFontId();
  // Returns false to stop iterating (cancelled). The MOST RECENT failed target is remembered
  // (single path, not a list): the warm targets one page at a time, so one slot is enough to
  // stop the common retry churn of re-attempting the same broken image on every render tail.
  const auto warmBlock = [this, &warmedCount](const ImageBlock& block) -> bool {
    if (block.getImagePath() == imageWarmFailedPath_) {
      return true;
    }
    const bool needsLoan = block.needsFramebufferLoanToDecode();
    // The lower IMAGE_WARM_LOAN_MIN_ALLOC floor only covers a decoder parked in the framebuffer.
    if (!needsLoan && ESP.getMaxAllocHeap() < IMAGE_WARM_MIN_ALLOC) {
      return true;
    }
    const auto res =
        needsLoan ? warmImageWithFramebufferLoan(block) : block.warmCache(renderer, &imageWarmShouldCancel, this);
    if (res == ImageBlock::WarmResult::Failed) {
      imageWarmFailedPath_ = block.getImagePath();
    } else if (res == ImageBlock::WarmResult::Warmed) {
      warmedCount++;
    }
    return res != ImageBlock::WarmResult::Cancelled;
  };

  // Per layout only: warm the images of one page, of this chapter or of a neighbouring one.
  // Everything else -- what to warm and in which order -- is the shared walk below.
  const bool vertical = useVerticalText();
  int currentPage = 0;
  int pageCount = 0;
  if (vertical) {
    if (!verticalSection) return;
    currentPage = verticalSection->currentPage;
    pageCount = verticalSection->pageCount;
  } else {
    if (!section) return;
    currentPage = section->currentPage;
    pageCount = section->pageCount;
  }
  if (pageCount == 0) return;

  const auto warmVerticalPage = [&](const VerticalPage& page) -> bool {
    if (!page.isImagePage()) {
      // Inline images ride in the text as glyphs whose text is "path\tsrc\twidth\theight".
      for (const auto& g : page.glyphs) {
        if (!VerticalParsedText::isImageMarker(g.codepoint)) continue;
        const std::string& info = page.glyphTextStr(g);
        const size_t t1 = info.find('\t');
        const size_t t2 = t1 == std::string::npos ? t1 : info.find('\t', t1 + 1);
        const size_t t3 = t2 == std::string::npos ? t2 : info.find('\t', t2 + 1);
        if (t3 == std::string::npos) continue;
        const int w = atoi(info.c_str() + t2 + 1);
        const int h = atoi(info.c_str() + t3 + 1);
        if (w <= 0 || h <= 0) continue;
        if (!warmBlock(ImageBlock(info.substr(0, t1), info.substr(t1 + 1, t2 - t1 - 1), static_cast<int16_t>(w),
                                  static_cast<int16_t>(h)))) {
          return false;
        }
      }
      return true;
    }
    if (page.imageRotated) {
      const int reserve = readerBottomReserve(/*verticalMode=*/false);
      ImageBlock block(page.imagePath, page.imageSrcPath, page.imageWidth, page.imageHeight);
      block.setRotated(true, static_cast<int16_t>(reserve));
      return warmBlock(block);
    }
    // Same fit the render path computes -- shared helper keeps the cache dims identical.
    int iw = page.imageWidth;
    int ih = page.imageHeight;
    ImageBlock::fitWithin(viewportWidth, viewportHeight, iw, ih);
    return warmBlock(ImageBlock(page.imagePath, page.imageSrcPath, static_cast<int16_t>(iw), static_cast<int16_t>(ih)));
  };
  const auto warmHorizontalPage = [&](const Page& page) -> bool {
    for (const auto& el : page.elements) {
      if (el->getTag() == TAG_PageImage && !warmBlock(static_cast<const PageImage&>(*el).getImageBlock())) {
        return false;
      }
    }
    return true;
  };
  // false: stop the walk (cancelled, or the page could not be read -- heap/SD -- so a scan that
  // reached it is not finished and will be retried).
  const auto warmPage = [&](const int page) -> bool {
    if (vertical) {
      const VerticalPage* vp = verticalSection->getPage(page);
      return vp && warmVerticalPage(*vp);
    }
    auto hp = section->loadPageAt(page);
    return hp && warmHorizontalPage(*hp);
  };
  // Up to `budget` pages of the neighbouring chapter, from its near end; returns pages visited.
  const auto warmAdjacentChapter = [&](const int spine, const bool forward, const int budget) -> int {
    int visited = 0;
    if (vertical) {
      VerticalSection adjacent(epub, spine, renderer);
      if (!adjacent.loadSectionFile(readerSpec(viewportWidth, viewportHeight)) || adjacent.pageCount == 0) {
        // Kept: the neighbouring chapter has no section file, i.e. the silent index did not build
        // it and the reader is one turn from a multi-second foreground build.
        LOG_DBG("IWARM", "boundary peek failed: spine %d section not loadable", spine);
        return 0;
      }
      for (int p = forward ? 0 : adjacent.pageCount - 1; p >= 0 && p < adjacent.pageCount && visited < budget;
           p += forward ? 1 : -1, visited++) {
        if (!imageWarmHeapOk() || imageWarmShouldCancel(this)) break;
        const VerticalPage* vp = adjacent.getPage(p);
        if (!vp || !warmVerticalPage(*vp)) break;
      }
      return visited;
    }
    Section adjacent(epub, spine, renderer);
    if (!adjacent.loadSectionFile(readerSpec(viewportWidth, viewportHeight)) || adjacent.pageCount == 0) return 0;
    for (int p = forward ? 0 : adjacent.pageCount - 1; p >= 0 && p < adjacent.pageCount && visited < budget;
         p += forward ? 1 : -1, visited++) {
      if (!imageWarmHeapOk() || imageWarmShouldCancel(this)) break;
      auto hp = adjacent.loadPageAt(p);
      if (!hp || !warmHorizontalPage(*hp)) break;
    }
    return visited;
  };

  // The page on screen showed a placeholder for a PNG it could not decode in place: decode it
  // first and draw the page again; the redraw's own tail resumes the lookahead.
  if (currentPageDeferred) {
    if (warmPage(currentPage)) redrawAfterDeferredDecode(currentPage, vertical);
    return;
  }

  // Building a full-page image cache takes seconds on device (~4.4 s for 464x717), so meeting one
  // cold stalls the turn. Warm in the reader's turn direction first, then one page the other way
  // for a turn back, then the rest of the chapter once, then across the chapter boundary in the turn
  // direction. Cheap to repeat: warmCache() returns AlreadyWarm after a header read.
  constexpr int IMAGE_WARM_LOOKAHEAD_PAGES = 8;
  const bool forward = lastTurnForward_.load(std::memory_order_relaxed);
  const int direction = forward ? 1 : -1;
  int warmedAhead = 0;
  for (int page = currentPage + direction; page >= 0 && page < pageCount && warmedAhead < IMAGE_WARM_LOOKAHEAD_PAGES;
       page += direction, warmedAhead++) {
    if (!imageWarmHeapOk() || imageWarmShouldCancel(this)) return;
    if (!warmPage(page)) return;
  }
  const int behind = currentPage - direction;
  if (behind >= 0 && behind < pageCount) {
    if (!imageWarmHeapOk() || imageWarmShouldCancel(this)) return;
    if (!warmPage(behind)) return;
  }
  // The rest of the chapter, once per chapter: repeated only after a cancel or a change of chapter
  // or page size. The shown page's grayscale refine goes first; the next render tail resumes.
  const ImageWarmScope scope{currentSpineIndex, viewportWidth, viewportHeight, fontId, pageCount, vertical};
  if (imageWarmChapterDone_ != scope && !imageRefinePending()) {
    for (int page = 0; page < pageCount; page++) {
      if (!imageWarmHeapOk() || imageWarmShouldCancel(this) || imageRefinePending()) return;
      if (!warmPage(page)) return;
    }
    imageWarmChapterDone_ = scope;
  }
  const int adjacentSpine = currentSpineIndex + direction;
  if (warmedAhead < IMAGE_WARM_LOOKAHEAD_PAGES && adjacentSpine >= 0 && adjacentSpine < epub->getSpineItemsCount()) {
    warmAdjacentChapter(adjacentSpine, forward, IMAGE_WARM_LOOKAHEAD_PAGES - warmedAhead);
  }
}

bool EpubReaderActivity::saveProgress(int spineIndex, int currentPage, int pageCount, int8_t vertOverride,
                                      int8_t furiOverride, const std::optional<uint32_t> fallbackOffset) {
  const uint8_t percent = static_cast<uint8_t>(pageBasedPercent(spineIndex, currentPage + 1));
  // The content offset lets the position survive re-pagination, and lets progress saved in one
  // layout (vertical or horizontal) resolve exactly in the other.
  std::optional<uint32_t> offset = spineIndex == currentSpineIndex ? visibleOffsetForPage(currentPage) : std::nullopt;
  if (!offset) offset = fallbackOffset;
  // Past the last spine item is the end-of-book screen, not a page.
  if (spineIndex >= 0 && spineIndex < epub->getSpineItemsCount()) {
    noteRecentPage(spineIndex, currentPage, pageCount, percent, offset);
  }
  if (!EpubReaderUtils::saveProgress(*epub, spineIndex, currentPage, pageCount, vertOverride,
                                     EpubReaderUtils::packFurigana(furiOverride, furiganaSizeOverride), percent,
                                     offset)) {
    return false;
  }
  // Every path that saves records it, so the render's "position unchanged" check compares against
  // what is really on the card. Otherwise a page saved by another path (the early-rendered page)
  // left the record behind, and returning to the page recorded there -- Jump Back, Recent Pages --
  // was taken for no change and not saved.
  lastSavedSpineIndex = spineIndex;
  lastSavedPage = currentPage;
  lastSavedPageCount = pageCount;
  return true;
}

void EpubReaderActivity::rememberCurrentContentOffset() {
  cachedVisibleTextOffset = visibleOffsetForPage(shownPage(-1));
}
void EpubReaderActivity::renderContents(std::unique_ptr<Page> page, const int orientedMarginTop,
                                        const int orientedMarginRight, const int orientedMarginBottom,
                                        const int orientedMarginLeft, const bool glyphsAlreadyWarm,
                                        const bool grayscaleRefineOnly) {
  const auto t0 = millis();
  // Reuse the image-warm input generation, which is bumped on every input/page turn.
  const uint32_t inputStamp = imageWarmInputStamp_.load(std::memory_order_relaxed);
  const int fontId = effectiveReaderFontId();
  if (!grayscaleRefineOnly) recordTapLines(*page, fontId, orientedMarginTop, orientedMarginLeft);
  // The failure memo is scoped to ONE page render (the BW double-refresh plus every grayscale
  // band pass), so a transient decode failure is retried on the next page rather than remembered.
  ImageBlock::clearRenderFailures();

  // The image pixel-cache RAM slot lives for exactly one page render (it feeds
  // the BW double-refresh and every grayscale band pass); release it on every
  // exit so nothing stays resident across page turns.
  struct PxcSlotGuard {
    ~PxcSlotGuard() { ImageBlock::releaseRenderCache(); }
  } pxcSlotGuard;

  // Font prewarm: scan pass accumulates text, then prewarm, then real render
  // Font prewarm: scan pass accumulates text, then prewarm, then real render. Skipped when the
  // idle next-page warm already loaded this page's glyphs (prewarmedHPage_) -- the cache is
  // warm, so we go straight to the real render instead of paying the scan + SD bulk load again
  // at button time. The scope must stay alive for the WHOLE function so its warm survives the
  // real render below and clears only at function exit (via the optional's destructor);
  // scoping it to just the prewarm block would clear the cache before the real render and
  // defeat the prewarm. In the already-warm case no scope is created, so the idle warm's cache
  // persists (the next idle warm clears and rebuilds it).
  auto* fcm = renderer.getFontCacheManager();
  std::optional<FontCacheManager::PrewarmScope> prewarm;
  if (!grayscaleRefineOnly && !glyphsAlreadyWarm && fcm) {
    prewarm.emplace(fcm->createPrewarmScope());
    page->render(renderer, fontId, orientedMarginLeft, orientedMarginTop, !useFurigana());  // scan pass
    // Scan the status bar too: a CJK book/chapter title redirected to the SD
    // fallback font joins the page's single batch prewarm instead of triggering
    // its own SD pass after the scope ends.
    renderStatusBar();
    prewarm->endScanAndPrewarm();
  }
  const auto tPrewarm = millis();

  // Black & White images: the page turns as plain B/W, images dither in the
  // B/W pass and text keeps its usual anti-aliasing.
  const bool imageGrayscale = SETTINGS.imageRendering != CrossPointSettings::IMAGES_DISPLAY_BW;
  struct DitherScope {
    GfxRenderer& renderer;
    ~DitherScope() { renderer.setDitherImagesInBw(false); }
  } ditherScope{renderer};
  renderer.setDitherImagesInBw(!imageGrayscale);
  const bool pageHasImages = imageGrayscale && page->hasImages();
  // Images keep every gray level on panels that otherwise render the text
  // overlay with fewer.
  struct FullToneScope {
    ~FullToneScope() { display.setOverlayFullTone(false); }
  } fullToneScope;
  display.setOverlayFullTone(pageHasImages);
  shownPageHasImages_ = pageHasImages;
  // Under the open toolbar the chrome's FAST push follows, and on Xteink panels
  // closing it re-renders the page with grays anyway: skip the gray pass here.
  const bool underToolbar = overlayDrawn() && usesToolbarMenu() && xteinkClassPanel();
  const bool needsTextGrayscale = SETTINGS.textAntiAliasing && !underToolbar;
  const bool needsAnyGrayscale = needsTextGrayscale || (pageHasImages && !underToolbar);
  const bool absoluteImageGrayscale =
      pageHasImages && !gpio.deviceIsX3() &&
      (display.getController() == HalDisplay::Controller::UC8279 || BoardConfig::isPicco()) &&
      renderer.grayscaleCapabilities(HalDisplay::GrayscaleMode::Absolute).supported();
  const auto grayscale = renderer.grayscaleCapabilities(absoluteImageGrayscale ? HalDisplay::GrayscaleMode::Absolute
                                                                               : HalDisplay::GrayscaleMode::Overlay);
  const bool tiledGrayscale = needsAnyGrayscale && grayscale.stripUploads;
  // Paper Mono and EEGO A4 (no other panel combines): defer the B/W base activation so
  // the gray planes join it in a single waveform. Displaying the base
  // separately makes the gray pass re-drive the whole text body — a visible
  // flash on every AA page. The EEGO A4 combines image pages too: its driver
  // then shows base and grays itself instead of repainting a displayed base.
  const bool combinedGrayscaleBase = tiledGrayscale && (!pageHasImages || BoardConfig::isEegoA4()) &&
                                     grayscale.base == HalDisplay::GrayscaleBase::Combined;
  // Whole-plane buffering only pays when the BW refresh genuinely runs async
  // underneath it; on blocking panels (X3) it would just spend ~50 KB for the
  // identical serial timing. Image pages take the blocking double-FAST path
  // below (no async refresh is ever started), so they'd spend the buffers with
  // nothing in flight to overlap.
  const bool overlapRefresh = tiledGrayscale && grayscale.asyncBase && !pageHasImages;
  auto renderGrayscalePass = [&]() {
    // A4 gray planes replace the full page, including its clipping highlights.
    if (BoardConfig::isEegoA4()) drawClippingHighlights(*page, fontId, orientedMarginTop, orientedMarginLeft);
    if (absoluteImageGrayscale || needsTextGrayscale) {
      page->render(renderer, fontId, orientedMarginLeft, orientedMarginTop, !useFurigana());
    } else {
      page->renderImages(renderer, fontId, orientedMarginLeft, orientedMarginTop);
    }
    // A4 replaces the whole frame with its gray planes, including the status bar.
    if (absoluteImageGrayscale || BoardConfig::isEegoA4()) renderStatusBar();
  };

  if (pageHasImages) {
    ImagePageSpec spec;
    spec.page = section->currentPage;
    spec.refineOnly = grayscaleRefineOnly;
    spec.absolute = absoluteImageGrayscale;
    spec.gray.strips = grayscale.stripUploads;
    spec.gray.stripRows = 160;  // every strip re-reads the image's whole pixel cache
    spec.gray.clear = absoluteImageGrayscale ? 0xFF : 0x00;
    spec.gray.absolute = absoluteImageGrayscale;
    spec.gray.resyncIfSkipped = absoluteImageGrayscale;
    presentImagePage(
        spec,
        [&] {
          page->render(renderer, fontId, orientedMarginLeft, orientedMarginTop, !useFurigana());
          renderStatusBar();
        },
        renderGrayscalePass,
        [&] {
          // Text AA has gray tones of its own; otherwise only images that are not 1-bit BMPs do.
          if (needsTextGrayscale) return true;
          for (const auto& el : page->elements) {
            if (el->getTag() == TAG_PageImage &&
                imageWantsGrayPass(static_cast<const PageImage&>(*el).getImageBlock().getImagePath())) {
              return true;
            }
          }
          return false;
        });
    LOG_DBG("ERS", "Page render (images): prewarm=%lums total=%lums refine=%d", tPrewarm - t0, millis() - t0,
            grayscaleRefineOnly);
    return;
  }

  forcedRefreshPending = false;
  // A restored snapshot may carry highlights; assume it does so EEGO A4 keeps separate plane passes.
  [[maybe_unused]] bool drewClippingHighlights = true;
  if (!restorePageSnapshot()) {
    drewClippingHighlights = drawClippingHighlights(*page, fontId, orientedMarginTop, orientedMarginLeft);
    page->render(renderer, fontId, orientedMarginLeft, orientedMarginTop, !useFurigana());
    savePageSnapshot();
  }
  pageSnapshotArmed_ = false;  // a panel opened from this page arms it again
  renderStatusBar();
  const auto tBwRender = millis();
  if (needsAnyGrayscale && !combinedGrayscaleBase && overlapRefresh && pagesUntilFullRefresh > 1) {
    // Async form: start the waveform and return so the grayscale plane rendering
    // below overlaps the panel's refresh time instead of following it.
    ReaderUtils::displayWithRefreshCycle(renderer, pagesUntilFullRefresh, /*async=*/true);
  } else if (needsAnyGrayscale || combinedGrayscaleBase) {
    ReaderUtils::displayGrayBaseWithRefreshCycle(renderer, pagesUntilFullRefresh);
  } else {
    ReaderUtils::displayWithRefreshCycle(renderer, pagesUntilFullRefresh);
  }
  const auto tDisplay = millis();

  // Tiled grayscale: render each plane band-by-band, leaving the BW
  // framebuffer intact so no full-frame storeBwBuffer is needed; controller
  // RAM is re-synced from the live framebuffer afterward. The page is
  // re-rendered ceil(H/STRIP_ROWS) times per plane, but renderCharImpl culls
  // out-of-band glyphs before decode so the cost stays close to one render.
  // Both text (drawPixel) and images (DirectPixelWriter) honor the active
  // strip target. When the BW refresh above went out async, the plane
  // rendering below overlaps the panel's refresh time; only the controller
  // RAM writes wait for BUSY.
  if (tiledGrayscale) {
    // Image rendering re-reads the whole row-major pixel cache for every
    // physical strip. Match the vertical image path's 160-row fast tier,
    // falling back to 80 rows below if the larger scratch does not fit.
    int stripRows = pageHasImages ? 160 : 80;
    const int gh = renderer.getDisplayHeight();
    const int gwBytes = renderer.getDisplayWidthBytes();
    const size_t planeBytes = static_cast<size_t>(gwBytes) * gh;
    const auto shouldCancel = [&] {
      return pageHasImages ? imageWarmShouldCancel(this)
                           : imageWarmInputStamp_.load(std::memory_order_relaxed) != inputStamp;
    };

#ifdef BOARD_HAS_PSRAM
    if (!grayPlanes || grayPlaneCapacity < planeBytes) {
      grayPlanes.reset();
      grayPlaneCapacity = 0;
      grayPlanes = HalMemory::allocatePsram(2 * planeBytes);
      if (grayPlanes) grayPlaneCapacity = planeBytes;
    }
    if (grayPlanes) stripRows = gh;  // whole planes fit in PSRAM: one band each
#endif

    // Render one plane band-by-band into a whole-plane buffer without touching
    // the controller, so it can run while the refresh is still in flight.
    auto renderPlaneToBuffer = [&](const bool lsbPlane, uint8_t* buf) {
      renderer.setRenderMode(lsbPlane ? GfxRenderer::GRAYSCALE_LSB : GfxRenderer::GRAYSCALE_MSB);
      for (int y = 0; y < gh; y += stripRows) {
        if (shouldCancel()) return false;
        const int rows = (gh - y < stripRows) ? (gh - y) : stripRows;
        renderer.beginStripTarget(buf + static_cast<size_t>(y) * gwBytes, y, rows);
        // Absolute planes clear to white; this path only runs for text AA today, where
        // absoluteImageGrayscale is false, but the encoding must match either way.
        renderer.clearScreen(absoluteImageGrayscale ? 0xFF : 0x00);
        renderGrayscalePass();
        renderer.endStripTarget();
      }
      return true;
    };

    // Tiered on heap pressure: two plane buffers hide both plane renders
    // inside the refresh wait; one hides the LSB render (its buffer is reused
    // for MSB after streaming); none falls back to the strip-scratch flow with
    // no overlap. Each buffer is only attempted when it leaves ~60 KB free so
    // the pass never starves concurrent allocations: the next page re-render
    // allocates through throwing std::string paths that abort() on OOM under
    // -fno-exceptions, so a plane buffer that "fits" but eats the render
    // headroom is worse than the strip fallback. Blocking panels skip the
    // buffers entirely (nothing to overlap).
    constexpr size_t PLANE_BUF_HEADROOM = 60000;
    // Free-heap alone ignores fragmentation: taking the largest block for a
    // plane can leave only slivers behind even when total headroom looks fine.
    // Require the block to fit the plane with 16 KB contiguous to spare, which
    // also keeps the advance-table batch scratch viable mid-render (same
    // rationale as BACKGROUND_BUILD_MIN_MAX_ALLOC).
    constexpr size_t PLANE_BUF_MAX_ALLOC_RESERVE = 16 * 1024;
    const auto planeBufFits = [planeBytes] {
      return ESP.getFreeHeap() >= planeBytes + PLANE_BUF_HEADROOM &&
             ESP.getMaxAllocHeap() >= planeBytes + PLANE_BUF_MAX_ALLOC_RESERVE;
    };
    uint8_t* lsbPlaneBuf = nullptr;
    uint8_t* msbPlaneBuf = nullptr;
#ifdef BOARD_HAS_PSRAM
    if (grayPlanes) {
      lsbPlaneBuf = grayPlanes.get();
      msbPlaneBuf = grayPlanes.get() + planeBytes;
    }
#endif
    auto internalLsb =
        (!lsbPlaneBuf && overlapRefresh && planeBufFits()) ? makeUniqueNoThrow<uint8_t[]>(planeBytes) : nullptr;
    auto internalMsb = (internalLsb && planeBufFits()) ? makeUniqueNoThrow<uint8_t[]>(planeBytes) : nullptr;
    if (internalLsb) {
      lsbPlaneBuf = internalLsb.get();
      msbPlaneBuf = internalMsb.get();
    }

    if (lsbPlaneBuf) {
      bool cancelled = false;
#ifdef BOARD_HAS_PSRAM
      // Both planes in one pass. Images and EEGO A4 clipping highlights need separate plane passes.
      if (grayPlanes && !pageHasImages && (!drewClippingHighlights || !BoardConfig::isEegoA4())) {
        renderer.setRenderMode(GfxRenderer::GRAYSCALE_LSB);
        renderer.beginGrayPairTarget(lsbPlaneBuf, msbPlaneBuf, gh);
        renderer.clearScreen(absoluteImageGrayscale ? 0xFF : 0x00);
        renderGrayscalePass();
        renderer.endStripTarget();
      } else
#endif
      {
        cancelled = !renderPlaneToBuffer(true, lsbPlaneBuf);
        if (!cancelled && msbPlaneBuf) cancelled = !renderPlaneToBuffer(false, msbPlaneBuf);
      }
      const auto tGrayRender = millis();

      renderer.waitRefreshComplete();
      const auto tWait = millis();

      if (!cancelled) cancelled = shouldCancel();
      if (!cancelled) {
        renderer.writeGrayscalePlaneStrip(true, lsbPlaneBuf, 0, gh);
        if (msbPlaneBuf) {
          cancelled = shouldCancel();
        } else {
          cancelled = !renderPlaneToBuffer(false, lsbPlaneBuf);
        }
        if (!cancelled) {
          renderer.writeGrayscalePlaneStrip(false, msbPlaneBuf ? msbPlaneBuf : lsbPlaneBuf, 0, gh);
        }
      }
      const auto tGrayWrite = millis();

      if (!cancelled && !shouldCancel()) {
        renderer.displayGrayBuffer();
      } else {
        cancelled = true;
      }
      // After displayGrayBuffer, as in runGrayPass().
      renderer.setRenderMode(GfxRenderer::BW);
      const auto tGrayDisplay = millis();

      // BW framebuffer is intact; re-sync controller RAM for the next
      // differential page turn directly from it.
      renderer.cleanupGrayscaleWithFrameBuffer();
      const auto tEnd = millis();

      LOG_DBG("ERS",
              "Page render (tiled async): prewarm=%lums bw_render=%lums display=%lums gray_render=%lums "
              "wait=%lums gray_write=%lums gray_display=%lums cleanup=%lums total=%lums "
              "(planes buffered: %d) cancelled=%d",
              tPrewarm - t0, tBwRender - tPrewarm, tDisplay - tBwRender, tGrayRender - tDisplay, tWait - tGrayRender,
              tGrayWrite - tWait, tGrayDisplay - tGrayWrite, tEnd - tGrayDisplay, tEnd - t0, msbPlaneBuf ? 2 : 1,
              cancelled);
    } else {
      // Per-strip scratch tier: blocking panels (X3) and the OOM fallback.
      GrayPassSpec spec;
      spec.strips = true;
      spec.stripRows = stripRows;
      spec.clear = absoluteImageGrayscale ? 0xFF : 0x00;
      spec.absolute = absoluteImageGrayscale;
      // The BW refresh ran the shadow-free async path (or, on the combined base, its activation is
      // still deferred), so the controller's differential baseline must be re-synced even when no
      // plane could be drawn -- the cleanup also commits a deferred combined base.
      spec.resyncIfSkipped = overlapRefresh || combinedGrayscaleBase || absoluteImageGrayscale;
      runGrayPass(spec, renderGrayscalePass, shouldCancel);
      LOG_DBG("ERS", "Page render (tiled): prewarm=%lums bw_render=%lums display=%lums total=%lums", tPrewarm - t0,
              tBwRender - tPrewarm, tDisplay - tBwRender, millis() - t0);
    }
  } else if (needsAnyGrayscale) {
    // Whole-frame planes for a mode without strip uploads.
    GrayPassSpec spec;
    spec.strips = false;
    spec.clear = absoluteImageGrayscale ? 0xFF : 0x00;
    spec.absolute = absoluteImageGrayscale;
    // The absolute base waveform already ran: without its planes the controller still needs re-syncing.
    spec.resyncIfSkipped = absoluteImageGrayscale;
    runGrayPass(spec, renderGrayscalePass, [&] {
      return pageHasImages ? imageWarmShouldCancel(this)
                           : imageWarmInputStamp_.load(std::memory_order_relaxed) != inputStamp;
    });
    LOG_DBG("ERS", "Page render: prewarm=%lums bw_render=%lums display=%lums total=%lums", tPrewarm - t0,
            tBwRender - tPrewarm, tDisplay - tBwRender, millis() - t0);
  } else {
    // No text AA and no images: BW frame already displayed above, no grayscale
    // to render, so no save/restore.
    LOG_DBG("ERS", "Page render: prewarm=%lums bw_render=%lums display=%lums total=%lums", tPrewarm - t0,
            tBwRender - tPrewarm, tDisplay - tBwRender, millis() - t0);
  }
}

void EpubReaderActivity::updateChapterPageSpan(const uint16_t viewportWidth, const uint16_t viewportHeight) const {
  // The probe loop below opens one section cache file per spine. While a chapter is still
  // building, every one of those opens queues behind the build's own SD traffic on the shared
  // storage mutex, so anything that calls this -- opening the reader menu, drawing the status
  // bar -- stalls for as long as the build holds the card (reported on device: buttons feel
  // unresponsive during indexing).
  //
  // Only the probes are expensive, so only they are skipped. Bailing out of the whole function
  // used to leave the numbers at the per-section fallback for as long as the build ran, which
  // after a mode switch is the entire rebuild: the status bar showed "203/203" where the other
  // mode showed "228/258". The live chapter's own count costs nothing, and the byte-share
  // estimate for the rest is arithmetic, so the chapter-wide numbers are available immediately.
  const bool buildActive =
      verticalBuildInProgress_.load(std::memory_order_relaxed) || (section && section->isBuilding());

  // Memo key: the raw watermark, which advances as the build lays pages out.
  const int livePages = builtPageCount(0);
  // Model input: the chapter's estimated total, the same number sectionPageSpan() shows. The
  // watermark makes a half-built chapter look only as long as the pages laid out so far, which
  // shrinks the X/Y span and, through spinePagesReal, the whole-book percentage with it. Vertical
  // builds in one pass, so its pageCount is already the total.
  const int liveTotalPages = chapterPageTotal(0);
  const bool vertical = useVerticalText();
  const bool wantChars = wantCharCounts();
  if (chapterSpanSpine == currentSpineIndex && chapterSpanLivePages == livePages && chapterSpanVertical == vertical &&
      chapterSpanBuildActive == buildActive && chapterSpanChars == wantChars &&
      !storedCharsChanged.exchange(false, std::memory_order_relaxed)) {
    return;
  }
  chapterSpanChars = wantChars;
  charTotals = {};
  const bool spanModeChanged = chapterSpanVertical != vertical;
  chapterSpanSpine = currentSpineIndex;
  chapterSpanLivePages = livePages;
  chapterSpanVertical = vertical;
  chapterSpanBuildActive = buildActive;
  chapterPagesBefore = 0;
  chapterPagesTotal = std::max(1, liveTotalPages);
  chapterEndProgress = epub ? epub->calculateProgress(currentSpineIndex, 1.0f) : 1.0f;
  bookPagesBefore = 0;
  bookPagesTotal = 0;
  spinePagesEffective.clear();

  if (!epub) return;
  const int spineCount = epub->getSpineItemsCount();
  if (spineCount <= 0) return;
  if (static_cast<int>(spinePagesReal.size()) != spineCount) spinePagesReal.assign(spineCount, 0);
  // A mode switch invalidates every cached count AND every remembered probe failure -- the two
  // modes use entirely different section files.
  if (spanModeChanged) spinePagesReal.assign(spineCount, 0);
  // One allocation of 4 bytes per spine, kept for the session like spinePagesReal. Files probed
  // before the count was wanted are probed again for their characters.
  if (wantChars && (spanModeChanged || static_cast<int>(spineCharsReal.size()) != spineCount)) {
    spineCharsReal.assign(spineCount, 0);
    spinePagesReal.assign(spineCount, 0);
  }

  // Collect real page counts: the live section plus a header-only cache peek for every spine not
  // seen yet this session. Which spines HAVE a cache file comes from one directory listing: a
  // failed open per missing file is a path lookup each, ~5 ms on SD, and a book of 1191 spines
  // (a Bible, one file per chapter) spent 5.6 s of its first page turn on them.
  const int fontId = effectiveReaderFontId();
  // One bit per spine, built only when something is left to probe. A folder that is not there is
  // an answer (no chapter is cached); one that exists but could not be listed is not, and must not
  // be remembered as "no caches" -- those spines stay unprobed and the next refresh tries again.
  std::vector<bool> hasCacheFile;
  bool listingFailed = false;
  const auto cacheFilePresent = [&](const int spine) {
    if (hasCacheFile.empty()) {
      hasCacheFile.assign(spineCount, false);
      const std::string dirPath = epub->getCachePath() + (vertical ? "/vsections" : "/sections");
      HalFile dir;
      if (Storage.exists(dirPath.c_str())) {
        dir = Storage.open(dirPath.c_str());
        listingFailed = !dir || !dir.isDirectory();
        if (listingFailed) LOG_ERR("ERS", "Could not list %s; page counts stay estimated", dirPath.c_str());
      }
      if (dir && !listingFailed) {
        char name[24];
        for (auto entry = dir.openNextFile(); entry; entry = dir.openNextFile()) {
          entry.getName(name, sizeof(name));
          // "<spine>.bin"; anything else (a build's temporary file) is not a finished cache.
          char* end = nullptr;
          const long index = strtol(name, &end, 10);
          if (end != name && strcmp(end, ".bin") == 0 && index >= 0 && index < spineCount) hasCacheFile[index] = true;
        }
      }
    }
    return static_cast<bool>(hasCacheFile[spine]);
  };
  size_t knownBytes = 0;
  uint32_t knownPages = 0;
  for (int i = 0; i < spineCount; i++) {
    if (i == currentSpineIndex && liveTotalPages > 0) {
      spinePagesReal[i] = static_cast<uint16_t>(std::min(liveTotalPages, 0xFFFF));
    } else if (spinePagesReal[i] == 0 && !buildActive) {
      // A failed probe is remembered for the session (kSpineProbeFailed): without this, every
      // menu open / status-bar refresh after a cache-version bump re-opened (and re-discarded)
      // all N stale section files -- a visible seconds-long delay on a 39-spine book.
      // Skipped entirely while a build holds the card; those spines fall to the byte estimate
      // and are probed for real once the build finishes.
      bool probed = false;
      if (!cacheFilePresent(i)) {
        // No file: nothing to open.
      } else if (vertical) {
        VerticalSection sibling(epub, i, renderer);
        if (sibling.loadSectionFile(readerSpec(viewportWidth, viewportHeight))) {
          spinePagesReal[i] = sibling.pageCount;
          if (wantChars) spineCharsReal[i] = sibling.readableChars;
          probed = true;
        }
      } else {
        Section sibling(epub, i, renderer);
        if (sibling.loadSectionFile(readerSpec(viewportWidth, viewportHeight))) {
          spinePagesReal[i] = sibling.pageCount;
          if (wantChars) spineCharsReal[i] = sibling.readableChars;
          probed = true;
        }
      }
      if (!probed && !listingFailed) spinePagesReal[i] = kSpineProbeFailed;
    }
    if (spinePagesReal[i] > 0 && spinePagesReal[i] != kSpineProbeFailed) {
      knownPages += spinePagesReal[i];
      const size_t prev = (i >= 1) ? epub->getCumulativeSpineItemSize(i - 1) : 0;
      knownBytes += epub->getCumulativeSpineItemSize(i) - prev;
    }
  }

  if (wantChars) {
    const uint32_t liveChars = verticalSection ? verticalSection->readableChars : section ? section->readableChars : 0;
    if (liveChars > 0) spineCharsReal[currentSpineIndex] = liveChars;
  }
  // Without the count of the file on screen there is no position to add the other files to.
  if (wantChars && spineCharsReal[currentSpineIndex] > 0) {
    int first = currentSpineIndex;
    int last = currentSpineIndex;
    if (const int tocIdx = epub->getTocIndexForSpineIndex(currentSpineIndex); tocIdx >= 0) {
      while (first > 0 && epub->getTocIndexForSpineIndex(first - 1) == tocIdx) first--;
      while (last + 1 < spineCount && epub->getTocIndexForSpineIndex(last + 1) == tocIdx) last++;
    }
    // Per range: characters of the files with a known count, bytes of the files without one.
    struct Sum {
      uint64_t chars = 0;
      uint64_t unknownBytes = 0;
    };
    Sum chapterBefore, chapterAll, bookBefore, bookAll;
    uint64_t knownChars = 0;
    uint64_t knownCharBytes = 0;
    size_t prevCumulative = 0;
    for (int i = 0; i < spineCount; i++) {
      const size_t cumulative = epub->getCumulativeSpineItemSize(i);
      const uint64_t bytes = cumulative - prevCumulative;
      prevCumulative = cumulative;
      uint32_t chars = spineCharsReal[i];
      bool known = chars > 0;
      if (!known && storedChars.get(i) != BookCharCounts::UNKNOWN) {
        chars = storedChars.get(i);
        known = true;
      }
      const auto add = [&](Sum& sum) {
        if (known) {
          sum.chars += chars;
        } else {
          sum.unknownBytes += bytes;
        }
      };
      if (known) {
        knownChars += chars;
        knownCharBytes += bytes;
      }
      add(bookAll);
      if (i < currentSpineIndex) add(bookBefore);
      if (i >= first && i <= last) add(chapterAll);
      if (i >= first && i < currentSpineIndex) add(chapterBefore);
    }
    const auto resolve = [&](const Sum& sum) {
      const uint64_t scaled =
          knownCharBytes > 0 ? (sum.unknownBytes * knownChars + knownCharBytes / 2) / knownCharBytes : 0;
      return static_cast<uint32_t>(std::min<uint64_t>(sum.chars + scaled, INT32_MAX));
    };
    charTotals.chapterBefore = resolve(chapterBefore);
    charTotals.chapterTotal = resolve(chapterAll);
    charTotals.bookBefore = resolve(bookBefore);
    charTotals.bookTotal = resolve(bookAll);
    charTotals.chapterEstimated = chapterAll.unknownBytes > 0;
    charTotals.bookEstimated = bookAll.unknownBytes > 0;
    charTotals.valid = true;
  }

  // Nothing real to build a model from. A mode switch drops every cached count AND the live
  // section, and no cache probe for the new mode can succeed until its first chapter is built,
  // so for that window every spine would fall back to the one-page placeholder below. That is
  // what produced "~228/228 7600%": book progress is (pages before + page) / total, and total
  // was 3 for a 3-spine book. Leave the model empty instead, so callers fall back to byte
  // weighting and per-section numbering until real counts arrive.
  if (knownPages == 0) {
    LOG_DBG("ERS", "No real page counts yet (spine %d, %s), using byte-weighted progress", currentSpineIndex,
            vertical ? "vertical" : "horizontal");
    return;
  }

  // Effective counts: real where known, byte-share estimate (against the known chapters'
  // pages-per-byte ratio) where not.
  spinePagesEffective.assign(spineCount, 1);
  for (int i = 0; i < spineCount; i++) {
    if (spinePagesReal[i] > 0 && spinePagesReal[i] != kSpineProbeFailed) {
      spinePagesEffective[i] = spinePagesReal[i];
      continue;
    }
    if (knownBytes > 0 && knownPages > 0) {
      const size_t prev = (i >= 1) ? epub->getCumulativeSpineItemSize(i - 1) : 0;
      const size_t sz = epub->getCumulativeSpineItemSize(i) - prev;
      const uint64_t est = (static_cast<uint64_t>(sz) * knownPages + knownBytes / 2) / knownBytes;
      spinePagesEffective[i] = static_cast<uint16_t>(std::clamp<uint64_t>(est, 1, 0xFFFF));
    }
  }
  for (int i = 0; i < spineCount; i++) {
    if (i < currentSpineIndex) bookPagesBefore += spinePagesEffective[i];
    bookPagesTotal += spinePagesEffective[i];
  }

  // ToC-chapter span for the page X/Y display (spines without their own ToC entry inherit
  // the previous entry's tocIndex).
  const int tocIdx = epub->getTocIndexForSpineIndex(currentSpineIndex);
  if (tocIdx < 0) return;  // no ToC entry covers this spine -- keep per-file numbering
  int start = currentSpineIndex;
  while (start > 0 && epub->getTocIndexForSpineIndex(start - 1) == tocIdx) start--;
  int end = currentSpineIndex;
  while (end + 1 < spineCount && epub->getTocIndexForSpineIndex(end + 1) == tocIdx) end++;
  chapterEndProgress = epub->calculateProgress(end, 1.0f);
  if (start == end) return;

  int before = 0;
  int total = 0;
  for (int i = start; i <= end; i++) {
    if (i < currentSpineIndex) before += spinePagesEffective[i];
    total += spinePagesEffective[i];
  }
  chapterPagesBefore = before;
  chapterPagesTotal = std::max(1, total);
}

EpubReaderActivity::SectionPageSpan EpubReaderActivity::sectionPageSpan() const {
  if (!verticalSection && lookupPageHeld_) return lookupSpan_;
  const int rawPage = shownPage(0);
  // estimatedTotalPages() rather than pageCount: while a giant spine builds, pageCount is only
  // the watermark reached so far, so "page X of Y" would count against a total that keeps moving.
  const int rawCount = chapterPageTotal(0);
  if (verticalSection && verticalSection->isBuilding()) {
    // Mid-build, pageCount is only how far the slices got, and the page on screen can be the one
    // the current slice just laid out. Count against the chapter's last known length, as below.
    const bool knownLength = cachedChapterTotalPageCount > 0 && currentSpineIndex == cachedSpineIndex;
    const int total = std::max(knownLength ? cachedChapterTotalPageCount : rawCount, rawPage + 1);
    return {std::max(rawPage + 1, 1), total};
  }
  if (rawCount <= 0) {
    // No pages laid out yet -- a chapter mid-rebuild, typically right after a vertical/horizontal
    // switch. Publishing {1, 1} here is what made the status bar read "1/1 0%" for a reader who
    // was 95% through the chapter a moment earlier. Hold the position being carried into the
    // rebuild instead; the real span replaces it as soon as the section has pages.
    if (cachedChapterTotalPageCount > 0 && currentSpineIndex == cachedSpineIndex) {
      return {std::clamp(nextPageNumber + 1, 1, cachedChapterTotalPageCount), cachedChapterTotalPageCount};
    }
    return {1, 1};  // empty chapter: one skippable page beats 65536/0
  }

  // Loud rather than silently clamped. An out-of-range page here is a real bug somewhere in the
  // positioning path, and the clamp below is what hides it from the screen.
  if (rawPage < 0 || rawPage >= rawCount) {
    LOG_ERR("ERS", "section page out of range: %d of %d (spine %d, %s)", rawPage, rawCount, currentSpineIndex,
            verticalSection ? "vertical" : "horizontal");
  }
  return {std::clamp(rawPage + 1, 1, rawCount), rawCount};
}

int EpubReaderActivity::bookPageFor(const int spineIndex, const int sectionPage) const {
  if (bookPagesTotal <= 0 || spinePagesEffective.empty()) return 0;
  int before = 0;
  for (int i = 0; i < spineIndex && i < static_cast<int>(spinePagesEffective.size()); i++) {
    before += spinePagesEffective[i];
  }
  return before + std::max(1, sectionPage);
}

int EpubReaderActivity::pageBasedPercent(const int spineIndex, const int sectionPage) const {
  const int read = bookPageFor(spineIndex, sectionPage);
  if (read == 0) {
    // Model unavailable (e.g. no section loaded yet) -- fall back to byte weighting.
    if (!epub || epub->getBookSize() == 0) return 0;
    return clampPercent(static_cast<int>(epub->calculateProgress(spineIndex, 0.0f) * 100.0f + 0.5f));
  }
  return clampPercent((read * 100 + bookPagesTotal / 2) / bookPagesTotal);
}

bool EpubReaderActivity::prewarmVerticalPageGlyphs(const VerticalPage& vpage) {
  // Bulk-load every glyph this page needs before drawing any of them. Otherwise each uncached
  // codepoint falls through to the on-demand path -- for an SD font, a file open plus two seeks and
  // two reads per miss into an 8-slot ring -- which for a page of hundreds of distinct kanji means
  // hundreds of SD round-trips, and 1.5-2s of render time.
  //
  // Three constraints, each one a page-blanking bug if broken:
  //
  //   clearCache() first is REQUIRED. FontDecompressor::prewarmCache() claims one of only
  //   MAX_PAGE_SLOTS page-buffer slots per call and never self-evicts ("the caller must call
  //   freePageBuffer/clearCache to reset", FontDecompressor.h). Without it every page turn claims
  //   another slot until all are stuck and no glyph resolves.
  //
  //   styleMask must list only the styles PRESENT on this page. FontCacheManager::prewarmCache()
  //   claims a slot per requested style plus one per style for the family's fallback font -- a
  //   blanket "all 4" asks for up to 8 slots, the whole MAX_PAGE_SLOTS pool, and leaves none for
  //   any other font on the page.
  //
  //   The heap floor differs by caller. The page-text string and slot claims are bare allocations,
  //   and this also runs mid-build, where an OOM aborts under -fno-exceptions. Keep 20K there: at
  //   14K the prewarm's footprint coincided with a dense ruby page's layout dip and the build
  //   dropped glyphs (needed 11736, 9716 free), staling the cache. Rendering a build-phase page
  //   on-demand costs ~2s once per book; content integrity outranks that. Reading uses the lower
  //   floor -- there is no layout left to starve, and the fallback is worse for the heap as well
  //   as the clock (40-74 on-demand loads per page at ~7ms each, against maxAlloc that sits at
  //   12-32K, so a 20K floor rejects every prewarm).
  constexpr uint32_t PREWARM_MIN_ALLOC_BUILD = 20 * 1024;
  const uint32_t floorBytes = duringEarlyBuildRender_ ? PREWARM_MIN_ALLOC_BUILD : PREWARM_MIN_ALLOC_READ;
  auto* fcm = renderer.getFontCacheManager();
  if (!fcm || ESP.getMaxAllocHeap() < floorBytes) return false;
  // The mini-font cache holds one page per style and clearCache() below empties it. Retract the
  // claim BEFORE destroying what backs it: a prewarmedVPage_ still naming a page this call evicts
  // makes the next render trust a cache that no longer holds it and pay a full on-demand page.
  // Callers that know which page they warmed re-assert it on success.
  prewarmedVPage_ = -1;
  fcm->clearCache();
  uint8_t styleMask =
      std::accumulate(vpage.glyphs.begin(), vpage.glyphs.end(), uint8_t{0},
                      [](uint8_t m, const auto& g) { return static_cast<uint8_t>(m | (1u << (g.style & 0x03))); });
  if (styleMask == 0) styleMask = 1 << EpdFontFamily::REGULAR;
  const std::string pageText = PageTextExtractor::fromVerticalPage(vpage);
  fcm->prewarmCache(effectiveReaderFontId(), pageText.c_str(), styleMask, /*accumulate=*/false);
  return true;
}

void EpubReaderActivity::renderVerticalPageBody(const VerticalPage& vpage, const bool glyphsAlreadyWarm,
                                                const bool imagesOnly) {
  if (!imagesOnly && !glyphsAlreadyWarm) prewarmVerticalPageGlyphs(vpage);
  // Same origin derivation as render(): vertical text only needs the top-left corner, but
  // getOrientedViewableTRBL fills all four edges -- right/bottom are intentionally unused here.
  int marginTop, marginLeft;
  [[maybe_unused]] int marginRight, marginBottom;
  renderer.getOrientedViewableTRBL(&marginTop, &marginRight, &marginBottom, &marginLeft);
  marginTop += SETTINGS.screenMargin;
  marginLeft += SETTINGS.screenMargin;
  VerticalTextBlock block(vpage);
  if (imagesOnly) {
    block.renderImages(renderer, marginLeft, marginTop);
    return;
  }
  // Under the text, B/W pass only: the gray planes refine ink, and a dithered highlight there
  // would read as a smudge.
  if (renderer.getRenderMode() == GfxRenderer::BW) drawVerticalClippingHighlights(vpage, marginTop, marginLeft);
  if (useFurigana()) {
    // Ruby in the body font: its SUP style draws at 50%, so furigana is half the body size at every
    // font size (JLREQ 3.3.2), matching the half-em ruby gap the layout reserves.
    const int bodyFontId = effectiveReaderFontId();
    block.render(renderer, bodyFontId, bodyFontId, marginLeft, marginTop, true);
  } else {
    block.render(renderer, effectiveReaderFontId(), marginLeft, marginTop, true);
  }
}

template <typename Draw, typename Cancel>
EpubReaderActivity::GrayPassResult EpubReaderActivity::runGrayPass(const GrayPassSpec& spec, Draw&& draw,
                                                                   Cancel&& cancel) {
  const auto t0 = millis();
  renderer.waitRefreshComplete();  // the plane writes need the panel idle
  const auto skip = [&](const char* why) {
    LOG_ERR("ERS", "Grayscale pass skipped (%s); page stays B/W", why);
    // An absolute base whose planes will now never arrive is cancelled by the switch back to BW.
    // It may not have shown the page, so the B/W page is pushed instead.
    if (spec.absolute) {
      renderer.setRenderMode(GfxRenderer::BW);
      ReaderUtils::displayWithRefreshCycle(renderer, pagesUntilFullRefresh);
    }
    if (spec.resyncIfSkipped) renderer.cleanupGrayscaleWithFrameBuffer();
    return GrayPassResult::Skipped;
  };
  bool cancelled = false;
  const bool strips = spec.strips;
  if (strips) {
    const int gh = renderer.getDisplayHeight();
    const int gwBytes = renderer.getDisplayWidthBytes();
    int stripRows = spec.stripRows;
    auto scratch = makeUniqueNoThrow<uint8_t[]>(static_cast<size_t>(gwBytes) * stripRows);
    if (!scratch && stripRows > 80) {
      stripRows = 80;
      scratch = makeUniqueNoThrow<uint8_t[]>(static_cast<size_t>(gwBytes) * stripRows);
    }
    if (!scratch) return skip("no strip scratch");
    // Bands may be streamed in any order: X4 windows each via setRamArea, X3 via PTL.
    for (int plane = 0; plane < 2 && !cancelled; plane++) {
      const bool lsb = plane == 0;
      renderer.setRenderMode(lsb ? GfxRenderer::GRAYSCALE_LSB : GfxRenderer::GRAYSCALE_MSB);
      for (int y = 0; y < gh; y += stripRows) {
        if (cancel()) {
          cancelled = true;
          break;
        }
        const int rows = (gh - y < stripRows) ? (gh - y) : stripRows;
        renderer.beginStripTarget(scratch.get(), y, rows);
        renderer.clearScreen(spec.clear);
        draw();
        renderer.endStripTarget();
        renderer.writeGrayscalePlaneStrip(lsb, scratch.get(), y, rows);
      }
    }
  } else {
    if (!renderer.storeBwBuffer()) return skip("B/W page could not be parked");
    for (int plane = 0; plane < 2 && !cancelled; plane++) {
      const bool lsb = plane == 0;
      renderer.clearScreen(spec.clear);
      renderer.setRenderMode(lsb ? GfxRenderer::GRAYSCALE_LSB : GfxRenderer::GRAYSCALE_MSB);
      // Checked again after the draw: a key pressed meanwhile skips the upload and the waveform.
      if (cancel()) {
        cancelled = true;
        break;
      }
      draw();
      if (cancel()) {
        cancelled = true;
        break;
      }
      if (lsb) {
        renderer.copyGrayscaleLsbBuffers();
      } else {
        renderer.copyGrayscaleMsbBuffers();
      }
    }
  }
  const auto tDisplay = millis();
  // One more look before the waveform: a key pressed while the last plane was uploading would
  // otherwise wait out the whole gray refresh.
  if (!cancelled && cancel()) cancelled = true;
  // After displayGrayBuffer, not before: setRenderMode(BW) cancels an unfinished absolute pass and
  // would discard the planes just uploaded. When cancelled, it is that wanted cleanup.
  if (!cancelled) renderer.displayGrayBuffer();
  renderer.setRenderMode(GfxRenderer::BW);
  const auto tResync = millis();
  // Re-sync controller RAM from the B/W page for the next differential turn (the full-frame path
  // first puts the parked page back).
  if (strips) {
    renderer.cleanupGrayscaleWithFrameBuffer();
  } else {
    renderer.restoreBwBuffer();
  }
  LOG_DBG("ERS", "Gray pass (%s): planes=%lums display=%lums resync=%lums cancelled=%d",
          strips ? "strips" : "full frame", tDisplay - t0, tResync - tDisplay, millis() - tResync, cancelled);
  return cancelled ? GrayPassResult::Cancelled : GrayPassResult::Shown;
}

bool EpubReaderActivity::imageWantsGrayPass(const std::string& imagePath) {
  return !(FsHelpers::hasBmpExtension(imagePath) && BmpToFramebufferConverter::isMonochromeStatic(imagePath));
}

template <typename DrawPage, typename DrawPlanes, typename WantsGray>
void EpubReaderActivity::presentImagePage(const ImagePageSpec& spec, DrawPage&& drawPage, DrawPlanes&& drawPlanes,
                                          WantsGray&& wantsGray) {
  const auto cancel = [this] { return imageWarmShouldCancel(this); };
  // Every render draws the B/W page: the idle refine needs it in the framebuffer as the baseline
  // the planes' re-sync reads from (renderPage() cleared it), without driving the panel again.
  drawPage();
  const bool grayTones = wantsGray();
  if (spec.refineOnly) {
    // The B/W image is already a valid picture on the glass and the refine re-reads the pixel cache
    // several times: abandon it the instant the reader turns the page.
    imageWarmStampSnapshot_ = imageWarmInputStamp_.load(std::memory_order_relaxed);
    if (grayTones && !cancel()) runGrayPass(spec.gray, drawPlanes, cancel);
    ImageBlock::releaseRenderCache();
    if (grayTones) pagesUntilFullRefresh = 1;
    return;
  }

  // A FAST pass is differential: it only drives pixels that differ from the controller's previous
  // frame, so it cannot replace what is on the glass when that frame is not the previous page.
  // Three cases need the clean HALF base: the reader's first paint (pagesUntilFullRefresh == 0;
  // deep-sleep wake discards controller RAM, leaving the sleep screen on the panel -- #237), a
  // manual refresh, and gray planes from a preceding image page still sitting in that RAM (the
  // new image would be diffed against a gray plane and the old picture stay visible under it).
  const bool cleanBase = forcedRefreshPending || pagesUntilFullRefresh == 0 || renderer.panelHasGrayPlanes();
  forcedRefreshPending = false;
  const auto baseMode = cleanBase ? HalDisplay::HALF_REFRESH : HalDisplay::FAST_REFRESH;

  if (spec.absolute) {
    // UC8279: the absolute quality waveform takes its planes straight after the base.
    if (!renderer.displayGrayscaleBase(HalDisplay::GrayscaleMode::Absolute, baseMode)) {
      LOG_ERR("ERS", "Could not start absolute image page; displaying B/W");
      ReaderUtils::displayWithRefreshCycle(renderer, pagesUntilFullRefresh);
      return;
    }
    imageWarmStampSnapshot_ = imageWarmInputStamp_.load(std::memory_order_relaxed);
    runGrayPass(spec.gray, drawPlanes, cancel);
    pagesUntilFullRefresh = 1;
    return;
  }

  // The final image in one pass (no blank-white intermediate: it read as a flash on full-page
  // images); the grays follow once the reader rests on the page, so flipping through illustrations
  // costs one refresh each.
  if (spec.asyncBw) {
    renderer.displayBufferAsync(baseMode);
  } else {
    renderer.displayBuffer(baseMode);
  }
  // Only the retry's own render keeps the page from being retried again.
  if (!imageRetryRequested_.exchange(false, std::memory_order_relaxed)) {
    imageRetryKey_.store(NO_IMAGE_REFINE, std::memory_order_relaxed);
  }
  // A failed decode queues the idle step too, even without grays: readerLoop redraws the page then.
  if ((grayTones && renderer.grayscaleCapabilities().supported()) || ImageBlock::renderHadDecodeFailure()) {
    pendingImageRefine_.store(imageRefineKey(spec.page), std::memory_order_relaxed);
  }
  // Gray charge in the image region needs the HALF ghost-cleanup on the next page (#2190). An image
  // with no gray tones leaves none: normal cadence.
  if (grayTones) pagesUntilFullRefresh = 1;
}

void EpubReaderActivity::renderVerticalGrayPlanes(const bool withText, const bool withImages) {
  if (const VerticalPage* vpage = verticalSection ? verticalSection->getPage() : nullptr) {
    // Every strip re-reads an image's whole pixel cache, so images take the taller strip; text culls
    // out-of-band glyphs and stays on the smaller scratch.
    GrayPassSpec spec;
    spec.strips = renderer.supportsStripGrayscale();
    spec.stripRows = withImages ? 160 : 80;
    runGrayPass(
        spec, [&] { renderVerticalPageBody(*vpage, /*glyphsAlreadyWarm=*/true, /*imagesOnly=*/!withText); },
        [this] { return imageWarmShouldCancel(this); });
  }
  if (withImages) {
    ImageBlock::releaseRenderCache();
    // Image grays leave charge a plain FAST diff cannot clear; the next page takes the HALF cleanup.
    pagesUntilFullRefresh = 1;
  }
}

void EpubReaderActivity::buildNoticeThunk(void* ctx) {
  auto* self = static_cast<EpubReaderActivity*>(ctx);
  // The framebuffer is lent away for the duration of the chapter extraction; drawing then would
  // scribble on the bytes the inflate is using. The next page boundary retries naturally if a
  // later request is made; during layout the framebuffer is available and this draws at once.
  if (!self->renderer.hasFrameBuffer()) return;
  // Asked for before the reader's page appeared, which it now has: nothing to wait for.
  if (self->earlyPageActuallyDisplayed_) return;
  GUI.drawPopup(self->renderer, tr(STR_LOADING_POPUP));
  // The page render that follows repaints the whole screen over this, and a plain FAST leaves
  // the popup's glyphs ghosting underneath; take the absolute pass.
  self->pagesUntilFullRefresh = 1;
}

void EpubReaderActivity::tickVerticalBuild() {
  if (!verticalSection || !verticalSection->isBuilding()) {
    // The section was dropped mid-build (settings change, leaving the reader): nothing to finish.
    verticalBuildInProgress_.store(false, std::memory_order_relaxed);
    return;
  }
  if (verticalTickCount_ == 0) verticalTickWallStartMs_ = millis();
  const uint32_t sliceStart = millis();
  const VerticalSection::BuildStep step = verticalSection->buildSomeMore(BACKGROUND_BUILD_BUDGET_MS, &inputHeld);
  verticalTickBusyMs_ += millis() - sliceStart;
  verticalTickCount_++;
  if (step == VerticalSection::BuildStep::InProgress) return;
  LOG_DBG("ERS", "Background build: %u ticks, %u ms in slices over %u ms", static_cast<unsigned>(verticalTickCount_),
          static_cast<unsigned>(verticalTickBusyMs_), static_cast<unsigned>(millis() - verticalTickWallStartMs_));
  verticalTickCount_ = 0;
  verticalTickBusyMs_ = 0;
  verticalBuildInProgress_.store(false, std::memory_order_relaxed);
  if (step == VerticalSection::BuildStep::Failed) {
    LOG_ERR("ERS", "Failed to build vertical section");
    failedVerticalSpineIndex = currentSpineIndex;
    dropVerticalSection();
    requestUpdate();
    return;
  }
  // As after a build that ran to the end inside render(): the page the user read to is the truth
  // now. render() places it against the final page count (verticalBuildFinished_) and keeps the
  // early-rendered page on screen without a refresh.
  // A forward turn the build had not served yet still counts: land on the page it asked for.
  const int requested = midBuildTurnTarget_ >= 0 ? midBuildTurnTarget_ : verticalSection->pendingPageRequest();
  midBuildTurnTarget_ = -1;
  const int shown = requested >= 0 ? requested : earlyDisplayedPage_.load(std::memory_order_relaxed);
  if (shown >= 0) {
    pendingPageJump.reset();
    nextPageNumber = shown;
    // Numbered in THIS pagination already: nothing to carry across a re-pagination. The offset
    // saved when the book opened would otherwise win and undo the turns made during the build.
    cachedVisibleTextOffset.reset();
    cachedChapterTotalPageCount = 0;
  }
  verticalBuildFinished_ = true;
  // Under an open toolbar or panel the page on screen is already right; render() places the finished
  // chapter when the overlay closes, so the overlay is not repainted from under the reader.
  if (!overlayDrawn()) requestUpdate();
}

void EpubReaderActivity::requestVerticalBuildNotice() {
  // Not once the reader's page is on screen: the menu opens over it without waiting for the build.
  if (earlyPageActuallyDisplayed_) return;
  if (verticalBuildInProgress_.load(std::memory_order_relaxed) && verticalSection) {
    verticalSection->requestBuildNotice();
  }
}

void EpubReaderActivity::anchorPageThunk(void* ctx, const int pageIndex) {
  auto* self = static_cast<EpubReaderActivity*>(ctx);
  const std::lock_guard<std::mutex> turnGuard(self->buildTurnMutex_);
  self->anchorRealPage_.store(pageIndex, std::memory_order_relaxed);
  if (self->anchorSeedPage_ < 0) return;
  // Everything so far counted pages from the estimate; from here they count from the real index.
  const int delta = pageIndex - self->anchorSeedPage_;
  const auto rebase = [delta](const int page) { return page >= 0 ? std::max(0, page + delta) : page; };
  if (self->verticalSection) {
    const int req = self->verticalSection->pendingPageRequest();
    if (req >= 0) self->verticalSection->requestPageDuringBuild(rebase(req));
  }
  self->midBuildTurnTarget_ = rebase(self->midBuildTurnTarget_);
  self->earlyDisplayedPage_.store(rebase(self->earlyDisplayedPage_.load(std::memory_order_relaxed)),
                                  std::memory_order_relaxed);
}

void EpubReaderActivity::earlyRenderVerticalPageThunk(void* ctx, const VerticalPage& page, const int pageIndex) {
  static_cast<EpubReaderActivity*>(ctx)->earlyRenderVerticalPage(page, pageIndex);
}

void EpubReaderActivity::earlyRenderVerticalPage(const VerticalPage& page, const int pageIndex) {
  const ReaderUtils::ReaderRefreshScope readerRefresh;
  const auto start = millis();
  // Update the shown-page index BEFORE drawing (the render takes 0.7-3s): a button press
  // during the render should target the page AFTER this one, not re-request this one
  // (observed on device as the same page rendering twice back-to-back).
  // The full build reaching the page the preview build already drew: same text from the same
  // offset, so the screen is already right.
  if (anchorPreviewShown_.exchange(false, std::memory_order_relaxed)) {
    const bool isAnchorPage = pageIndex == anchorRealPage_.load(std::memory_order_relaxed);
    const bool same =
        isAnchorPage && page.visibleTextOffset == anchorPreviewStart_ && page.glyphs.size() == anchorPreviewGlyphs_;
    if (same) {
      {
        const std::lock_guard<std::mutex> turnGuard(buildTurnMutex_);
        earlyDisplayedPage_.store(pageIndex, std::memory_order_relaxed);
        if (pageIndex >= midBuildTurnTarget_) midBuildTurnTarget_ = -1;
      }
      if (verticalSection) verticalSection->currentPage = pageIndex;
      return;
    }
    if (isAnchorPage) {
      LOG_DBG("ERS", "Anchor page differs from the preview (page %d, start %u); drawing it", pageIndex,
              static_cast<unsigned>(page.visibleTextOffset));
    }
  }
  {
    const std::lock_guard<std::mutex> turnGuard(buildTurnMutex_);
    earlyDisplayedPage_.store(pageIndex, std::memory_order_relaxed);
    if (pageIndex >= midBuildTurnTarget_) midBuildTurnTarget_ = -1;  // that turn has been served
  }
  if (leavingReader()) return;
  if (anchorPreviewBuild_) {
    anchorPreviewStart_ = page.visibleTextOffset;
    anchorPreviewGlyphs_ = page.glyphs.size();
  }
  // Renders between build slices (the menu opening over this page) draw the section's current page.
  if (verticalSection) verticalSection->currentPage = pageIndex;
  renderer.clearScreen();
  duringEarlyBuildRender_ = true;  // the build is paused mid-layout; prewarm keeps its high floor
  // Without PSRAM the prewarm sits on top of the paused layout's working set: about 20 KB per font
  // style on the page (glyph buffers plus the kern tables it loads). When that would leave less than
  // EARLY_PREWARM_MARGIN free, load the glyphs on demand instead (~25 ms each from SD).
  bool skipPrewarm = false;
  if (!HalMemory::hasPsram()) {
    constexpr uint32_t PREWARM_COST_PER_STYLE = 20 * 1024;
    constexpr uint32_t EARLY_PREWARM_MARGIN = 16 * 1024;
    const uint8_t styleMask =
        std::accumulate(page.glyphs.begin(), page.glyphs.end(), uint8_t{0},
                        [](uint8_t m, const auto& g) { return static_cast<uint8_t>(m | (1u << (g.style & 0x03))); });
    const uint32_t cost = std::max(1, __builtin_popcount(styleMask)) * PREWARM_COST_PER_STYLE;
    // A style's glyph buffer is one block of up to ~14 KB, so a fragmented heap fails it too.
    constexpr uint32_t PREWARM_MIN_BLOCK = 16 * 1024;
    const uint32_t freeHeap = ESP.getFreeHeap();
    const uint32_t maxAlloc = ESP.getMaxAllocHeap();
    skipPrewarm = freeHeap < cost + EARLY_PREWARM_MARGIN || maxAlloc < PREWARM_MIN_BLOCK;
    LOG_DBG("ERS", "Early page: free=%u maxAlloc=%u, prewarm needs ~%u: %s", freeHeap, maxAlloc, cost,
            skipPrewarm ? "glyphs on demand" : "prewarm");
  }
  // glyphsAlreadyWarm only skips the prewarm; unwarmed glyphs then load on demand.
  renderVerticalPageBody(page, /*glyphsAlreadyWarm=*/skipPrewarm);
  duringEarlyBuildRender_ = false;
  // Into the SAME buffer as the page and before the single displayBuffer() below, so it costs no extra
  // refresh. Safe mid-build: renderStatusBar() reads estimatedTotalPages() and marks an estimate with
  // "~". Without it the bar is absent for a vertical chapter's first pages, until the build ends and
  // ordinary renders take over (horizontal has no early-render path).
  renderStatusBar();
  earlyPageNeedsRepaint_ = false;
  // An open toolbar or panel (a size change from the Text panel) stays on screen: snapshot the new
  // page under it for the panel steps that restore it, then draw the chrome into the same refresh.
  if (overlayDrawn() && usesToolbarMenu() && toolbarUi) {
    discardOverlayPage();
    if (HalMemory::hasPsram()) {
      overlayPageStored = renderer.storeBwBuffer(OVERLAY_SNAPSHOT_HEADROOM);
    }
    renderOverlay();
    if (overlayPopup.isActive()) overlayPopup.render(renderer);
    owedOverlayOp_.store(static_cast<uint8_t>(OwedOverlayOp::None));
  }
  // A relayout in place owes the HALF pass (see the reflow in render()): the early page takes it, so
  // the page after the build is not drawn again only to clear the old layout.
  ReaderUtils::displayWithRefreshCycle(renderer, pagesUntilFullRefresh);
  earlyPageActuallyDisplayed_ = true;
  earlyPageLoanCount_ = renderer.frameBufferLoanCount();
  // The build resumes the moment this returns and needs its headroom back: the prewarm above
  // re-claimed font page slots and the glyph slab that the build path released before starting,
  // and an image on the page loaded up to 96 KB of pixel cache that nothing else frees mid-build.
  releaseRenderFontMemory();
  ImageBlock::releaseRenderCache();
  LOG_DBG("ERS", "Early first render of page %d in %dms", pageIndex, millis() - start);
}

void EpubReaderActivity::repaintEarlyPageIfNeeded() {
  // The early page's status bar shows an estimated page count ("~"); the next page drawn shows the
  // real one, so a changed count alone costs no refresh. Repaint only when the page must be drawn
  // again (an overlay closed over it, or the build lent the framebuffer and handed it back white).
  if (!earlyPageNeedsRepaint_ || !renderer.hasFrameBuffer()) return;
  earlyPageNeedsRepaint_ = false;
  updateChapterPageSpan(lastViewportWidth, lastViewportHeight);
  const VerticalPage* page = verticalSection ? verticalSection->getPage() : nullptr;
  if (!page) return;  // not now: the next page turn draws the bar anyway
  renderer.clearScreen();
  renderVerticalPageBody(*page);
  renderStatusBar();
  renderer.displayBuffer();
}

int EpubReaderActivity::clippingAtPoint(const Page& page, const int x, const int y) const {
  int top, right, bottom, left;
  renderer.getOrientedViewableTRBL(&top, &right, &bottom, &left);
  const int fontId = effectiveReaderFontId();
  const uint32_t signature = readerRenderSpecSignature(readerSpec(buildViewportWidth, buildViewportHeight));
  uint16_t wordIndex = 0;
  for (const auto& element : page.elements) {
    if (element->getTag() != TAG_PageLine) continue;
    const auto& line = static_cast<const PageLine&>(*element);
    const auto& block = line.getBlock();
    if (!block || !block->valid()) continue;
    for (uint16_t i = 0; i < block->wordCount(); ++i) {
      const char* text = block->wordText(i);
      if (!clippingText::hasVisibleText(text)) continue;
      const auto style = static_cast<EpdFontFamily::Style>(block->wordStyle(i) & ~EpdFontFamily::UNDERLINE);
      const int width = clippingWordWidth(renderer, clippingWordFont(*block, i, fontId), block->laidOutWord(i), style);
      if (width <= 0) continue;
      const uint16_t index = wordIndex++;
      const Rect rect =
          clippingWordRect(renderer, fontId, line, i, top + SETTINGS.screenMargin, left + SETTINGS.screenMargin, width);
      if (x < rect.x || x >= rect.x + rect.width || y < rect.y || y >= rect.y + rect.height) continue;
      const auto range = block->wordSourceRange(i);
      for (size_t j = 0; j < CLIPPINGS.clippingCount(); ++j) {
        if (clippingContainsWord(*CLIPPINGS.clippingAt(j), currentSpineIndex, section->currentPage, section->pageCount,
                                 signature, index, range.start, range.end))
          return static_cast<int>(j);
      }
    }
  }
  return -1;
}

void EpubReaderActivity::recordTapLines(const Page& page, const int fontId, const int marginTop, const int marginLeft) {
  portENTER_CRITICAL(&tapLinesMux_);
  tapLinesValid_ = false;
  portEXIT_CRITICAL(&tapLinesMux_);

  uint8_t count = 0;
  for (const auto& element : page.elements) {
    if (element->getTag() != TAG_PageLine) continue;
    const auto& line = static_cast<const PageLine&>(*element);
    const auto& block = line.getBlock();
    if (!block || !block->valid()) continue;
    int first = -1;
    int last = -1;
    for (uint16_t i = 0; i < block->wordCount(); ++i) {
      if (!clippingText::hasVisibleText(block->wordText(i))) continue;
      if (first < 0) first = i;
      last = i;
    }
    if (first < 0) continue;
    if (count == MAX_TAP_LINES) return;  // stays invalid: textAtPoint scans the page itself
    const auto wordRect = [&](const uint16_t i) {
      const auto style = static_cast<EpdFontFamily::Style>(block->wordStyle(i) & ~EpdFontFamily::UNDERLINE);
      const char* text = block->wordText(i);
      const int width = clippingWordWidth(renderer, clippingWordFont(*block, i, fontId), block->laidOutWord(i), style);
      return clippingWordRect(renderer, fontId, line, i, marginTop, marginLeft, std::max(width, 0));
    };
    const Rect a = wordRect(static_cast<uint16_t>(first));
    const Rect b = first == last ? a : wordRect(static_cast<uint16_t>(last));
    tapLines_[count++] = {static_cast<int16_t>(a.x), static_cast<int16_t>(a.y), static_cast<int16_t>(b.x + b.width),
                          static_cast<int16_t>(a.y + a.height)};
  }
  const auto slop = static_cast<int16_t>(renderer.getLineHeight(fontId) / 2);
  portENTER_CRITICAL(&tapLinesMux_);
  tapLineCount_ = count;
  tapSlop_ = slop;
  tapLinesValid_ = true;
  portEXIT_CRITICAL(&tapLinesMux_);
}

bool EpubReaderActivity::textAtPoint(const int x, const int y, const int reach, bool* const unknown) {
  if (unknown) *unknown = false;
  if (!verticalSection) {
    // The lines recorded when the page was drawn, so a tap during its refresh still counts. A
    // fingertip is not a stylus: up to half a line around a line of text is still on it, and the
    // word-select screen then picks the nearest word.
    bool valid = false;
    bool hit = false;
    portENTER_CRITICAL(&tapLinesMux_);
    if (tapLinesValid_) {
      valid = true;
      for (uint8_t i = 0; i < tapLineCount_ && !hit; ++i) {
        const TapLine& line = tapLines_[i];
        const int slop = tapSlop_ * reach;
        hit = x >= line.left - slop && x < line.right + slop && y >= line.top - slop && y < line.bottom + slop;
      }
    }
    portEXIT_CRITICAL(&tapLinesMux_);
    if (valid) return hit;
  }
  int top, right, bottom, left;
  renderer.getOrientedViewableTRBL(&top, &right, &bottom, &left);
  const int fontId = effectiveReaderFontId();
  // A bounded wait: a page still drawing (the touch already stopped background work) ends within it,
  // so the tap is not misread as empty space; a chapter build can hold the lock for seconds and must
  // not stall input that long. A timeout reports neither text nor space (see `unknown`).
  RenderLock lock{RenderLock::TryFor{1500}};
  if (!lock.held()) {
    if (unknown) *unknown = true;
    return false;
  }
  if (verticalSection) {
    struct Hit {
      int x;
      int y;
      int reach;
      bool found;
    } hit{x, y, reach, false};
    const VerticalPage* vpage = verticalSection->getPage();
    // A chapter still being laid out cannot serve its page here; the lookup panel can (it drops
    // the build and keeps the page), and finds no word if the tap was not on one.
    if (!vpage) return verticalBuildInProgress_.load(std::memory_order_relaxed);
    forEachVerticalClipCell(renderer, *vpage, fontId, left + SETTINGS.screenMargin, top + SETTINGS.screenMargin, &hit,
                            [](void* ctx, const VerticalClipCell& cell) {
                              auto& h = *static_cast<Hit*>(ctx);
                              // Half a cell per step of reach beyond the cell itself.
                              const int slop = (h.reach - 1) * cell.width / 2;
                              h.found = h.x >= cell.x - slop && h.x < cell.x + cell.width + slop &&
                                        h.y >= cell.y - slop && h.y < cell.y + cell.height + slop;
                              return !h.found;
                            });
    return hit.found;
  }
  if (!section) return false;
  const auto page = section->loadPage(section->currentPage);
  if (!page) return false;
  // A fingertip is not a stylus: the gap between two words or two lines still counts as the
  // nearer word, up to half a line out. The word-select screen then picks that nearest word.
  const int slop = renderer.getLineHeight(fontId) / 2 * reach;
  for (const auto& element : page->elements) {
    if (element->getTag() != TAG_PageLine) continue;
    const auto& line = static_cast<const PageLine&>(*element);
    const auto& block = line.getBlock();
    if (!block || !block->valid()) continue;
    for (uint16_t i = 0; i < block->wordCount(); ++i) {
      const char* text = block->wordText(i);
      if (!clippingText::hasVisibleText(text)) continue;
      const auto style = static_cast<EpdFontFamily::Style>(block->wordStyle(i) & ~EpdFontFamily::UNDERLINE);
      const int width = clippingWordWidth(renderer, clippingWordFont(*block, i, fontId), block->laidOutWord(i), style);
      if (width <= 0) continue;
      const Rect rect =
          clippingWordRect(renderer, fontId, line, i, top + SETTINGS.screenMargin, left + SETTINGS.screenMargin, width);
      if (x >= rect.x - slop && x < rect.x + rect.width + slop && y >= rect.y - slop &&
          y < rect.y + rect.height + slop) {
        return true;
      }
    }
  }
  return false;
}

bool EpubReaderActivity::drawClippingHighlights(const Page& page, const int fontId, const int orientedMarginTop,
                                                const int orientedMarginLeft) const {
  if (!section || !CLIPPINGS.hasClippings() || section->currentPage < 0 || section->currentPage >= section->pageCount) {
    return false;
  }

  size_t chapterClippings = 0;
  for (size_t i = 0; i < CLIPPINGS.clippingCount(); ++i) {
    if (CLIPPINGS.clippingAt(i)->spineIndex == currentSpineIndex) ++chapterClippings;
  }
  if (!chapterClippings) return false;

  const auto started = millis();
  size_t highlightedWords = 0;
  const uint16_t currentPage = static_cast<uint16_t>(section->currentPage);
  const uint32_t layoutSignature = readerRenderSpecSignature(readerSpec(buildViewportWidth, buildViewportHeight));
  const auto isHighlighted = [&](const uint16_t wordIndex, const TextBlock::SourceRange range) {
    // ponytail: scan at most 256 C3 / 1024 S3 clippings per word; index by chapter if this becomes slow.
    for (size_t index = 0; index < CLIPPINGS.clippingCount(); ++index) {
      const Clipping& clipping = *CLIPPINGS.clippingAt(index);
      if (clippingContainsWord(clipping, static_cast<uint16_t>(currentSpineIndex), currentPage, section->pageCount,
                               layoutSignature, wordIndex, range.start, range.end))
        return true;
    }
    return false;
  };

  const auto fillHighlight = [&](const int x, const int y, const int width, const int height) {
    if (BoardConfig::isEegoA4() && renderer.getRenderMode() != GfxRenderer::BW) {
      // Gray planes start at zero and use set bits for ink, opposite to B/W.
      // MSB plane only: light gray.
      if (renderer.getRenderMode() != GfxRenderer::GRAYSCALE_MSB) return;
      for (int py = y + (y & 1); py < y + height; py += 2) {
        for (int px = x + (x & 1); px < x + width; px += 2) renderer.drawPixel(px, py, false);
      }
    } else {
      renderer.fillRectDither(x, y, width, height, Color::LightGray);
    }
  };

  uint16_t pageWordIndex = 0;
  for (const auto& element : page.elements) {
    if (element->getTag() != TAG_PageLine) continue;
    const auto& line = static_cast<const PageLine&>(*element);
    const auto& block = line.getBlock();
    if (!block || !block->valid()) continue;
    bool hasPreviousHighlight = false;
    int previousHighlightX = 0;
    int previousHighlightWidth = 0;
    for (uint16_t i = 0; i < block->wordCount(); ++i) {
      const char* text = block->wordText(i);
      if (!clippingText::hasVisibleText(text)) continue;
      const auto style = static_cast<EpdFontFamily::Style>(block->wordStyle(i) & ~EpdFontFamily::UNDERLINE);
      int width = clippingWordWidth(renderer, clippingWordFont(*block, i, fontId), block->laidOutWord(i), style);
      if (width <= 0) continue;
      const uint16_t wordIndex = pageWordIndex++;
      if (!isHighlighted(wordIndex, block->wordSourceRange(i))) {
        hasPreviousHighlight = false;
        continue;
      }

      const Rect rect = clippingWordRect(renderer, fontId, line, i, orientedMarginTop, orientedMarginLeft, width);
      const int x = rect.x;
      const int y = rect.y;
      width = rect.width;
      if (width > 0) {
        const int highlightRight = x + width;
        const int previousHighlightRight = previousHighlightX + previousHighlightWidth;
        if (hasPreviousHighlight && previousHighlightRight < x) {
          fillHighlight(previousHighlightRight, y, x - previousHighlightRight, renderer.getLineHeight(fontId));
        } else if (hasPreviousHighlight && highlightRight < previousHighlightX) {
          fillHighlight(highlightRight, y, previousHighlightX - highlightRight, renderer.getLineHeight(fontId));
        }
        fillHighlight(x, y, width, renderer.getLineHeight(fontId));
        previousHighlightX = x;
        previousHighlightWidth = width;
        hasPreviousHighlight = true;
        ++highlightedWords;
      } else {
        hasPreviousHighlight = false;
      }
    }
  }
  LOG_DBG("CLIP", "Highlight pass: chapter_clips=%u highlighted_words=%u time=%lums",
          static_cast<unsigned>(chapterClippings), static_cast<unsigned>(highlightedWords), millis() - started);
  return highlightedWords != 0;
}

namespace {
struct VerticalClipMatch {
  int spineIndex;
  uint16_t page;
  uint16_t pageCount;
  uint32_t signature;
  uint16_t cellIndex = 0;
  // hit test
  int x = -1;
  int y = -1;
  int hit = -1;
  // highlight pass
  const GfxRenderer* renderer = nullptr;
  size_t highlighted = 0;
  uint32_t liveStart = UINT32_MAX;  // a clip selection in progress, drawn like a saved clipping
  uint32_t liveEnd = 0;
};

int clippingIndexForCell(const VerticalClipMatch& m, const uint16_t cellIndex, const VerticalClipCell& cell) {
  for (size_t j = 0; j < CLIPPINGS.clippingCount(); ++j) {
    if (clippingContainsWord(*CLIPPINGS.clippingAt(j), static_cast<uint16_t>(m.spineIndex), m.page, m.pageCount,
                             m.signature, cellIndex, cell.startOffset, cell.endOffset))
      return static_cast<int>(j);
  }
  return -1;
}
}  // namespace

int EpubReaderActivity::verticalClippingAtPoint(const VerticalPage& vpage, const int x, const int y) const {
  if (!verticalSection || !CLIPPINGS.hasClippings()) return -1;
  int top, right, bottom, left;
  renderer.getOrientedViewableTRBL(&top, &right, &bottom, &left);
  VerticalClipMatch m{currentSpineIndex, static_cast<uint16_t>(verticalSection->currentPage),
                      verticalSection->pageCount,
                      readerRenderSpecSignature(readerSpec(buildViewportWidth, buildViewportHeight))};
  m.x = x;
  m.y = y;
  forEachVerticalClipCell(
      renderer, vpage, effectiveReaderFontId(), left + SETTINGS.screenMargin, top + SETTINGS.screenMargin, &m,
      [](void* ctx, const VerticalClipCell& cell) {
        auto& m = *static_cast<VerticalClipMatch*>(ctx);
        const uint16_t index = m.cellIndex++;
        if (m.x < cell.x || m.x >= cell.x + cell.width || m.y < cell.y || m.y >= cell.y + cell.height) return true;
        m.hit = clippingIndexForCell(m, index, cell);
        return m.hit < 0;
      });
  return m.hit;
}

void EpubReaderActivity::drawVerticalClippingHighlights(const VerticalPage& vpage, const int orientedMarginTop,
                                                        const int orientedMarginLeft) const {
  if (!verticalSection || verticalSection->currentPage < 0 ||
      verticalSection->currentPage >= verticalSection->pageCount) {
    return;
  }
  size_t chapterClippings = 0;
  for (size_t i = 0; i < CLIPPINGS.clippingCount(); ++i) {
    if (CLIPPINGS.clippingAt(i)->spineIndex == currentSpineIndex) ++chapterClippings;
  }
  const bool live = liveSelectionStart < liveSelectionEnd;
  if (!chapterClippings && !live) return;

  const auto started = millis();
  VerticalClipMatch m{currentSpineIndex, static_cast<uint16_t>(verticalSection->currentPage),
                      verticalSection->pageCount,
                      readerRenderSpecSignature(readerSpec(buildViewportWidth, buildViewportHeight))};
  m.renderer = &renderer;
  m.liveStart = liveSelectionStart;
  m.liveEnd = liveSelectionEnd;
  forEachVerticalClipCell(renderer, vpage, effectiveReaderFontId(), orientedMarginLeft, orientedMarginTop, &m,
                          [](void* ctx, const VerticalClipCell& cell) {
                            auto& m = *static_cast<VerticalClipMatch*>(ctx);
                            const bool inSelection = cell.startOffset < m.liveEnd && m.liveStart < cell.endOffset;
                            const bool inClipping = clippingIndexForCell(m, m.cellIndex++, cell) >= 0 || inSelection;
                            if (inClipping) {
                              m.renderer->fillRectDither(cell.x, cell.y, cell.width, cell.height, Color::LightGray);
                              m.highlighted++;
                            }
                            return true;
                          });
  LOG_DBG("CLIP", "Vertical highlight pass: chapter_clips=%u cells=%u time=%lums",
          static_cast<unsigned>(chapterClippings), static_cast<unsigned>(m.highlighted), millis() - started);
}

void EpubReaderActivity::startVerticalClipSelection(const int initialX, const int initialY, const int dragX,
                                                    const int dragY) {
  if (!verticalSection || !epub) return;
  // The page is copied below; a running build could still replace the section underneath.
  if (verticalBuildInProgress_.load(std::memory_order_relaxed)) {
    LOG_ERR("CLIP", "Vertical chapter still building; clipping selection refused");
    requestUpdate();
    return;
  }
  // Everything that reads the section's page slot happens under the render lock: the render
  // task's warm tail re-faults that slot for the next page, which is why the activity gets a COPY
  // of the page. startActivityForResult() only queues, so it is called after the lock is released.
  std::unique_ptr<ClipSelectionActivity> activity;
  uint16_t pageNumber = 0;
  uint16_t pageCount = 0;
  {
    RenderLock lock(*this);
    const VerticalPage* vpage = verticalSection->getPage();
    if (!vpage || vpage->isImagePage()) {
      requestUpdate();
      return;
    }
    if (initialX >= 0 && dragX < 0 && CLIPPINGS.hasClippings()) {
      const int clippingIndex = verticalClippingAtPoint(*vpage, initialX, initialY);
      if (clippingIndex >= 0) {
        invalidatePageSnapshot();
        const bool removed = CLIPPINGS.removeClippingAt(static_cast<size_t>(clippingIndex));
        if (!removed) LOG_ERR("CLIP", "Failed to delete highlighted clipping %d", clippingIndex);
        clippingMessage = removed ? StrId::STR_CLIPPING_REMOVED : StrId::STR_CLIPPING_DELETE_FAILED;
        showClippingMessage = true;
        clippingMessageTime = millis();
        requestUpdate();
        return;
      }
    }
    // The copy is the page's glyph vector plus its text pool; refuse rather than abort on a heap
    // that cannot hold it (vector copies are not nothrow).
    // Three blocks go on the heap for a selection: this page copy, the activity's cell boxes and
    // its text pool. Font caches are what splits the heap after a long session (device: 58 KB
    // free, 20 KB largest block, and the boxes still failed); the activity prewarms the page's
    // glyphs again anyway, so dropping them first costs nothing.
    releaseReloadableMemory();
    LOG_DBG("CLIP", "Vertical selection: maxAlloc after reclaim = %u", ESP.getMaxAllocHeap());
    const size_t copyBytes = vpage->glyphs.size() * sizeof(VerticalGlyph) + 4 * 1024;
    const size_t cellBytes = ClipSelectionActivity::verticalCellBytes();
    if (ESP.getMaxAllocHeap() < std::max(copyBytes, cellBytes) + 4 * 1024 ||
        ESP.getFreeHeap() < copyBytes + cellBytes + 8 * 1024) {
      LOG_ERR("CLIP", "Not enough heap to copy the vertical page (%u bytes)", static_cast<unsigned>(copyBytes));
      clippingMessage = StrId::STR_LOW_MEMORY_RETRY;
      showClippingMessage = true;
      clippingMessageTime = millis();
      requestUpdate();
      return;
    }
    pageNumber = static_cast<uint16_t>(verticalSection->currentPage);
    pageCount = verticalSection->pageCount;
    pageSnapshotArmed_ = true;  // the selection repaints this page, and so does its close
    int marginTop, marginRight, marginBottom, marginLeft;
    renderer.getOrientedViewableTRBL(&marginTop, &marginRight, &marginBottom, &marginLeft);
    marginTop += SETTINGS.screenMargin;
    marginLeft += SETTINGS.screenMargin;
    activity =
        makeUniqueNoThrow<ClipSelectionActivity>(renderer, mappedInput, VerticalPage(*vpage), useFurigana(), marginLeft,
                                                 marginTop, effectiveReaderFontId(), initialX, initialY);
  }
  if (!activity) {
    LOG_ERR("CLIP", "OOM: vertical clipping selection");
    clippingMessage = StrId::STR_LOW_MEMORY_RETRY;
    showClippingMessage = true;
    clippingMessageTime = millis();
    requestUpdate();
    return;
  }
  activity->setRepaintPage(this, &repaintPageForPanelThunk);
  activity->setLiveSelection(this, &setLiveSelectionThunk);
  activity->setCellPx(verticalCellPx(renderer, effectiveReaderFontId()));
  if (dragX >= 0) activity->continueDragFrom(dragX, dragY);
  if (buildViewportWidth == 0 || buildViewportHeight == 0) {
    LOG_ERR("CLIP", "Cannot anchor clipping before the reader viewport is initialized");
    requestUpdate();
    return;
  }
  const uint32_t layoutSignature = readerRenderSpecSignature(readerSpec(buildViewportWidth, buildViewportHeight));
  const uint16_t spineIndex = static_cast<uint16_t>(currentSpineIndex);

  std::string chapterTitle;
  const int tocIndex = epub->getTocIndexForSpineIndex(currentSpineIndex);
  if (tocIndex >= 0) chapterTitle = epub->getTocItem(tocIndex).title;
  std::string bookTitle = epub->getTitle();
  std::string author = epub->getAuthor();

  startActivityForResult(std::move(activity), [this, spineIndex, pageNumber, pageCount, layoutSignature,
                                               bookTitle = std::move(bookTitle), author = std::move(author),
                                               chapterTitle = std::move(chapterTitle)](const ActivityResult& result) {
    setLiveSelectionThunk(this, UINT32_MAX, 0);  // the page goes back to saved clippings only
    if (result.isCancelled) {
      requestUpdate();
      return;
    }
    const auto& clipping = std::get<ClippingResult>(result.data);
    if (clipping.action == ClippingResult::Action::Unavailable) {
      clippingMessage = StrId::STR_LOW_MEMORY_RETRY;
      showClippingMessage = true;
      clippingMessageTime = millis();
      requestUpdate();
      return;
    }
    if (clipping.action == ClippingResult::Action::Bookmark) {
      addBookmark();
      showBookmarkMessage = true;
      bookmarkMessageTime = millis();
      requestUpdate();
      return;
    }
    if (clipping.action == ClippingResult::Action::Lookup) {
      // The framebuffer still holds the selection bar and handles; the panel repaints the page under them.
      openDictionaryWordSelect(/*pageOnScreen=*/false, clipping.firstWordX, clipping.firstWordY, clipping.text);
      return;
    }
    if (clipping.action == ClippingResult::Action::Translate) {
      // Repaint the page first so the selection card is gone from the panel's background.
      pendingTranslationText = clipping.text;
      openPanelAfterRender(PanelAfterRender::Translation);
      return;
    }
    invalidatePageSnapshot();
    const auto addResult =
        CLIPPINGS.addClipping(spineIndex, pageNumber, pageNumber, pageCount, clipping.startWordIndex,
                              clipping.endWordIndex, clipping.wordCount, chapterTitle.c_str(), UINT16_MAX,
                              clipping.text, layoutSignature, clipping.startOffset, clipping.endOffset);
    bool exported = false;
    if (addResult == ClippingStore::AddResult::Added) {
      exported = ClippingsManager::saveClipping(bookTitle, author, chapterTitle, pageNumber + 1, clipping.text);
    }
    clippingMessage = addResult == ClippingStore::AddResult::LimitReached ? StrId::STR_CLIPPING_LIMIT_REACHED
                      : exported                                          ? StrId::STR_CLIPPING_SAVED
                      : addResult == ClippingStore::AddResult::Added      ? StrId::STR_CLIPPING_EXPORT_FAILED
                                                                          : StrId::STR_CLIPPING_FAILED;
    showClippingMessage = true;
    clippingMessageTime = millis();
    requestUpdate();
  });
}

EpubReaderActivity::ChapterPageInfo EpubReaderActivity::chapterPageInfo() const {
  const auto span = sectionPageSpan();
  const int rawPageCount = span.count;
  const int sectionPage = span.page;
  const int sectionPageCount = span.count;

  // Display page numbering spans the ToC chapter, not just this spine file; book progress is
  // page-based (pages read / total pages) with byte weighting only as a bootstrap fallback.
  updateChapterPageSpan(lastViewportWidth, lastViewportHeight);
  const int currentPage = chapterPagesBefore + sectionPage;
  const int pageCount = std::max(chapterPagesTotal, currentPage);

  float bookProgress;
  if (bookPagesTotal > 0) {
    bookProgress = 100.0f * static_cast<float>(bookPagesBefore + sectionPage) / static_cast<float>(bookPagesTotal);
  } else {
    // sectionPage is 1-based, so the fraction is of the pages BEHIND you: page 1 of 10 is 0.0
    // through the chapter, not 0.1. Using it raw also read 100% through the chapter in the one
    // case this branch exists for, a chapter with no pages laid out yet, where the span falls
    // back to {1, 1}. Switching a book to vertical then reported 99% of the book, since spine 1
    // of 3 ends there. The reader menu has always computed it this way.
    const float sectionChapterProg =
        (rawPageCount > 0) ? (static_cast<float>(sectionPage - 1) / sectionPageCount) : 0.0f;
    bookProgress = epub->calculateProgress(currentSpineIndex, sectionChapterProg) * 100;
  }
  return {currentPage, pageCount, bookProgress};
}

void EpubReaderActivity::renderStatusBar() const {
  const auto [currentPage, pageCount, bookProgress] = chapterPageInfo();

  std::string title;

  int textYOffset = 0;
  const auto sb = SETTINGS.statusBarSpec();

  const auto note = linkNoteTitle.draw(sb.showsTitle(), bleturner::linkNote());
  if (note == bleturner::LinkNote::Connected) {
    const auto peer = bleturner::linked();
    char connected[64];
    snprintf(connected, sizeof(connected), tr(STR_BT_CONNECTED_TO), peer.name[0] != '\0' ? peer.name : peer.addr);
    title = connected;
  } else if (note == bleturner::LinkNote::LowMemory) {
    title = tr(STR_BT_LOW_MEMORY);
  } else if (note == bleturner::LinkNote::Unmapped) {
    title = tr(STR_BT_MAP_REMOTE);
  } else if (note != bleturner::LinkNote::None) {
    title = note == bleturner::LinkNote::Connecting ? tr(STR_BT_CONNECTING) : tr(STR_BT_FAILED);
  } else if (automaticPageTurnActive) {
    title = tr(STR_AUTO_TURN_ENABLED) + std::to_string(60 * 1000 / pageTurnDuration);

    // calculates textYOffset when rendering title in status bar
    const uint8_t statusBarHeight = UITheme::getInstance().getStatusBarHeight();

    // offsets text if no status bar or progress bar only
    if (statusBarHeight == 0 || statusBarHeight == UITheme::getInstance().getProgressBarHeight()) {
      textYOffset += UITheme::getInstance().getMetrics().statusBarVerticalMargin;
    }

  } else if (sb.titleMode == CrossPointSettings::STATUS_BAR_TITLE::CHAPTER_TITLE) {
    // The lookup reads book.bin; a page render draws the bar several times.
    if (statusTitleSpine != currentSpineIndex && epub) {
      const int tocIndex = epub->getTocIndexForSpineIndex(currentSpineIndex);
      statusTitle = tocIndex != -1 ? epub->getTocItem(tocIndex).title : tr(STR_UNNAMED);
      statusTitleSpine = currentSpineIndex;
    }
    title = epub ? statusTitle : tr(STR_UNNAMED);
  } else if (sb.titleMode == CrossPointSettings::STATUS_BAR_TITLE::BOOK_TITLE) {
    title = epub->getTitle();
  }

  // section is null in vertical mode (verticalSection owns the chapter there), and null again
  // between chapters -- upstream can't hit either case, so its call was unguarded.
  const bool building = section && section->isBuilding();
  // Time left is measured in the unit the pace learns from, from the top of the page on screen (it
  // is still to be read): characters where the book has a count, else the share of the book's
  // bytes. Pages are the fallback while the position is unknown.
  int timeLeftSeconds = -1;
  if (sb.timeLeftMode != CrossPointSettings::TIME_LEFT_HIDE) {
    const float here = textProgress();
    const CharCount left = statusBarCharCount(sb.timeLeftMode == CrossPointSettings::TIME_LEFT_CHAPTER
                                                  ? CrossPointSettings::CHAR_COUNT_CHAPTER
                                                  : CrossPointSettings::CHAR_COUNT_BOOK);
    if (left.visible()) timeLeftSeconds = readingPace.secondsForChars(static_cast<uint32_t>(left.total - left.read));
    if (timeLeftSeconds < 0) {
      if (here >= 0.0f) {
        const float end = sb.timeLeftMode == CrossPointSettings::TIME_LEFT_CHAPTER ? chapterEndProgress : 1.0f;
        timeLeftSeconds = readingPace.secondsForProgress(std::max(0.0f, end - here) * 10000.0f);
      } else if (sb.timeLeftMode == CrossPointSettings::TIME_LEFT_CHAPTER) {
        timeLeftSeconds = readingPace.secondsForPages(std::max(1, pageCount - currentPage + 1));
      } else {
        timeLeftSeconds = readingPace.secondsForProgress(std::max(0.0f, 10000.0f - bookProgress * 100.0f));
      }
    }
  }
  GUI.drawStatusBar(renderer, bookProgress, currentPage, pageCount, title, 0, textYOffset, true, currentPageBookmarked,
                    building, timeLeftSeconds, statusBarCharCount(sb.charCountMode));
}

int32_t EpubReaderActivity::charsReadInFile(int& file) const {
  file = -1;
  if (!section && !verticalSection) return -1;
  // Zero until the file is laid out to its end.
  const uint32_t fileChars = verticalSection ? verticalSection->readableChars : section->readableChars;
  const uint32_t fileVisibleChars = verticalSection ? verticalSection->visibleChars : section->visibleChars;
  const auto pageOffset = visibleOffsetForPage(shownPage(-1));
  if (fileChars == 0 || fileVisibleChars == 0 || !pageOffset) return -1;
  file = currentSpineIndex;
  return static_cast<int32_t>(CharCount::countedBefore(*pageOffset, fileChars, fileVisibleChars));
}

CharCount EpubReaderActivity::statusBarCharCount(const uint8_t mode) const {
  if (mode == CrossPointSettings::CHAR_COUNT_HIDE || !charTotals.valid || (!section && !verticalSection)) return {};
  // Both totals stay 0 until the chapter is laid out to its end.
  const uint32_t fileChars = verticalSection ? verticalSection->readableChars : section->readableChars;
  const uint32_t fileVisibleChars = verticalSection ? verticalSection->visibleChars : section->visibleChars;
  const auto pageOffset = visibleOffsetForPage(shownPage(-1));
  if (fileChars == 0 || fileVisibleChars == 0 || !pageOffset) return {};
  const uint32_t inFile = CharCount::countedBefore(*pageOffset, fileChars, fileVisibleChars);

  const bool book = mode == CrossPointSettings::CHAR_COUNT_BOOK;
  const uint32_t total = book ? charTotals.bookTotal : charTotals.chapterTotal;
  const uint32_t read = std::min((book ? charTotals.bookBefore : charTotals.chapterBefore) + inFile, total);
  return {static_cast<int32_t>(read), static_cast<int32_t>(total),
          book ? charTotals.bookEstimated : charTotals.chapterEstimated};
}

ReaderRenderSpec EpubReaderActivity::readerSpec(const uint16_t viewportWidth, const uint16_t viewportHeight) const {
  ReaderRenderSpec spec = SETTINGS.readerRenderSpec(viewportWidth, viewportHeight);
  spec.fontId = effectiveReaderFontId();
  spec.furiganaEnabled = useFurigana();
  spec.furiganaSize = furiganaSize();
  spec.rubyScale = ruby::scaleForSize(spec.furiganaSize);
  // Drawing reads the ruby scale from the renderer; it follows the spec the pages are laid out with.
  renderer.setRubyScale(spec.rubyScale);
  spec.bookFontsSignature = bookFonts.signature();
  int marginTop, marginRight, marginBottom, marginLeft;
  renderer.getOrientedViewableTRBL(&marginTop, &marginRight, &marginBottom, &marginLeft);
  spec.rightMarginPx = static_cast<uint16_t>(std::max(0, marginRight + SETTINGS.screenMargin));
  return spec;
}

// Publisher fonts follow the reader font, its size and the setting, so they are synced wherever
// those change: after every font reload, before the next layout reads bookFonts.signature().
void EpubReaderActivity::syncBookFonts() {
  // Only with the book's own CSS: their rules are part of it.
  if (epub && SETTINGS.publisherFonts && SETTINGS.embeddedStyle) {
    bookFonts.load(*epub, renderer, SETTINGS.fontPointSize, effectiveReaderFontId());
  } else {
    bookFonts.unload(renderer);
  }
}

int EpubReaderActivity::effectiveReaderFontId() const {
  // The substitution itself lives on SdCardFontSystem so the settings preview reaches the same
  // answer -- it used to ask getReaderFontId() directly and drew a Japanese book in the built-in
  // face at a size the built-in does not have, disagreeing with the page on both counts.
  return sdFontSystem.effectiveReaderFontId(fontScript());
}

void EpubReaderActivity::setLiveSelectionThunk(void* ctx, const uint32_t start, const uint32_t end) {
  auto* reader = static_cast<EpubReaderActivity*>(ctx);
  reader->liveSelectionStart = start;
  reader->liveSelectionEnd = end;
}

int EpubReaderActivity::pageSnapshotIndex() const {
  if (verticalSection) return verticalSection->currentPage;
  return section ? section->currentPage : -1;
}

uint32_t EpubReaderActivity::pageSnapshotSignature() const {
  return readerRenderSpecSignature(readerSpec(buildViewportWidth, buildViewportHeight)) ^ (useFurigana() ? 1u : 0u);
}

void EpubReaderActivity::savePageSnapshot() {
  if (pageSnapshotIndex() < 0 || liveSelectionStart != UINT32_MAX || !renderer.getFrameBuffer()) return;
  const size_t bytes = renderer.getBufferSize();
  if (!pageSnapshot_) {
    pageSnapshot_ = HalMemory::allocatePsram(bytes);  // null without PSRAM: no snapshot
    if (!pageSnapshot_) return;
  }
  memcpy(pageSnapshot_.get(), renderer.getFrameBuffer(), bytes);
  pageSnapshotSpine_ = currentSpineIndex;
  pageSnapshotPage_ = pageSnapshotIndex();
  pageSnapshotSignature_ = pageSnapshotSignature();
}

bool EpubReaderActivity::restorePageSnapshot() {
  if (!pageSnapshotArmed_ || !pageSnapshot_ || pageSnapshotIndex() < 0 || liveSelectionStart != UINT32_MAX ||
      !renderer.getFrameBuffer() || pageSnapshotSpine_ != currentSpineIndex ||
      pageSnapshotPage_ != pageSnapshotIndex() || pageSnapshotSignature_ != pageSnapshotSignature()) {
    return false;
  }
  memcpy(renderer.getFrameBuffer(), pageSnapshot_.get(), renderer.getBufferSize());
  return true;
}

bool EpubReaderActivity::repaintPageForPanelThunk(void* ctx) {
  return static_cast<EpubReaderActivity*>(ctx)->repaintPageForPanel();
}

bool EpubReaderActivity::repaintPageForPanel() {
  bool drew = false;
  if (!verticalSection && lookupPageHeld_) {
    renderVerticalPageBody(lookupPage_);
    drew = true;
  } else if (verticalSection) {
    if (restorePageSnapshot()) {
      drew = true;
    } else if (const VerticalPage* page = verticalSection->getPage()) {
      renderVerticalPageBody(*page);
      drew = true;
    }
  } else if (section) {
    if (restorePageSnapshot()) {
      drew = true;
    } else if (const auto page = section->loadPage(section->currentPage)) {
      page->render(renderer, effectiveReaderFontId(), currentPageLinkMarginLeft, currentPageLinkMarginTop,
                   !useFurigana());
      drew = true;
    }
  }
  if (!drew) {
    // The page could not be re-faulted (low heap / read error). Report the failure so the panel
    // retries rather than keeping a cursor on a blank screen.
    LOG_ERR("ERS", "Word lookup: no page to repaint under the word cursor");
    return false;
  }
  renderStatusBar();
  return true;
}

void EpubReaderActivity::stepDictionaryIndexing() {
  constexpr unsigned long INDEX_REST_MS = 1500;  // after the page is up: past a run of turns
  constexpr uint32_t INDEX_SLICE_MS = 20;
  constexpr uint32_t INDEX_MIN_ALLOC = 40 * 1024;    // to start: the build holds ~5 KB for over a minute
  constexpr uint32_t INDEX_SLICE_ALLOC = 20 * 1024;  // to keep going: page and section work come first
  // Japanese, and Chinese with its converted dictionary, look up through the scan panel instead.
  if (!epub || hideGenericLookup() || prescan_ || ESP.getMaxAllocHeap() < INDEX_SLICE_ALLOC ||
      verticalBuildInProgress_.load(std::memory_order_relaxed) || (section && section->isBuilding()) ||
      overlay != Overlay::None || lastRenderCompleteMs == 0 || millis() - lastRenderCompleteMs < INDEX_REST_MS ||
      mappedInput.anyButtonDownRaw() || RenderLock::peek()) {
    return;
  }
  if (!dictIndexListed_) {
    dictIndexListed_ = true;
    lookupDictionaryFolders(dictIndexFolders_);
  }
  if (!dictIndexer_) {
    if (dictIndexNext_ >= dictIndexFolders_.size() || ESP.getMaxAllocHeap() < INDEX_MIN_ALLOC) return;
    auto builder = makeUniqueNoThrow<Dictionary::IndexBuilder>();
    if (!builder) return;
    const std::string& folder = dictIndexFolders_[dictIndexNext_++];
    if (!builder->start(folder.c_str())) return;  // already indexed, or could not start: next tick tries the next
    LOG_INF("ERS", "Indexing dictionary %s in the background", folder.c_str());
    dictIndexer_ = std::move(builder);
  }
  if (dictIndexer_->step(INDEX_SLICE_MS) != Dictionary::IndexStep::Running) dictIndexer_.reset();
}

void EpubReaderActivity::stepSpxBuild() {
  constexpr unsigned long SPX_REST_MS = 1500;  // after the page is up: past a run of turns
  constexpr uint32_t SPX_SLICE_MS = 20;
  constexpr uint32_t SPX_MIN_ALLOC = 20 * 1024;
  if (spxChecked_ && !spxBuilder_) return;
  if (!epub || !(isJapaneseBook() || isChineseBook()) || !DictIndex::isAvailable() || prescan_ ||
      verticalBuildInProgress_.load(std::memory_order_relaxed) || (section && section->isBuilding()) ||
      overlay != Overlay::None || lastRenderCompleteMs == 0 || millis() - lastRenderCompleteMs < SPX_REST_MS ||
      mappedInput.anyButtonDownRaw() || RenderLock::peek() || ESP.getMaxAllocHeap() < SPX_MIN_ALLOC) {
    return;
  }
  if (!spxBuilder_) {
    spxChecked_ = true;
    auto builder = makeUniqueNoThrow<DictIndex::SpxBuilder>();
    if (!builder || !builder->startNext()) return;
    spxBuilder_ = std::move(builder);
  }
  const auto result = spxBuilder_->step(SPX_SLICE_MS);
  if (result == DictIndex::SpxBuilder::Step::Running) return;
  // Done or failed: go on with the next dictionary that needs one. A failure is not recorded, so
  // the next time the book opens tries again.
  if (!spxBuilder_->startNext()) spxBuilder_.reset();
}

void EpubReaderActivity::stepLookupPrescan() {
  const ResidentFiles::NoLoads noLoads;            // a slice must not stall on a whole-file read
  constexpr unsigned long PRESCAN_REST_MS = 1500;  // after the page is up: past a run of turns
  constexpr uint32_t PRESCAN_SLICE_MS = 25;
  constexpr uint32_t PRESCAN_MIN_ALLOC = 40 * 1024;
  const int page = shownPage(-1);
  if (prescan_ && (prescanSpine_ != currentSpineIndex || prescanPage_ != page)) {
    prescan_.reset();  // the reader moved on
    DictIndex::releaseCaches();
  }
  // Only where it is cheap to hold: the scan and the dictionary caches need internal heap the
  // X3/X4 cannot spare in the background, and a lookup there still scans on open.
  // Without a current .spx a page's scan takes tens of seconds: check for it first.
  if (page < 0 || !epub || !spxChecked_ || spxBuilder_ || HalMemory::getPsramHeap().totalBytes == 0 ||
      !DictIndex::isAvailable() || !(isJapaneseBook() || isChineseBook()) ||
      verticalBuildInProgress_.load(std::memory_order_relaxed) || (section && section->isBuilding()) ||
      overlay != Overlay::None || lastRenderCompleteMs == 0 || millis() - lastRenderCompleteMs < PRESCAN_REST_MS ||
      mappedInput.anyButtonDownRaw()) {
    return;
  }
  const std::string cachePath = epub->getCachePath() + "/wlscan.bin";
  if (!prescan_) {
    if (prescanSpine_ == currentSpineIndex && prescanPage_ == page) return;  // done (or tried) here
    if (ESP.getMaxAllocHeap() < PRESCAN_MIN_ALLOC) return;
    RenderLock lock{RenderLock::Try{}};
    if (!lock.held()) return;
    auto scan = makeUniqueNoThrow<WordSelectionScan>();
    if (!scan) return;
    // Built exactly as the panel builds its scan, or the cache would not match it.
    std::string tail;
    uint32_t tailParagraph = 0;
    if (verticalSection) {
      const VerticalPage* vpage = verticalSection->getPage();
      if (!vpage || vpage->isImagePage()) return;
      tailParagraph = verticalLookupTail(tail, nullptr);
      vpage = verticalSection->getPage();  // the tail's getPage() may have re-faulted the slot
      if (!vpage) return;
      scan->initFromVerticalPage(*vpage, verticalCellPx(renderer, effectiveReaderFontId()));
    } else {
      const auto hpage = section->loadPage(page);
      if (!hpage) return;
      std::string miningTail;
      horizontalLookupTail(page, tail, miningTail);
      // The panel adds line geometry; the cache keys on the text alone, so it matches without it.
      scan->initFromPage(*hpage, nullptr);
    }
    if (!tail.empty()) scan->appendLookupContext(tail, tailParagraph);
    prescanSpine_ = currentSpineIndex;
    prescanPage_ = page;
    scan->setBookGlossary(epub->getCachePath());
    if (scan->tryLoadCache(cachePath, static_cast<uint16_t>(currentSpineIndex), static_cast<uint16_t>(page))) return;
    prescan_ = std::move(scan);
    prescanStartMs_ = millis();
    return;
  }
  if (!prescan_->step(PRESCAN_SLICE_MS)) return;
  // A truncated scan is refused by saveCache() itself; the panel then scans on open as before.
  prescan_->saveCache(cachePath, static_cast<uint16_t>(currentSpineIndex), static_cast<uint16_t>(page),
                      WordSelectionScan::kNoRestoredCursor);
  LOG_DBG("ERS", "Lookup prescan of spine=%d page=%d done in %lu ms", currentSpineIndex, page,
          millis() - prescanStartMs_);
  prescan_.reset();
  DictIndex::releaseCaches();
}

void EpubReaderActivity::horizontalLookupTail(const int pageIndex, std::string& lookupTail, std::string& miningTail) {
  // Start of the next page, so a word split across the boundary can still be looked up (#201).
  lookupTail.reserve(WordSelectionScan::kLookupContextChars * 4);  // see verticalLookupTail()
  miningTail.reserve(kMiningTailChars * 3);
  if (auto nextPage = section ? section->loadPageAt(pageIndex + 1) : nullptr) {
    // Flattened the way initFromPage() flattens the current page -- a separating space only
    // between two ASCII words, CJK runs concatenated -- so a split Japanese word still meets
    // its continuation. PageTextExtractor spaces EVERY word, which would break that; walking
    // the first few words directly also avoids building the whole next page's text.
    auto isAsciiWord = [](unsigned char c) {
      return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
    };
    int taken = 0;
    for (const auto& el : nextPage->elements) {
      if (taken >= kMiningTailChars) break;
      if (el->getTag() != TAG_PageLine) continue;
      const auto& line = static_cast<const PageLine&>(*el);
      if (!line.getBlock()) continue;
      const TextBlock& block = *line.getBlock();
      for (uint16_t wi = 0; wi < block.wordCount() && taken < kMiningTailChars; wi++) {
        // Braces, not parens: Arduino.h defines a function-like `word(...)` macro.
        const std::string_view w{block.wordText(wi), block.wordTextLen(wi)};
        if (w.empty()) continue;
        if (!miningTail.empty() && isAsciiWord(static_cast<unsigned char>(miningTail.back())) &&
            isAsciiWord(static_cast<unsigned char>(w[0]))) {
          if (taken < WordSelectionScan::kLookupContextChars) lookupTail += ' ';
          miningTail += ' ';
          taken++;
        }
        for (size_t b = 0; b < w.size() && taken < kMiningTailChars;) {
          const size_t len = utf8CharLength(static_cast<unsigned char>(w[b]));
          if (b + len > w.size()) break;
          if (taken < WordSelectionScan::kLookupContextChars) lookupTail.append(w.data() + b, len);
          miningTail.append(w.data() + b, len);
          b += len;
          taken++;
        }
      }
    }
  }
}

uint32_t EpubReaderActivity::verticalLookupTail(std::string& lookupTail, std::string* miningTail) {
  // Worst case 4 UTF-8 bytes per context character: one reserve instead of repeated growth.
  lookupTail.reserve(WordSelectionScan::kLookupContextChars * 4);
  if (miningTail) miningTail->reserve(kMiningTailChars * 3);
  uint32_t paragraph = 0;
  const VerticalPage* nextPage = verticalSection->getPage(verticalSection->currentPage + 1);
  if (!nextPage) return paragraph;
  int taken = 0;
  for (const auto& g : nextPage->glyphs) {
    if (g.renderKind == VerticalGlyph::RotatedRun) continue;
    // Both run kinds keep their text in the page's pool and leave codepoint == 0; encoding that
    // would put a NUL byte into the tail and be read back as a real character.
    if (g.codepoint == 0) continue;
    if (taken == 0) paragraph = g.paragraphIndex;
    // One paragraph only: a word cannot span a paragraph break, and the scan would discard the rest.
    if (g.paragraphIndex != paragraph) break;
    if (taken < WordSelectionScan::kLookupContextChars) WordSelectionScan::encodeUtf8(g.codepoint, lookupTail);
    if (!miningTail && taken + 1 >= WordSelectionScan::kLookupContextChars) break;
    if (miningTail) WordSelectionScan::encodeUtf8(g.codepoint, *miningTail);
    if (++taken >= kMiningTailChars) break;
  }
  return paragraph;
}

void EpubReaderActivity::openWordLookupPanel(const bool pageOnScreen, const int lookupAtX, const int lookupAtY,
                                             const std::string& selectionText) {
  prescan_.reset();  // the panel scans (or loads the cache) itself; give it the heap
  requestVerticalBuildNotice();
  if (!epub) return;
  if (!DictIndex::isAvailable()) {
    // As for the StarDict path: without a dictionary a hold on a word starts a clipping on it.
    if (lookupAtX >= 0 && lookupAtY >= 0) {
      startClipSelection(lookupAtX, lookupAtY, lookupAtX, lookupAtY);
      return;
    }
    LOG_ERR("ERS", "Word lookup: no dictionary (%s / %s)", DictIndex::vocabIdxPath(), DictIndex::vocabDatPath());
    // Say so on the page, as the other-language lookup does when it finds no dictionary.
    showDictionaryMessage = true;
    dictionaryMessageTime = millis();
    requestUpdate();
    return;
  }
  // The scan-result cache path lets a re-open of the same page skip the dictionary scan.
  const std::string scanCachePath = epub->getCachePath() + "/wlscan.bin";
  if (verticalSection) {
    // Page geometry for the panel's word cursor, captured BEFORE the font release below:
    // verticalCellPx probes the reference glyph out of the reader font, and a released SD font
    // answers with the line height instead -- a cell that disagrees with the pixels on screen.
    WordSelectContext selectCtx;
    int viewableRight = 0;
    int viewableBottom = 0;
    renderer.getOrientedViewableTRBL(&selectCtx.marginTop, &viewableRight, &viewableBottom, &selectCtx.marginLeft);
    selectCtx.marginTop += SETTINGS.screenMargin;
    selectCtx.marginLeft += SETTINGS.screenMargin;
    selectCtx.repaintPage = &EpubReaderActivity::repaintPageForPanelThunk;
    selectCtx.repaintCtx = this;
    // Where the finger was, when a long press opened this. The panel replays it as a tap on
    // that word; -1 (the menu and key paths) leaves it to place its own cursor.
    selectCtx.lookupAtX = lookupAtX;
    selectCtx.lookupAtY = lookupAtY;
    // Only a touch selection can span several words.
    if (mappedInput.hasTouch()) selectCtx.selectionText = selectionText;
    // Only when the framebuffer really holds what the panel shows. It does not after a chapter
    // build: the early render put the page on the e-ink, then the build borrowed the buffer's
    // bytes as inflate scratch. Skipping the repaint there composites the cursor onto whatever
    // the inflate left and flushes a blank page.
    // Built under the render lock, started after it: the constructor's scan copies every glyph
    // out of *page, and the pointer is only valid while nothing else re-faults the section's
    // single page slot -- which the render task's warm tail does, for seconds at a time. This
    // exact race is what corrupted the glyph vector before the reported heap_caps_free panic
    // (see openReaderMenu()). startActivityForResult() only queues, so it must not be called
    // with the lock held (ActivityManager takes it again to perform the push).
    // Same reclaim as the horizontal branch below, for the same reason: the scan aborts on a
    // failed allocation (pushGlyphSafe -> scanTruncated) and shows whatever it had, which
    // surfaces as INCOMPLETE matches rather than none. A running vertical build is dropped below;
    // the glyph caches are the bulk of what is left and reload lazily on the next page.
    std::unique_ptr<Activity> panel;
    {
      RenderLock lock(*this);
      selectCtx.cellPx = verticalCellPx(renderer, effectiveReaderFontId());
      selectCtx.pageOnScreen = pageOnScreen && !renderer.frameBufferContentsStale();
      pageSnapshotArmed_ = true;  // the panel repaints this page, and so does its close
      releaseReloadableMemory();
      LOG_DBG("ERS", "Word lookup (vertical): maxAlloc after reclaim = %u", ESP.getMaxAllocHeap());
      // Start of the NEXT page, so a word split across the boundary can still be looked up
      // (#201). Fetched BEFORE the current page and copied into a string: getPage() hands out a
      // pointer into the section's page cache, so asking for another page can invalidate the one
      // already held.
      std::string lookupTail;
      // The same walk, carried further, finishes a sentence the page turn cut off when the word
      // is saved for sentence mining. Kept apart from lookupTail, which becomes scan glyphs.
      std::string miningTail;
      const uint32_t lookupTailParagraph = verticalLookupTail(lookupTail, &miningTail);
      const int pageIndex = verticalSection->currentPage;
      const VerticalPage* page = nullptr;
      // A chapter still building holds most of the heap, and it stays held while the panel is in
      // front because the build only advances in this activity's loop. Drop the build, keep the
      // page; render() lays the chapter out again, in the background, at this page once the panel
      // closes.
      if (verticalBuildInProgress_.load(std::memory_order_relaxed) && verticalSection->isBuilding()) {
        lookupSpan_ = sectionPageSpan();
        lookupPageHeld_ = verticalSection->abandonBuildKeepingPage(pageIndex, lookupPage_);
        if (lookupPageHeld_) {
          page = &lookupPage_;
        } else {
          lookupPage_ = VerticalPage();  // a failed read can leave a partial page behind
          LOG_ERR("ERS", "Word lookup: page %d not readable after dropping the build", pageIndex);
        }
        dropVerticalSection();
        verticalBuildInProgress_.store(false, std::memory_order_relaxed);
        verticalTickCount_ = 0;
        verticalTickBusyMs_ = 0;
        earlyDisplayedPage_.store(-1, std::memory_order_relaxed);
        midBuildTurnTarget_ = -1;
        nextPageNumber = pageIndex;
        // pageIndex is in the dropped build's pagination; the offset saved at open would undo
        // turns made during it, as tickVerticalBuild() notes.
        cachedVisibleTextOffset.reset();
        cachedChapterTotalPageCount = 0;
        releaseReloadableMemory();
        LOG_INF("ERS", "Word lookup: dropped the vertical build at page %d (maxAlloc=%u)", pageIndex,
                ESP.getMaxAllocHeap());
      } else {
        page = verticalSection->getPage();
      }
      if (page) {
        auto lookup = makeUniqueNoThrow<EpubReaderWordLookupActivity>(
            renderer, mappedInput, *page, scanCachePath, static_cast<uint16_t>(currentSpineIndex),
            static_cast<uint16_t>(pageIndex), selectCtx, lookupTail, lookupTailParagraph);
        if (!lookup) {
          LOG_ERR("ERS", "OOM: word lookup panel");
        } else {
          lookup->setMiningContext(lookupContext(std::move(miningTail), effectiveLanguage(), pageIndex));
          lookup->setPageTurnReversed(useReversedPageTurn());
          panel = std::move(lookup);
        }
      }
    }
    if (panel) {
      startActivityForResult(std::move(panel), [this](const ActivityResult& result) { onLookupPanelResult(result); });
    } else {
      if (lookupPageHeld_) {
        lookupPage_ = VerticalPage();
        lookupPageHeld_ = false;
      }
      requestUpdate();  // a dropped build restarts from render()
    }
  } else if (section) {
    // loadPage(), not loadPageAt(): with the incremental build the current page often lives only
    // in the in-progress .part file, and loadPageAt() reads the COMMITTED file -- it returned
    // nullptr and Word Lookup silently did nothing in horizontal mode while vertical (which has
    // no incremental build) worked. loadPage() serves from the active build first.
    std::unique_ptr<Page> page;
    // Read before the suspend: a failed one drops `section` (the page itself is already owned here).
    const int pageIndex = section->currentPage;
    // The same word cursor as the vertical page above, on a page set in lines.
    WordSelectContext selectCtx;
    selectCtx.lines = true;
    selectCtx.marginLeft = currentPageLinkMarginLeft;
    selectCtx.marginTop = currentPageLinkMarginTop;
    selectCtx.repaintPage = &EpubReaderActivity::repaintPageForPanelThunk;
    selectCtx.repaintCtx = this;
    selectCtx.lookupAtX = lookupAtX;
    selectCtx.lookupAtY = lookupAtY;
    // Only a touch selection can span several words.
    if (mappedInput.hasTouch()) selectCtx.selectionText = selectionText;
    WordSelectionScan::LineGeometry geometry;
    {
      RenderLock lock(*this);
      const int fontId = effectiveReaderFontId();
      selectCtx.cellPx = renderer.getLineHeight(fontId);
      selectCtx.pageOnScreen = pageOnScreen && !renderer.frameBufferContentsStale();
      pageSnapshotArmed_ = true;  // the panel repaints this page, and so does its close
      page = section->loadPage(pageIndex);
      // Before the font release below, like the vertical cell: the page was just drawn, so every
      // advance is still in RAM.
      if (page) WordSelectionScan::measurePage(*page, renderer, fontId, !useFurigana(), geometry);
      if (page && section->isBuilding()) suspendSectionBuild();
      if (page) {
        releaseReloadableMemory();
      }
    }
    if (page) {
      // Hand the dictionary a heap it can work in. An incremental build keeps its parser,
      // BuildContext and page LUT resident for as long as the chapter is open -- the one-shot
      // build this replaced freed all of it when it finished -- and the panel arrived with a
      // ~6KB largest block, at which DictIndex refuses EVERY entry it finds ("Skipping entry
      // (43 bytes, maxAlloc=6132)"). Matches were found and could not be loaded, which the UI
      // reported as "no match found". Vertical mode has no incremental build, hence no symptom.
      //
      // Suspend rather than abandon: suspendBuild() persists what was laid out as a partial
      // section file, so the pages already built stay readable and the rebuild resumes from
      // that watermark instead of starting over. The page above is already loaded, so nothing
      // here needs the build to still be live.
      LOG_DBG("ERS", "Word lookup: maxAlloc after reclaim = %u", ESP.getMaxAllocHeap());

      std::string lookupTail;
      std::string miningTail;
      horizontalLookupTail(pageIndex, lookupTail, miningTail);

      auto lookup = makeUniqueNoThrow<EpubReaderWordLookupActivity>(
          renderer, mappedInput, *page, scanCachePath, static_cast<uint16_t>(currentSpineIndex),
          static_cast<uint16_t>(pageIndex), lookupTail, geometry.valid() ? selectCtx : WordSelectContext{}, &geometry);
      if (!lookup) {
        LOG_ERR("ERS", "OOM: word lookup panel");
        requestUpdate();  // the build was suspended for the panel; the next render resumes it
        return;
      }
      lookup->setMiningContext(lookupContext(std::move(miningTail), effectiveLanguage(), pageIndex));
      lookup->setPageTurnReversed(useReversedPageTurn());
      startActivityForResult(std::move(lookup), [this](const ActivityResult& result) { onLookupPanelResult(result); });
    }
  }
}

void EpubReaderActivity::refreshSectionFootnotesIfBuilt() {
  // Nothing to re-read while the build is still running (the table is written last), and a
  // vertical section never has one. An empty list on a finished section is also the normal
  // "chapter has no notes" case -- the retry costs one small read on menu/panel open.
  if (!section || section->isBuilding() || !sectionFootnotes.empty()) return;
  section->loadSectionFootnotes(sectionFootnotes);
}

void EpubReaderActivity::openPanelAfterRender(const PanelAfterRender panel) {
  panelPageReady.store(false, std::memory_order_relaxed);
  panelAfterRender.store(panel, std::memory_order_relaxed);
  requestUpdate();
}

void EpubReaderActivity::openTranslationPanel() {
  if (!pendingTranslationText.empty()) {
    std::string text = std::move(pendingTranslationText);
    pendingTranslationText.clear();
    openTranslationFor(std::move(text), StrId::STR_TRANSLATE);
    return;
  }
  std::string pageText = currentPageText();
  if (!pageText.empty()) openTranslationFor(std::move(pageText), StrId::STR_TRANSLATE_PAGE);
}

std::string EpubReaderActivity::currentPageText() {
  if (verticalSection) {
    RenderLock lock(*this);  // shared page slot -- see openReaderMenu()
    const VerticalPage* page = verticalSection->getPage();
    return page ? PageTextExtractor::fromVerticalPage(*page) : std::string();
  }
  return section ? section->getTextFromSectionFile() : std::string();
}

void EpubReaderActivity::openTranslationFor(std::string text, const StrId title) {
  // The extracted text is all Translation needs -- the Section/VerticalSection object
  // itself (current page's resident glyphs, page index) is dead weight for the duration of
  // the activity, and Translation's TLS handshake needs every contiguous byte it can get
  // (see MIN_HEAP_FOR_TLS in EpubReaderTranslationActivity.cpp). Sync nextPageNumber first
  // so the normal reload-from-cache path in render() resumes on the same page when we
  // return -- same pattern as the page-turn/spine-change call sites in this file.
  nextPageNumber = shownPage(nextPageNumber);
  {
    RenderLock lock(*this);  // the render task may still be in its warm tail
    section.reset();
    dropVerticalSection();
    releaseReloadableMemory();
  }
  auto translation =
      std::make_unique<EpubReaderTranslationActivity>(renderer, mappedInput, std::move(text), "", false, title);
  translation->setPageTurnReversed(useReversedPageTurn());
  startActivityForResult(std::move(translation), [this](const ActivityResult&) { requestUpdate(); });
}

// The long-press shortcut's entry point. This reader shows footnotes as the panel the menu opens,
// over the page that is already on screen, so there is no menu to return to on cancel.
void EpubReaderActivity::openFootnoteSelect(const bool /*reopenMenuOnCancel*/) { openFootnotesPanel(); }

void EpubReaderActivity::openFootnotesPanel() {
  refreshSectionFootnotesIfBuilt();
  // Prefer the chapter-wide list (section file v32+); fall back to the current page's own
  // footnotes for sections built by older firmware. The panel opens at the footnote nearest
  // the current page: the first one ON the page, else the most recently passed one.
  footnotePanelEntries.clear();
  int startIndex = 0;
  if (!sectionFootnotes.empty()) {
    const int curPage = section ? section->currentPage : 0;
    int lastBefore = -1;
    int onPage = -1;
    footnotePanelEntries.reserve(sectionFootnotes.size());
    for (size_t i = 0; i < sectionFootnotes.size(); i++) {
      const auto& [pageIdx, fn] = sectionFootnotes[i];
      if (onPage < 0 && pageIdx == curPage) onPage = static_cast<int>(i);
      if (pageIdx < curPage) lastBefore = static_cast<int>(i);
      footnotePanelEntries.push_back(fn);
    }
    startIndex = onPage >= 0 ? onPage : (lastBefore >= 0 ? lastBefore : 0);
  } else if (!currentPageFootnotes.empty()) {
    footnotePanelEntries = currentPageFootnotes;
  }
  if (footnotePanelEntries.empty()) return;

  auto footnotes = std::make_unique<EpubReaderFootnotesActivity>(renderer, mappedInput, footnotePanelEntries,
                                                                 epub.get(), currentSpineIndex, startIndex);
  footnotes->setPageTurnReversed(useReversedPageTurn());
  startActivityForResult(std::move(footnotes), [this](const ActivityResult& result) {
    if (!result.isCancelled) {
      const auto& footnoteResult = std::get<FootnoteResult>(result.data);
      navigateToHref(footnoteResult.href, true);
    }
    requestUpdate();
  });
}

// ---------------------------------------------------------------------------
// Toolbar reader menu
// ---------------------------------------------------------------------------

namespace {
// The Text panel's pictures stand for these values; buttons step through every value.
constexpr uint8_t kSpacingPicks[] = {CrossPointSettings::LINE_SPACING_100, CrossPointSettings::LINE_SPACING_120,
                                     CrossPointSettings::LINE_SPACING_145, CrossPointSettings::LINE_SPACING_175};
constexpr uint8_t kMarginPicks[] = {CrossPointSettings::SCREEN_MARGIN_MIN, 15, 30};
static_assert(kMarginPicks[2] <= CrossPointSettings::SCREEN_MARGIN_MAX, "margin pictures in range");
static_assert(std::size(kSpacingPicks) < ReaderToolbarUi::kOptionStride &&
                  CrossPointSettings::ORIENTATION_COUNT < ReaderToolbarUi::kOptionStride,
              "options fit the event packing");
// Justify, left, centre, right: the PARAGRAPH_ALIGNMENT values the pictures draw. Book's
// own style stays in the full text settings.
constexpr int kAlignPicks = 4;

// The picture closest to `value`, so a value set between two pictures still lights one.
template <size_t N>
int nearestPick(const uint8_t (&picks)[N], const int value) {
  int best = 0;
  for (size_t i = 1; i < N; ++i) {
    if (std::abs(picks[i] - value) < std::abs(picks[best] - value)) best = static_cast<int>(i);
  }
  return best;
}
}  // namespace

bool EpubReaderActivity::usesToolbarMenu() const {
  // Both board classes drive the same chrome: touch through the FreeInkUI tap
  // targets, buttons through the focused-tool pill and the panel cursor.
  return SETTINGS.readerMenuStyle == CrossPointSettings::READER_MENU_TOOLBAR;
}

// The TOC entry the reader is in: the chapter file's first entry, advanced past each later entry of the
// same file whose anchor lies on or before the current page (sections within one file).
int EpubReaderActivity::currentTocIndex() const {
  if (!epub) return -1;
  const int first = epub->getTocIndexForSpineIndex(currentSpineIndex);
  if (first < 0 || (!section && !verticalSection)) return first;
  const int currentPage = shownPage(0);
  // Bounds the TOC reads for a book with one huge file of many sections.
  static constexpr int MAX_SECTIONS_SCANNED = 64;
  const int last = std::min(epub->getTocItemsCount(), first + 1 + MAX_SECTIONS_SCANNED);
  // The later entries of this file, then all their pages in one pass over the anchor table.
  std::vector<int> tocIndices;
  std::vector<std::string> anchors;
  tocIndices.reserve(8);
  anchors.reserve(8);
  for (int i = first + 1; i < last; i++) {
    auto item = epub->getTocItem(i);
    if (item.spineIndex != currentSpineIndex) break;
    if (item.anchor.empty()) continue;
    tocIndices.push_back(i);
    anchors.push_back(std::move(item.anchor));
  }
  if (anchors.empty()) return first;
  std::vector<int> pages;
  if (verticalSection) {
    verticalSection->findAnchorPages(anchors, pages);
  } else {
    section->findAnchorPages(anchors, pages);
  }
  int best = first;
  for (size_t i = 0; i < pages.size(); i++) {
    if (pages[i] < 0) continue;
    if (pages[i] > currentPage) break;
    best = tocIndices[i];
  }
  return best;
}

sentencemining::BookContext EpubReaderActivity::lookupContext(std::string nextPageText, std::string language,
                                                              const int pageIndex) {
  sentencemining::BookContext context{getBookTitle(), getBookAuthor(), std::move(nextPageText), std::move(language),
                                      bookPath};
  if (!SETTINGS.vocabularyHistoryEnabled || !epub) return context;
  // A chapter is a spine item here: the word's own TOC entry would need its offset on the page.
  const int tocIndex = epub->getTocIndexForSpineIndex(currentSpineIndex);
  if (tocIndex != -1) context.chapter = epub->getTocItem(tocIndex).title;
  context.page = static_cast<uint16_t>(pageIndex + 1);
  context.spine = static_cast<uint16_t>(currentSpineIndex);
  if (vocabularyMetadataBook != epub.get()) {
    vocabularyMetadataBook = epub.get();
    vocabularyMetadata = makeUniqueNoThrow<Epub::SyncMetadata>();
    if (vocabularyMetadata && !epub->loadSyncMetadata(*vocabularyMetadata)) vocabularyMetadata.reset();
  }
  if (vocabularyMetadata) {
    context.series = vocabularyMetadata->series;
    context.seriesIndex = vocabularyMetadata->seriesIndex;
  }
  return context;
}

std::string EpubReaderActivity::currentChapterTitle() const {
  if (!epub) return "";
  const int tocIndex = epub->getTocIndexForSpineIndex(currentSpineIndex);
  if (tocIndex != -1) {
    return epub->getTocItem(tocIndex).title;
  }
  return tr(STR_UNNAMED);
}

int EpubReaderActivity::textControls(TextControl* out) const {
  int n = 0;
  const bool cjk = isCjkBook();
  const bool vertical = cjk || showVerticalToggle();
  if (overlay == Overlay::Text) {
    out[n++] = TextControl::Size;
    out[n++] = TextControl::Font;
    if (vertical) out[n++] = TextControl::Furigana;
    if (vertical && useFurigana()) out[n++] = TextControl::FuriganaSize;
    if (!cjk) out[n++] = TextControl::FocusReading;
    out[n++] = TextControl::MoreSettings;
  } else {
    out[n++] = TextControl::LineSpacing;
    out[n++] = TextControl::Margins;
    if (!cjk) out[n++] = TextControl::Alignment;
    out[n++] = TextControl::Orientation;
    if (vertical) out[n++] = TextControl::Writing;
  }
  return n;
}

void EpubReaderActivity::changeTextControl(const TextControl control, const int option, const int step) {
  // What a live re-layout depends on: an unchanged value (a step at its limit) does no work.
  const auto layoutState = [] {
    return std::array<uint8_t, 5>{SETTINGS.fontPointSize, SETTINGS.lineSpacing, SETTINGS.screenMargin,
                                  SETTINGS.paragraphAlignment, SETTINGS.focusReadingEnabled};
  };
  const auto before = layoutState();
  const auto cycle = [](const int value, const int delta, const int count) { return (value + delta + count) % count; };
  switch (control) {
    case TextControl::Size: {
      const auto sizes = SdCardFontSystem::selectablePointSizes(&sdFontSystem.registry(), fontScript());
      if (sizes.empty()) return;
      const uint8_t cur = snapToNearestPointSize(sizes, SETTINGS.fontPointSize);
      int idx = 0;
      for (size_t i = 0; i < sizes.size(); ++i) {
        if (sizes[i] == cur) idx = static_cast<int>(i);
      }
      const int delta = option >= 0 ? (option == 0 ? -1 : 1) : step;
      const int next = std::clamp(idx + delta, 0, static_cast<int>(sizes.size()) - 1);
      if (sizes[next] == SETTINGS.fontPointSize) return;
      SETTINGS.fontPointSize = sizes[next];
      break;
    }
    case TextControl::LineSpacing:
      SETTINGS.lineSpacing = option >= 0
                                 ? kSpacingPicks[option % std::size(kSpacingPicks)]
                                 : static_cast<uint8_t>(std::clamp(SETTINGS.lineSpacing + step, 0,
                                                                   CrossPointSettings::LINE_COMPRESSION_COUNT - 1));
      break;
    case TextControl::Margins:
      SETTINGS.screenMargin =
          option >= 0
              ? kMarginPicks[option % std::size(kMarginPicks)]
              : static_cast<uint8_t>(std::clamp(SETTINGS.screenMargin + step * CrossPointSettings::SCREEN_MARGIN_STEP,
                                                static_cast<int>(CrossPointSettings::SCREEN_MARGIN_MIN),
                                                static_cast<int>(CrossPointSettings::SCREEN_MARGIN_MAX)));
      break;
    case TextControl::Alignment:
      SETTINGS.paragraphAlignment = static_cast<uint8_t>(
          option >= 0
              ? option % kAlignPicks
              : cycle(SETTINGS.paragraphAlignment < kAlignPicks ? SETTINGS.paragraphAlignment : 0, step, kAlignPicks));
      break;
    case TextControl::FocusReading:
      SETTINGS.focusReadingEnabled = SETTINGS.focusReadingEnabled ? 0 : 1;
      break;
    case TextControl::Orientation: {
      const int target = option >= 0 ? option % CrossPointSettings::ORIENTATION_COUNT
                                     : cycle(SETTINGS.orientation, step, CrossPointSettings::ORIENTATION_COUNT);
      if (target == SETTINGS.orientation) return;
      applyOrientation(static_cast<uint8_t>(target));
      discardOverlayPage();  // laid out for the old orientation
      requestUpdate();
      return;
    }
    case TextControl::Writing:
    case TextControl::Furigana: {
      // Pass the other override's CURRENT state so applyVerticalFuriganaOverride() leaves it alone:
      // it acts only on a value that differs from what is in effect.
      const int8_t verticalNow = useVerticalText() ? 1 : 0;
      const int8_t furiganaNow = useFurigana() ? 1 : 0;
      int8_t vertical = verticalNow;
      int8_t furigana = furiganaNow;
      if (control == TextControl::Writing) {
        vertical = static_cast<int8_t>(option >= 0 ? (option == 1 ? 1 : 0) : 1 - verticalNow);
      } else {
        furigana = static_cast<int8_t>(1 - furiganaNow);
      }
      if (vertical == verticalNow && furigana == furiganaNow) return;
      applyVerticalFuriganaOverride(vertical, furigana);
      // Vertical drops the section; furigana is a section-cache layout parameter. Either way the
      // stored page snapshot no longer matches what will be drawn.
      discardOverlayPage();
      requestUpdate();
      return;
    }
    case TextControl::Font:
      showFontPopup();
      return;
    case TextControl::FuriganaSize:
      showFuriganaSizePopup();
      return;
    case TextControl::MoreSettings:
      openTextSettingsFromPanel();
      return;
  }
  if (layoutState() != before) applyTextSettingLive();
}

// Live apply: persist, re-paginate, and let renderBook() redraw the page with
// the open panel back on top -- the book itself is the preview.
void EpubReaderActivity::applyTextSettingLive() {
  applyReaderTextSettings(/*persist=*/false);
  textSettingsDirty = true;
  relayoutsRequested_.fetch_add(1);
  discardOverlayPage();  // the stored page is laid out with the old settings
  requestUpdate();
}

// Furigana Size for this book, with a line on what a larger size costs. Like the Furigana toggle,
// it becomes the book's own choice.
void EpubReaderActivity::showFuriganaSizePopup() {
  char labels[ruby::SIZE_COUNT][8];
  const char* options[ruby::SIZE_COUNT];
  for (int i = 0; i < ruby::SIZE_COUNT; ++i) {
    snprintf(labels[i], sizeof(labels[i]), tr(STR_PERCENT_VALUE_FORMAT),
             static_cast<unsigned>((ruby::SIZE_SCALES[i] * 100 + 128) / 256));
    options[i] = labels[i];
  }
  overlayPopup.showMessage(isChineseBook() ? tr(STR_PINYIN_SIZE) : tr(STR_FURIGANA_SIZE),
                           isChineseBook() ? tr(STR_PINYIN_SIZE_HELP) : tr(STR_FURIGANA_SIZE_HELP), options,
                           ruby::SIZE_COUNT, furiganaSize(), [this](const int idx) {
                             if (idx < 0 || idx >= ruby::SIZE_COUNT || idx == furiganaSize()) return;
                             {
                               RenderLock lock(*this);  // the render task reads the override
                               furiganaSizeOverride = static_cast<int8_t>(idx);
                             }
                             // A section-cache layout parameter, like the Furigana toggle.
                             discardOverlayPage();
                             requestUpdate();
                           });
  paintOverlayPopup();
}

// The point sizes this book can render at, as a picker (Select on the Size row).
void EpubReaderActivity::showSizePopup() {
  const auto sizes = SdCardFontSystem::selectablePointSizes(&sdFontSystem.registry(), fontScript());
  if (sizes.empty()) return;
  std::vector<std::string> labels;
  labels.reserve(sizes.size());
  for (const uint8_t size : sizes) labels.push_back(std::to_string(size) + " pt");
  const uint8_t cur = snapToNearestPointSize(sizes, SETTINGS.fontPointSize);
  int curIdx = 0;
  for (size_t i = 0; i < sizes.size(); ++i) {
    if (sizes[i] == cur) curIdx = static_cast<int>(i);
  }
  overlayPopup.show(StrId::STR_FONT_SIZE, labels, curIdx, [this, sizes](int idx) {
    if (idx < 0 || idx >= static_cast<int>(sizes.size())) return;
    applyPageDraft();  // first, or closing the toolbar would put the drafted size back
    SETTINGS.fontPointSize = sizes[idx];
    applyTextSettingLive();
  });
  paintOverlayPopup();
}

void EpubReaderActivity::stepPageDraft(const TextControl control, const int step) {
  if (!pageDraft_.active) {
    pageDraft_ = {true,
                  SETTINGS.fontPointSize,
                  SETTINGS.lineSpacing,
                  SETTINGS.screenMargin,
                  SETTINGS.paragraphAlignment,
                  SETTINGS.orientation,
                  static_cast<int8_t>(useVerticalText() ? 1 : 0)};
  }
  const auto cycle = [](const int value, const int delta, const int count) { return (value + delta + count) % count; };
  PageDraft& d = pageDraft_;
  switch (control) {
    case TextControl::Size: {
      const auto sizes = SdCardFontSystem::selectablePointSizes(&sdFontSystem.registry(), fontScript());
      if (sizes.empty()) break;
      const uint8_t cur = snapToNearestPointSize(sizes, d.fontPointSize);
      int idx = 0;
      for (size_t i = 0; i < sizes.size(); ++i) {
        if (sizes[i] == cur) idx = static_cast<int>(i);
      }
      d.fontPointSize = sizes[std::clamp(idx + step, 0, static_cast<int>(sizes.size()) - 1)];
      break;
    }
    // Picture to picture, so each press moves the frame (More text settings has the values between).
    case TextControl::LineSpacing:
      d.lineSpacing = kSpacingPicks[std::clamp(nearestPick(kSpacingPicks, d.lineSpacing) + step, 0,
                                               static_cast<int>(std::size(kSpacingPicks)) - 1)];
      break;
    case TextControl::Margins:
      d.screenMargin = kMarginPicks[std::clamp(nearestPick(kMarginPicks, d.screenMargin) + step, 0,
                                               static_cast<int>(std::size(kMarginPicks)) - 1)];
      break;
    case TextControl::Alignment:
      d.paragraphAlignment =
          static_cast<uint8_t>(cycle(d.paragraphAlignment < kAlignPicks ? d.paragraphAlignment : 0, step, kAlignPicks));
      break;
    case TextControl::Orientation:
      d.orientation = static_cast<uint8_t>(cycle(d.orientation, step, CrossPointSettings::ORIENTATION_COUNT));
      break;
    case TextControl::Writing:
      d.vertical = static_cast<int8_t>(1 - d.vertical);
      break;
    default:
      break;
  }
}

// One re-layout for every Page change the buttons drafted.
void EpubReaderActivity::applyPageDraft() {
  if (!pageDraft_.active) return;
  const PageDraft d = pageDraft_;
  pageDraft_.active = false;
  if (d.fontPointSize != SETTINGS.fontPointSize || d.lineSpacing != SETTINGS.lineSpacing ||
      d.screenMargin != SETTINGS.screenMargin || d.paragraphAlignment != SETTINGS.paragraphAlignment) {
    SETTINGS.fontPointSize = d.fontPointSize;
    SETTINGS.lineSpacing = d.lineSpacing;
    SETTINGS.screenMargin = d.screenMargin;
    SETTINGS.paragraphAlignment = d.paragraphAlignment;
    applyTextSettingLive();
  }
  if (d.orientation != SETTINGS.orientation) {
    applyOrientation(d.orientation);
    discardOverlayPage();
    requestUpdate();
  }
  if (d.vertical != (useVerticalText() ? 1 : 0)) {
    applyVerticalFuriganaOverride(d.vertical, -1);
    discardOverlayPage();
    requestUpdate();
  }
}

// The installed font families, as a picker (Select on the Font row). Keep the rows and order in
// step with TextSettingsActivity::rebuildFamilyList(), without Manage Fonts.
void EpubReaderActivity::showFontPopup() {
  struct Family {
    std::string label;
    std::string name;  // empty: the built-in Noto Serif
  };
  const auto& registry = sdFontSystem.registry();
  const auto& families = registry.getFamilies();
  std::vector<Family> fonts;  // a handful of families, freed when the popup is set up
  fonts.reserve(families.size() + 1);
  fonts.push_back({tr(STR_NOTO_SERIF), ""});
  for (const auto& f : families) {
    if (SdCardFontSystem::isHiddenCjkExtension(f.name, &registry)) continue;
    if (SdCardFontSystem::isCoverageVariant(f.name, &registry)) continue;
    fonts.push_back({SdCardFontSystem::pickerLabel(f.name, &registry), f.name});
  }
  std::sort(fonts.begin(), fonts.end(),
            [](const Family& a, const Family& b) { return strcasecmp(a.label.c_str(), b.label.c_str()) < 0; });
  std::vector<std::string> labels;
  std::vector<std::string> names;
  labels.reserve(fonts.size());
  names.reserve(fonts.size());
  int curIdx = 0;
  for (auto& f : fonts) {
    if (f.name == SETTINGS.sdFontFamilyName) curIdx = static_cast<int>(names.size());
    labels.push_back(std::move(f.label));
    names.push_back(std::move(f.name));
  }
  overlayPopup.show(StrId::STR_FONT, std::move(labels), curIdx, [this, names = std::move(names)](int idx) {
    if (idx < 0 || idx >= static_cast<int>(names.size())) return;
    if (names[idx] == SETTINGS.sdFontFamilyName) return;
    if (names[idx].empty()) {
      SETTINGS.fontFamily = CrossPointSettings::NOTOSERIF;
      SETTINGS.sdFontFamilyName[0] = '\0';
    } else {
      strncpy(SETTINGS.sdFontFamilyName, names[idx].c_str(), sizeof(SETTINGS.sdFontFamilyName) - 1);
      SETTINGS.sdFontFamilyName[sizeof(SETTINGS.sdFontFamilyName) - 1] = '\0';
    }
    applyTextSettingLive();  // loads the family; a failed load falls back to the built-in font
  });
  paintOverlayPopup();
}

// The full text settings (font picker with live preview, spacing, hyphenation, ...): the same
// screen Settings uses. Back returns to the Text panel.
void EpubReaderActivity::openTextSettingsFromPanel() {
  applyPageDraft();  // first, or it would overwrite what the screen changes
  overlay = Overlay::None;
  overlayPopup.dismiss();
  discardOverlayPage();
  {
    RenderLock lock;  // the picker paints the framebuffer next
    settleOverlayRefresh();
  }
  dropSectionsKeepingPosition();  // room for the picker; reloaded on return
  rememberTextProfile();
  auto textSettings = std::make_unique<TextSettingsActivity>(renderer, mappedInput, &sdFontSystem.registry(),
                                                             bookTextProfile_, bookScript(), useVerticalText(),
                                                             /*editStoredProfile=*/false, epub->pageProgressionRtl());
  textSettings->setHyphenationPack(hyphpacks::packFor(epub->getLanguage()), epub->getPath());
  startActivityForResult(std::move(textSettings), [this](const ActivityResult&) {
    followTextProfileChanges();
    applyReaderTextSettings();
    overlay = Overlay::Text;  // back to the Text panel
    panelIndex = 0;
    if (toolbarUi) toolbarUi->begin();  // the picker drew its own FUI screen
    requestUpdate();                    // re-render page + Text panel
  });
}

void EpubReaderActivity::discardOverlayPage() {
  if (!overlayPageStored) return;
  renderer.discardStoredBwBuffer();
  overlayPageStored = false;
}

// Push freshly painted overlay chrome. Where the panel supports it the refresh
// is fired deferred: the loop keeps polling input while the waveform runs, so
// the chrome answers taps and buttons the moment it is visible instead of only
// after a blocking displayBuffer() returns. Caller must hold the RenderLock.
void EpubReaderActivity::pushOverlayRefresh() {
  if (renderer.supportsAsyncRefresh()) {
    renderer.displayBufferAsync(HalDisplay::FAST_REFRESH);
    overlayRefreshPending = true;
  } else {
    renderer.displayBuffer(HalDisplay::FAST_REFRESH);
  }
}

// Wait out a pending deferred overlay refresh and reseed the panel's
// differential baseline from the framebuffer: the shadow-free async path skips
// the post-refresh resync, so without this the next FAST diff would run
// against the frame from before the chrome and leave stale pixels on the
// glass. Caller must hold the RenderLock.
void EpubReaderActivity::settleOverlayRefresh() {
  if (!overlayRefreshPending) return;
  overlayRefreshPending = false;
  renderer.cleanupGrayscaleWithFrameBuffer();  // waits, then reseeds the baseline
}

void EpubReaderActivity::openOverlay(Overlay target) {
  mappedInput.resetHomeButtonInput();
  requestVerticalBuildNotice();
  // The render task draws chrome only once overlayReady_ is true (overlayDrawn() reads it first, with
  // acquire). It goes false before anything else changes, and the fence keeps the plain writes to
  // overlay and toolbarUi below from moving ahead of it; the release store at the end publishes them.
  overlayReady_.store(false, std::memory_order_release);
  std::atomic_thread_fence(std::memory_order_seq_cst);
  // Reopened before the loop applied an owed close: cancel the close. If its render already ran, the
  // page on screen is bare and this is a first open.
  bool pageBare = false;
  if (overlayClosePending_) {
    pageBare = takeOwedOverlayOp() != OwedOverlayOp::Close;
    overlayClosePending_ = false;
  }
  // While chrome is drawn the render task may be painting it: change it under the lock, held for the
  // setup only. A first open takes the lock only if it is free, and otherwise relies on overlayReady_.
  std::optional<RenderLock> setupLock;
  if (overlay != Overlay::None && !pageBare) {
    setupLock.emplace();
  } else {
    setupLock.emplace(RenderLock::Try{});
  }
  // Same as openReaderMenu(): allocate first, and leave the overlay closed if the
  // heap cannot spare it. std::make_unique would abort() here instead -- with
  // -fno-exceptions a failed bare `new` never returns null.
  if (!toolbarUi) {
    toolbarUi = makeUniqueNoThrow<ReaderToolbarUi>(renderer);
    if (!toolbarUi) {
      LOG_ERR("ERS", "OOM: reader toolbar, staying on the page");
      overlayReady_.store(true, std::memory_order_release);
      return;
    }
  }
  const Overlay previous = pageBare ? Overlay::None : overlay;
  overlay = target;
  if (previous == Overlay::None) {
    toolbarUi->begin();
    pageDraft_.active = false;
    translateAvailable_ = gemini::hasKey();
  }
  // Buttons show a cursor from the start; touch boards only once a button moves it.
  panelCursorShown = !mappedInput.hasTouch();
  panelToolRowFocused = false;
  switch (target) {
    case Overlay::Toolbar:
      focusedTool = 0;
      toolbarControl = ReaderToolbarUi::kFocusFirstTool;
      break;
    case Overlay::Contents:
      panelIndex = std::max(0, currentTocIndex());
      // Fresh viewport opening on the current chapter, cursor shown or not.
      toolbarUi->nav().reset(panelIndex);
      toolbarUi->nav().top = panelIndex;
      break;
    case Overlay::Text:
    case Overlay::Page:
      panelIndex = 0;
      toolbarUi->nav().reset();
      break;
    case Overlay::More:
      panelIndex = 0;
      buildMoreActions();
      toolbarUi->nav().reset();
      break;
    default:
      break;
  }
  panelHoldJumped = false;
  overlayReady_.store(true, std::memory_order_release);
  setupLock.reset();

  // The page is already on screen and still in the framebuffer, so paint the
  // chrome straight onto it and push one refresh. requestUpdate() would
  // re-render the whole page first: slow, and visibly wrong, since that repaint
  // lands before the overlay does.
  //
  // Refresh mode: FAST for every overlay paint, first open included. The AA
  // pass only grays glyph edges, and residue a FAST differential leaves under
  // the sheet has not shown in practice; it also self-heals on the
  // Xteink-class panels, whose close path re-renders the page. If text or
  // images ever visibly ghost through the chrome, restore a HALF cleanup on
  // the first open (see #2190 for the mechanism).
  // Serialize against the render task: renderBook may be mid-page (status bar
  // included) in the shared framebuffer, and painting the chrome from the loop
  // task at the same time interleaves the two frames. Never wait for it: the
  // render task holds the lock through a whole refresh. It paints the chrome the
  // same way once it is free (render()).
  if (!(section || verticalSection) || pageBufferStale) {
    requestUpdate();  // no page in the framebuffer: renderBook() draws the overlay once it is
    return;
  }
  RenderLock lock{RenderLock::Try{}};
  if (lock.held()) {
    paintOverlayOnPage(previous == Overlay::None);
    return;
  }
  oweOverlayPaint(previous == Overlay::None);
  requestUpdate();
}

void EpubReaderActivity::oweOverlayPaint(const bool firstOpen) {
  const auto want = static_cast<uint8_t>(firstOpen ? OwedOverlayOp::PaintFirstOpen : OwedOverlayOp::PaintOver);
  uint8_t current = owedOverlayOp_.load();
  // PaintOver never replaces a first open; any paint replaces None or a cancelled close.
  while (current != static_cast<uint8_t>(OwedOverlayOp::PaintFirstOpen) &&
         !owedOverlayOp_.compare_exchange_weak(current, want)) {
  }
}

void EpubReaderActivity::paintOverlayOnPage(const bool firstOpen) {
  owedOverlayOp_.store(static_cast<uint8_t>(OwedOverlayOp::None));
  settleOverlayRefresh();
  if (firstOpen) {
    // Snapshot the clean page so stepping back from a panel to the toolbar
    // (and closing, where supported) can restore it without a re-render.
    overlayPageStored = renderer.storeBwBuffer(OVERLAY_SNAPSHOT_HEADROOM);
  } else if (overlayPageStored) {
    // Overlay -> overlay: wipe the previous chrome (toolbar header, sheet,
    // progress row) back to the clean page so none of it shows around or
    // through the new sheet; re-store for the next transition. No baseline
    // resync: the glass still shows the old chrome, and the differential
    // must keep diffing against it to erase it.
    renderer.restoreBwBuffer(/*resyncPanelBaseline=*/false);
    overlayPageStored = renderer.storeBwBuffer(OVERLAY_SNAPSHOT_HEADROOM);
  }
  renderOverlay();
  pushOverlayRefresh();
}

// Grayscale panels re-render to restore AA; other boards restore the B/W snapshot.
void EpubReaderActivity::closeOverlayToPage() {
  applyPageDraft();
  // loop() saves it once the relayout is done (see canSaveTextSettings()).
  if (canSaveTextSettings()) saveTextSettingsIfDirty();
  mappedInput.resetHomeButtonInput();
  // Never waits for the render task, which holds the lock through a whole refresh: a busy one draws
  // the page back at the start of its next render(), and the loop drops the overlay after it.
  RenderLock lock{RenderLock::Try{}};
  if (!lock.held()) {
    closeSnapshotStale_ = false;
    overlayClosePending_ = true;
    oweOverlayClose();
    requestUpdate();
    return;
  }
  const bool restored = restorePageUnderOverlay();
  overlay = Overlay::None;
  overlayPopup.dismiss();          // an option picker cannot outlive its panel
  toolbarUi.reset();               // ~1 KB of interaction table + props, only needed while open
  if (!restored) requestUpdate();  // redraw the clean page
}

void EpubReaderActivity::applyPendingOverlayClose() {
  // The close render has run once the owed op is taken; until then the chrome may still be drawn.
  if (!overlayClosePending_ || static_cast<OwedOverlayOp>(owedOverlayOp_.load()) == OwedOverlayOp::Close) return;
  RenderLock lock{RenderLock::Try{}};
  if (!lock.held()) return;  // the next loop frame
  overlayClosePending_ = false;
  overlay = Overlay::None;
  overlayPopup.dismiss();
  toolbarUi.reset();
}

bool EpubReaderActivity::restorePageUnderOverlay() {
  // Render lock held. The snapshot is the page under the chrome. Xteink-class panels re-render it to
  // restore AA; the EEGO restores it with a HALF pass, which also clears what its fast waveform
  // leaves behind. A build that finished or lent the framebuffer under the overlay needs the page
  // rendered again.
  owedOverlayOp_.store(static_cast<uint8_t>(OwedOverlayOp::None));
  const bool restore = (!xteinkClassPanel() || BoardConfig::isEegoA4()) && overlayPageStored && !pageBufferStale &&
                       !verticalBuildFinished_ && !closeSnapshotStale_.exchange(false);
  if (restore) {
    settleOverlayRefresh();
    // No baseline resync: the glass shows the chrome, and erasing it needs
    // the differential to keep diffing against the last pushed frame.
    renderer.restoreBwBuffer(/*resyncPanelBaseline=*/false);
    overlayPageStored = false;
    activityManager.syncGlyphSlab();  // back on the page, which renders nothing to apply it
    renderer.displayBuffer(BoardConfig::isEegoA4() ? HalDisplay::HALF_REFRESH : HalDisplay::FAST_REFRESH);
    return true;
  }
  // A build that finished under the overlay keeps its early page: render() repaints it with the
  // status bar, which erases the chrome.
  if (verticalBuildFinished_ && !pageBufferStale) {
    earlyPageNeedsRepaint_ = true;
  } else if (BoardConfig::isEegoA4()) {
    pagesUntilFullRefresh = 1;
  }
  discardOverlayPage();
  return false;
}

void EpubReaderActivity::renderOverlay() {
  if (!epub || (!section && !verticalSection) || !toolbarUi) return;
  activityManager.syncGlyphSlab();  // panels are drawn from the loop task too, not only render()

  ReaderToolbarUi::Model model;
  // The dock's button cursor is tap-first (same convention as the panel lists): it only
  // shows once a button has moved it. On a panel the open tool is underlined instead.
  model.toolbarFocus = (overlay == Overlay::Toolbar || panelToolRowFocused) && panelCursorShown ? toolbarControl : -1;
  model.activeTool = overlay == Overlay::Toolbar ? -1 : focusedTool;
  model.hideTranslate = !translateAvailable_;
  // Strings the model points at live here until render() returns.
  std::string chapterTitle, pageInfo, fontName;

  if (overlay == Overlay::Toolbar) {
    chapterTitle = currentChapterTitle();
    // The same numbers as the status bar: pages of the ToC chapter, not of this spine file.
    const auto [currentPage, pageCount, bookPercent] = chapterPageInfo();
    const float bookProgress = bookPercent / 100.0f;
    pageInfo = std::to_string(currentPage) + "/" + std::to_string(pageCount) + " \xC2\xB7 " +
               std::to_string(clampPercent(static_cast<int>(bookPercent + 0.5f))) + "%";
    model.chapterTitle = chapterTitle.c_str();
    model.bookmarked = currentPageBookmarked;
    model.pageInfo = pageInfo.c_str();
    model.progressPermille = std::clamp(static_cast<int>(bookProgress * 1000.0f + 0.5f), 0, 1000);
    toolbarUi->setModel(model);
    toolbarUi->render();
    return;
  }

  // Panels (Contents / Text / More): a bottom sheet over the page.
  model.panel = true;
  if (!mappedInput.hasTouch()) {
    model.denseRows = true;
  }
  // Tap-first: the cursor is only drawn once a button has moved it, so a
  // tapped row does not stay inverted after its action.
  model.selectedIndex = panelCursorShown && !panelToolRowFocused ? panelIndex : -1;
  if (overlay == Overlay::Contents) {
    model.itemCount = epub->getTocItemsCount();
    model.rowText = [this](int i) {
      const auto item = epub->getTocItem(i);
      const int depth = item.level > 1 ? (item.level - 1) * 2 : 0;
      return std::string(depth, ' ') + item.title;
    };
  } else if (controlPanelOpen()) {
    using Row = ReaderToolbarUi::TextRow;
    TextControl* controls = panelControls_;
    const int count = textControls(controls);
    Row* rows = panelRows_;
    // A control can drop out (Writing off removes it): keep the cursor on a row that exists.
    panelIndex = std::min(panelIndex, count - 1);
    char sizeValue[8];
    // A draft shows what closing the toolbar will apply.
    const bool draft = pageDraft_.active;
    snprintf(sizeValue, sizeof(sizeValue), "%u",
             static_cast<unsigned>(draft ? pageDraft_.fontPointSize : SETTINGS.fontPointSize));
    const uint8_t lineSpacing = draft ? pageDraft_.lineSpacing : SETTINGS.lineSpacing;
    const uint8_t screenMargin = draft ? pageDraft_.screenMargin : SETTINGS.screenMargin;
    const uint8_t alignment = draft ? pageDraft_.paragraphAlignment : SETTINGS.paragraphAlignment;
    const uint8_t orientation = draft ? pageDraft_.orientation : SETTINGS.orientation;
    const bool vertical = draft ? pageDraft_.vertical == 1 : useVerticalText();
    if (SETTINGS.sdFontFamilyName[0] != '\0') {
      fontName = SdCardFontSystem::pickerLabel(SETTINGS.sdFontFamilyName, &sdFontSystem.registry());
    } else {
      fontName = tr(STR_NOTO_SERIF);
    }
    for (int i = 0; i < count; ++i) {
      Row& r = rows[i];
      switch (controls[i]) {
        case TextControl::Size:
          r = {Row::Kind::Stepper, Row::Picture::None, tr(STR_SIZE), sizeValue, 0, -1};
          break;
        case TextControl::Font:
          r = {Row::Kind::Chooser, Row::Picture::None, tr(STR_FONT), fontName.c_str(), 0, -1};
          break;
        case TextControl::LineSpacing:
          r = {Row::Kind::Options,
               Row::Picture::LineSpacing,
               tr(STR_LINE_SPACING),
               nullptr,
               static_cast<uint8_t>(std::size(kSpacingPicks)),
               static_cast<int8_t>(nearestPick(kSpacingPicks, lineSpacing))};
          break;
        case TextControl::Margins:
          r = {Row::Kind::Options,
               Row::Picture::Margins,
               tr(STR_MARGINS),
               nullptr,
               static_cast<uint8_t>(std::size(kMarginPicks)),
               static_cast<int8_t>(nearestPick(kMarginPicks, screenMargin))};
          break;
        case TextControl::Alignment:
          r = {Row::Kind::Options, Row::Picture::Alignment,
               tr(STR_ALIGNMENT),  nullptr,
               kAlignPicks,        static_cast<int8_t>(alignment < kAlignPicks ? alignment : -1)};
          break;
        case TextControl::Orientation:
          r = {Row::Kind::Options,
               Row::Picture::Orientation,
               tr(STR_ORIENTATION_SHORT),
               nullptr,
               CrossPointSettings::ORIENTATION_COUNT,
               static_cast<int8_t>(orientation)};
          break;
        case TextControl::Writing:
          r = {Row::Kind::Options,
               Row::Picture::Writing,
               tr(STR_VERTICAL_TEXT_LABEL),
               nullptr,
               2,
               static_cast<int8_t>(vertical ? 1 : 0)};
          break;
        case TextControl::Furigana:
          r = {Row::Kind::Toggle,
               Row::Picture::None,
               isChineseBook() ? tr(STR_PINYIN_LABEL) : tr(STR_FURIGANA_LABEL),
               nullptr,
               0,
               static_cast<int8_t>(useFurigana() ? 1 : 0)};
          break;
        case TextControl::FuriganaSize:
          snprintf(furiganaSizeLabel_, sizeof(furiganaSizeLabel_), tr(STR_PERCENT_VALUE_FORMAT),
                   static_cast<unsigned>((ruby::SIZE_SCALES[furiganaSize()] * 100 + 128) / 256));
          r = {Row::Kind::Chooser,
               Row::Picture::None,
               isChineseBook() ? tr(STR_PINYIN_SIZE) : tr(STR_FURIGANA_SIZE),
               furiganaSizeLabel_,
               0,
               -1};
          break;
        case TextControl::FocusReading:
          r = {Row::Kind::Toggle,
               Row::Picture::None,
               tr(STR_FOCUS_READING),
               nullptr,
               0,
               static_cast<int8_t>(SETTINGS.focusReadingEnabled ? 1 : 0)};
          break;
        case TextControl::MoreSettings:
          r = {Row::Kind::Chooser, Row::Picture::None, tr(STR_MORE_TEXT_SETTINGS), nullptr, 0, -1};
          break;
      }
    }
    model.textRows = rows;
    model.textRowCount = count;
    model.pageGrid = overlay == Overlay::Page;
    toolbarUi->setModel(model);
    toolbarUi->render();
    return;
  } else {
    model.itemCount = static_cast<int>(moreItems.size());
    model.fitAllRows = true;
    model.rowText = [this](int i) { return moreRowName(i); };
    model.rowValue = [this](int i) { return moreRowValue(i); };
    model.rowToggleState = [this](int i) {
      if (i < 0 || i >= static_cast<int>(moreItems.size())) return -1;
      switch (moreItems[i].action) {
        case EpubReaderMenuActivity::MenuAction::NIGHT_MODE:
          return SETTINGS.screenInverted ? 1 : 0;
        case EpubReaderMenuActivity::MenuAction::BLUETOOTH:
          return SETTINGS.ble.enabled ? 1 : 0;
        case EpubReaderMenuActivity::MenuAction::FRONTLIGHT:
          return Frontlight.isOn() ? 1 : 0;
        default:
          return -1;
      }
    };
  }
  toolbarUi->setModel(model);
  toolbarUi->render();
}

void EpubReaderActivity::handleOverlayInput() {
  if (!toolbarUi) return;

  // A modal option picker over the panel owns all input while open.
  if (overlayPopup.isActive()) {
    overlayPopup.handleInput(mappedInput, [this] {
      if (overlayPopup.isActive()) {
        paintOverlayPopup();  // highlight moved
        return;
      }
      // Dismissed or selected: erase the dialog -- clean page back, then the
      // panel over it (the dialog can overhang the sheet onto the page).
      RenderLock lock;
      settleOverlayRefresh();
      if (overlayPageStored) {
        renderer.restoreBwBuffer(/*resyncPanelBaseline=*/false);
        overlayPageStored = renderer.storeBwBuffer(OVERLAY_SNAPSHOT_HEADROOM);
        renderOverlay();
        pushOverlayRefresh();
      } else {
        requestUpdate();
      }
    });
    return;
  }
  // Never waits for the render task (it holds the lock through a whole refresh): a busy one paints
  // the chrome itself next, over the snapshot when there is one.
  const auto fastRedraw = [this] {
    RenderLock lock{RenderLock::Try{}};  // the render task shares the framebuffer
    if (!lock.held()) {
      oweOverlayPaint(/*firstOpen=*/false);
      requestUpdate();
      return;
    }
    settleOverlayRefresh();
    renderOverlay();
    pushOverlayRefresh();
  };

  // Jump to another spine item (chapter scrub). The overlay stays up and is
  // re-drawn over the new page by renderBook().
  const auto gotoSpine = [this](int target) {
    const int spineCount = epub->getSpineItemsCount();
    target = std::clamp(target, 0, spineCount - 1);
    if (target != currentSpineIndex) {
      RenderLock lock;
      clearDeferredReposition();
      nextPageNumber = 0;
      currentSpineIndex = target;
      section.reset();
      dropVerticalSection();
      // The snapshot shows the old chapter; holding its ~48 KB through the
      // section load starves the new page's font caches and gray pass.
      discardOverlayPage();
    }
    requestUpdate();
  };

  // Touch first: FreeInkUI routes the frame against the tap targets the last
  // render registered and hands back the action it mapped to.
  const auto routed = toolbarUi->route(mappedInput);

  // --- Toolbar ---
  if (overlay == Overlay::Toolbar) {
    switch (routed.event) {
      case ReaderToolbarUi::Event::Dismiss:
        closeOverlayToPage();
        return;
      case ReaderToolbarUi::Event::Tool:
        toolbarControl = ReaderToolbarUi::kFocusFirstTool + routed.value;
        openTool(routed.value);
        return;
      case ReaderToolbarUi::Event::Bookmark:
        addBookmark();
        fastRedraw();
        return;
      case ReaderToolbarUi::Event::PrevChapter:
        gotoSpine(currentSpineIndex - 1);
        return;
      case ReaderToolbarUi::Event::NextChapter:
        gotoSpine(currentSpineIndex + 1);
        return;
      case ReaderToolbarUi::Event::Scrub:
        gotoSpine(static_cast<int>((static_cast<float>(routed.permille) / 1000.0f) *
                                       static_cast<float>(epub->getSpineItemsCount() - 1) +
                                   0.5f));
        return;
      default:
        break;
    }
    if (routed.routed) return;  // a touch frame the chrome consumed (or dead space)

    if (mappedInput.wasLongPressed(MappedInputManager::Button::Back, 0)) {
      closeOverlayToPage();
      return;
    }
    const bool previousControl = mappedInput.wasLongPressed(MappedInputManager::Button::ScreenLeft, 0) ||
                                 mappedInput.wasLongPressed(MappedInputManager::Button::ScreenUp, 0);
    const bool nextControl = mappedInput.wasLongPressed(MappedInputManager::Button::ScreenRight, 0) ||
                             mappedInput.wasLongPressed(MappedInputManager::Button::ScreenDown, 0);
    if (previousControl || nextControl) {
      constexpr int kCount = ReaderToolbarUi::kFocusCount;
      do {
        toolbarControl = (toolbarControl + (nextControl ? 1 : kCount - 1)) % kCount;
      } while (toolbarControl >= ReaderToolbarUi::kFocusFirstTool &&
               !toolShown(toolbarControl - ReaderToolbarUi::kFocusFirstTool));
      panelCursorShown = true;
      fastRedraw();
      return;
    }
    if (mappedInput.wasLongPressed(MappedInputManager::Button::Confirm, 0)) {
      if (toolbarControl == ReaderToolbarUi::kFocusPrevChapter) {
        gotoSpine(currentSpineIndex - 1);
      } else if (toolbarControl == ReaderToolbarUi::kFocusNextChapter) {
        gotoSpine(currentSpineIndex + 1);
      } else if (toolbarControl == ReaderToolbarUi::kFocusBookmark) {
        addBookmark();
        fastRedraw();
      } else {
        openTool(toolbarControl - ReaderToolbarUi::kFocusFirstTool);
      }
      return;
    }
    return;
  }

  // --- Panels (Contents / Text / More) ---
  TextControl textCtl[kMaxTextControls];
  const int textCount = controlPanelOpen() ? textControls(textCtl) : 0;
  const int count = overlay == Overlay::Contents ? epub->getTocItemsCount()
                    : controlPanelOpen()         ? textCount
                                                 : static_cast<int>(moreItems.size());
  const int pageRows = std::max(1, toolbarUi->visibleRows());

  // Activate the highlighted row: change a value / jump to a chapter / run an
  // action. Shared by the Confirm button and a row tap.
  const auto activateRow = [this, count, &textCtl] {
    if (panelIndex < 0 || panelIndex >= count) return;
    if (controlPanelOpen()) {
      // Select: a picker for Size and Font, More opens the text settings, a toggle flips. On the
      // Page panel it applies what Left/Right drafted.
      const TextControl control = textCtl[panelIndex];
      if (control == TextControl::Size) {
        showSizePopup();
      } else if (overlay == Overlay::Page && pageDraft_.active) {
        // Applied on the way out: a vertical chapter re-lays out without the panel on top.
        closeOverlayToPage();
      } else if (overlay == Overlay::Page && panelCursorShown) {
        // Buttons with nothing drafted: Left/Right choose, Confirm only applies.
      } else {
        changeTextControl(control, -1, 1);
      }
    } else if (overlay == Overlay::Contents) {
      applyPageDraft();
      const auto item = epub->getTocItem(panelIndex);
      if (item.spineIndex != -1) {
        rememberJumpOrigin();
        RenderLock lock;
        clearDeferredReposition();
        currentSpineIndex = item.spineIndex;
        pendingAnchor = item.anchor;
        nextPageNumber = 0;
        section.reset();
        dropVerticalSection();
      }
      {
        RenderLock lock;  // the render task may be inside renderOverlay()
        overlay = Overlay::None;
        toolbarUi.reset();
      }
      discardOverlayPage();
      requestUpdate();
    } else if (overlay == Overlay::More) {
      activateMoreRow(panelIndex);
    }
  };

  // Steps up to the toolbar -- the Back button and a tap on the page above
  // the sheet.
  const auto dismissPanel = [this, &fastRedraw] {
    if (pageDraft_.active) {
      closeOverlayToPage();  // applies the draft, see activateRow
      return;
    }
    panelToolRowFocused = false;
    overlay = Overlay::Toolbar;
    toolbarControl = ReaderToolbarUi::kFocusFirstTool + focusedTool;
    // Restore the snapshotted page under the toolbar instead of re-rendering
    // it (2+ refreshes -> one FAST). Re-store right away so another panel
    // round-trip can restore again.
    if (overlayPageStored) {
      RenderLock lock{RenderLock::Try{}};  // the render task shares the framebuffer
      if (!lock.held()) {
        // The render task paints it next: snapshot restore and chrome, as below.
        oweOverlayPaint(/*firstOpen=*/false);
        requestUpdate();
        return;
      }
      paintOverlayOnPage(/*firstOpen=*/false);  // restores the snapshot under the toolbar
      return;
    }
    requestUpdate();
  };

  // Pages the list by one screen of rows through the nav (measured page size,
  // no-op at the ends). A shown cursor rides along so the buttons continue
  // from what is visible; on touch boards only the viewport moves.
  const auto pageList = [this, count, pageRows, &fastRedraw](int direction) {
    if (count <= 0) return;
    if (controlPanelOpen()) return;  // shown whole, never paged
    const bool moved = toolbarUi->nav().scrollBy(direction * pageRows, count);
    if (panelCursorShown) {
      panelIndex = std::clamp(panelIndex + direction * pageRows, 0, count - 1);
      fastRedraw();
      return;
    }
    if (moved) fastRedraw();
  };

  switch (routed.event) {
    case ReaderToolbarUi::Event::Dismiss:
      dismissPanel();
      return;
    case ReaderToolbarUi::Event::Tool:
      // Sheet-bottom tool switcher: hop straight to another panel (or translate).
      if (routed.value != focusedTool) openTool(routed.value);
      return;
    case ReaderToolbarUi::Event::Option: {
      const int row = routed.value / ReaderToolbarUi::kOptionStride;
      if (controlPanelOpen() && row >= 0 && row < textCount) {
        panelIndex = row;
        panelToolRowFocused = false;
        // The Size stepper only drafts the number; the toolbar closing lays the book out once.
        if (textCtl[row] == TextControl::Size) {
          stepPageDraft(TextControl::Size, routed.value % ReaderToolbarUi::kOptionStride == 0 ? -1 : 1);
          fastRedraw();
          return;
        }
        applyPageDraft();  // a tap applies at once; buttons' pending edits go first
        changeTextControl(textCtl[row], routed.value % ReaderToolbarUi::kOptionStride, 0);
      }
      return;
    }
    case ReaderToolbarUi::Event::Row:
      panelToolRowFocused = false;
      if (controlPanelOpen()) {
        panelIndex = routed.value;
        panelCursorShown = false;
        activateRow();
        return;
      }
      // A tap on the right-edge strip pages the sheet instead (upper half =
      // previous page, lower half = next): swipes are unreliable on etched
      // glass, and a long contents list needs a fast way through.
      if (routed.x >= renderer.getScreenWidth() - 44) {
        pageList(routed.y >= renderer.getScreenHeight() - (renderer.getScreenHeight() * 62) / 200 ? 1 : -1);
        return;
      }
      panelIndex = routed.value;
      panelCursorShown = false;
      activateRow();
      return;
    default:
      break;
  }
  // Swipe up/down pages the list. Checked before the routed-frame return:
  // FUI routes every touch frame over the sheet, so a swipe's frames count as
  // routed (without dispatching -- too much travel for a tap) and the gesture
  // would otherwise never be seen.
  const auto swipe = mappedInput.wasSwipe();
  if (swipe == MappedInputManager::SwipeDir::Up || swipe == MappedInputManager::SwipeDir::Down) {
    pageList(swipe == MappedInputManager::SwipeDir::Up ? 1 : -1);
    return;
  }
  if (routed.routed) return;  // consumed by the chrome (title band, dead space)

  if (mappedInput.wasLongPressed(MappedInputManager::Button::Back, 0)) {
    dismissPanel();
    return;
  }

  const bool previousPanel = mappedInput.wasLongPressed(MappedInputManager::Button::ScreenLeft, 0);
  const bool nextPanel = mappedInput.wasLongPressed(MappedInputManager::Button::ScreenRight, 0);
  const bool pressedUp = mappedInput.wasLongPressed(MappedInputManager::Button::ScreenUp, 0);
  const bool pressedDown = mappedInput.wasLongPressed(MappedInputManager::Button::ScreenDown, 0);
  const bool confirm = mappedInput.wasLongPressed(MappedInputManager::Button::Confirm, 0);

  // The tool row below the rows: Left/Right pick a tool, Confirm opens it, Up/Down go back to the rows.
  if (panelToolRowFocused) {
    if (previousPanel || nextPanel) {
      constexpr int kTools = ReaderToolbarUi::kToolCount;
      int tool = toolbarControl - ReaderToolbarUi::kFocusFirstTool;
      do {
        tool = (tool + (nextPanel ? 1 : kTools - 1)) % kTools;
      } while (!toolShown(tool));
      toolbarControl = ReaderToolbarUi::kFocusFirstTool + tool;
      fastRedraw();
    } else if (confirm) {
      const int tool = toolbarControl - ReaderToolbarUi::kFocusFirstTool;
      if (tool == focusedTool) {
        panelToolRowFocused = false;
        fastRedraw();
      } else {
        openTool(tool);
      }
    } else if ((pressedUp || pressedDown) && count > 0) {
      panelToolRowFocused = false;
      panelIndex = pressedUp ? count - 1 : 0;
      fastRedraw();
    }
    return;
  }

  if (previousPanel || nextPanel) {
    if (controlPanelOpen() && panelIndex >= 0 && panelIndex < textCount) {
      const TextControl control = textCtl[panelIndex];
      // Page rows: Left/Right draft the value; only the panel redraws until it is applied.
      if (overlay == Overlay::Page) {
        panelCursorShown = true;
        stepPageDraft(control, nextPanel ? 1 : -1);
        fastRedraw();
        return;
      }
      // Text toggles flip; Size and Font take Confirm and their picker.
      if (control == TextControl::Furigana || control == TextControl::FocusReading) {
        panelCursorShown = true;
        changeTextControl(control, -1, 1);
        return;
      }
    }
    // Otherwise they switch to the next tool with a panel (Translate has none).
    int tool = focusedTool;
    do {
      tool = (tool + (nextPanel ? 1 : ReaderToolbarUi::kToolCount - 1)) % ReaderToolbarUi::kToolCount;
    } while (kToolPanels[tool] == Overlay::None);
    openTool(tool);
    return;
  }

  if (confirm) {
    activateRow();
    return;
  }

  // Up/Down (side) move the cursor; past either end it reaches the tool row. A tap steps one row,
  // holding past PANEL_HOLD_MS jumps PANEL_HOLD_STEP rows in one go, which is how you cross a
  // hundreds-of-chapters contents list without a press per row. The jump fires once on the hold
  // and swallows the release that ends it, so it never doubles up with the tap step.
  if (count > 0) {
    if (pressedUp || pressedDown) {
      panelCursorShown = true;
      if ((pressedDown && panelIndex >= count - 1) || (pressedUp && panelIndex <= 0)) {
        panelToolRowFocused = true;
        toolbarControl = ReaderToolbarUi::kFocusFirstTool + focusedTool;
      } else {
        panelIndex += pressedUp ? -1 : 1;
      }
      fastRedraw();
      return;
    }

    const bool up = mappedInput.isPressed(MappedInputManager::Button::ScreenUp);
    const bool down = mappedInput.isPressed(MappedInputManager::Button::ScreenDown);
    if (!up && !down) panelHoldJumped = false;
    if (!panelHoldJumped && (up || down) && mappedInput.getHeldTime() >= PANEL_HOLD_MS) {
      const int step = down ? PANEL_HOLD_STEP : -PANEL_HOLD_STEP;
      panelIndex = std::clamp(panelIndex + step, 0, count - 1);
      panelHoldJumped = true;
      panelCursorShown = true;
      fastRedraw();
      return;
    }
  }
}

// First paint of the option picker over the panel (and highlight repaints).
// The dialog draws over the current framebuffer without clearing; erasing it
// on dismissal is the popup gate's restore in handleOverlayInput().
void EpubReaderActivity::paintOverlayPopup() {
  RenderLock lock;
  settleOverlayRefresh();
  overlayPopup.render(renderer);
  pushOverlayRefresh();
}

// Not while a relayout is owed or its vertical build runs: the settings document would claim heap
// while the build and its early page hold the most.
bool EpubReaderActivity::canSaveTextSettings() const {
  return relayoutsTaken_.load() == relayoutsRequested_.load() && !verticalBuildInProgress_.load();
}

void EpubReaderActivity::saveTextSettingsIfDirty() {
  if (!textSettingsDirty) return;
  textSettingsDirty = false;
  SETTINGS.saveToFile();
  LOG_DBG("ERS", "Text settings saved (free=%u)", static_cast<unsigned>(ESP.getFreeHeap()));
}

void EpubReaderActivity::applyReaderTextSettings(const bool persist) {
  {
    RenderLock lock;
    if (section) {
      rememberCurrentContentOffset();
      cachedSpineIndex = currentSpineIndex;
      cachedChapterTotalPageCount = section->pageCount;
      nextPageNumber = section->currentPage;
    }
    // Release the old parser and page table before settings serialization needs heap.
    section.reset();  // force re-pagination with the new settings
  }
  if (persist) SETTINGS.saveToFile();
  // (Re)load or unload the selected SD-card font for the current family/size.
  // The reader otherwise only loads SD fonts on book open, so without this an
  // in-reader font change wouldn't take effect until re-opening the book.
  // Locked because the render task can load or unload SD font variants too.
  RenderLock lock;
  sdFontSystem.ensureLoaded(renderer);
}

// The More panel carries everything the classic list menu offers except the
// entries the dock covers: chapters (Contents), text and orientation (Text),
// translation (Translate) and the page bookmark (the dock's bookmark toggle).
void EpubReaderActivity::buildMoreActions() {
  using MA = EpubReaderMenuActivity::MenuAction;
  // Mirrors the full menu's row set -- this fork's buildMenuItems takes the Japanese-reading
  // flags -- minus the two rows the toolbar's own Contents and Text panels already cover.
  const bool isCjkContent = isCjkBook() || verticalOverride == 1;
  const bool hasWordLookup = isCjkContent && (verticalSection || section) && DictIndex::isAvailable();
  moreItems = EpubReaderMenuActivity::buildMenuItems(
      !sectionFootnotes.empty() || !currentPageFootnotes.empty(), !cachedBookmarks.empty(), hasWordLookup,
      /*imageReaderMinimal=*/false, /*mangaMode=*/false, /*hideGenericLookup=*/hideGenericLookup(),
      /*showPanelsOnlyToggle=*/false, CLIPPINGS.hasClippings(), jumpOrigin.has_value(), hasRecentPages());
  moreItems.erase(std::remove_if(moreItems.begin(), moreItems.end(),
                                 [](const auto& item) {
                                   return item.action == MA::SELECT_CHAPTER || item.action == MA::TEXT_SETTINGS ||
                                          item.action == MA::TRANSLATE_PAGE || item.action == MA::TOGGLE_BOOKMARK ||
                                          item.action == MA::ROTATE_SCREEN;
                                 }),
                  moreItems.end());
}

std::string EpubReaderActivity::moreRowName(int row) const {
  return row >= 0 && row < static_cast<int>(moreItems.size()) ? I18N.get(moreItems[row].labelId) : "";
}

std::string EpubReaderActivity::moreRowValue(int row) const {
  using MA = EpubReaderMenuActivity::MenuAction;
  static constexpr StrId kOrient[] = {StrId::STR_PORTRAIT, StrId::STR_LANDSCAPE_CW, StrId::STR_ORIENTATION_INVERTED,
                                      StrId::STR_LANDSCAPE_CCW};
  static_assert(std::size(kOrient) == CrossPointSettings::ORIENTATION_COUNT, "orientation labels");
  if (row < 0 || row >= static_cast<int>(moreItems.size())) return "";
  switch (moreItems[row].action) {
    case MA::ROTATE_SCREEN:
      return I18N.get(kOrient[SETTINGS.orientation % CrossPointSettings::ORIENTATION_COUNT]);
    case MA::AUTO_PAGE_TURN:
      return (autoTurnOption == 0 || autoTurnOption >= static_cast<int>(std::size(PAGE_TURN_RATES)))
                 ? std::string(tr(STR_STATE_OFF))
                 : std::to_string(PAGE_TURN_RATES[autoTurnOption]);
    case MA::NIGHT_MODE:
      return SETTINGS.screenInverted ? tr(STR_STATE_ON) : tr(STR_STATE_OFF);
    case MA::FRONTLIGHT:
      return Frontlight.isOn() ? tr(STR_STATE_ON) : tr(STR_STATE_OFF);
    case MA::JUMP_BACK: {
      char target[8];
      formatJumpBackTarget(target, sizeof(target));
      return target;
    }
    default:
      return "";
  }
}

void EpubReaderActivity::activateMoreRow(int row) {
  using MA = EpubReaderMenuActivity::MenuAction;
  if (row < 0 || row >= static_cast<int>(moreItems.size())) return;
  {
    RenderLock lock;  // several actions launch screens that paint the framebuffer
    settleOverlayRefresh();
  }
  const auto action = moreItems[row].action;
  // In-place toggles keep the panel open and re-render the page beneath it.
  switch (action) {
    case MA::AUTO_PAGE_TURN: {
      std::vector<std::string> labels;
      labels.reserve(std::size(PAGE_TURN_RATES));
      labels.emplace_back(tr(STR_STATE_OFF));
      for (size_t i = 1; i < std::size(PAGE_TURN_RATES); ++i) labels.push_back(std::to_string(PAGE_TURN_RATES[i]));
      overlayPopup.show(StrId::STR_AUTO_TURN_PAGES_PER_MIN, labels, autoTurnOption, [this](int idx) {
        autoTurnOption = idx;
        toggleAutoPageTurn(static_cast<uint8_t>(idx));
      });
      paintOverlayPopup();
      return;
    }
    case MA::RECENT_PAGES: {
      auto labels = recentPageLabels();
      if (labels.empty()) return;
      // Picking a place leaves the panel like any other leaf action. Nothing on that path
      // dismisses overlayPopup, whose callback is still running.
      overlayPopup.show(StrId::STR_RECENT_PAGES, std::move(labels), 0, [this](int idx) {
        pendingRecentPageIndex = idx;
        runOverlayLeafAction(MA::RECENT_PAGES);
      });
      paintOverlayPopup();
      return;
    }
    case MA::BLUETOOTH:
      EpubReaderMenuActivity::toggleBluetooth();
      {
        RenderLock lock;
        renderOverlay();
        pushOverlayRefresh();
      }
      return;
    case MA::NIGHT_MODE:
      SETTINGS.screenInverted = SETTINGS.screenInverted == 0 ? 1 : 0;
      SETTINGS.saveToFile();
      discardOverlayPage();
      requestUpdate();
      return;
    case MA::FRONTLIGHT: {
      const bool lightOn = !Frontlight.isOn();
      Frontlight.setOn(lightOn);
      SETTINGS.frontlightOn = lightOn ? 1 : 0;
      SETTINGS.saveToFile();
      {
        RenderLock lock;  // the render task shares the framebuffer
        renderOverlay();
        renderer.displayBuffer(HalDisplay::FAST_REFRESH);
      }
      return;
    }
    default:
      break;
  }
  runOverlayLeafAction(action);
}

void EpubReaderActivity::openTool(const int tool) {
  using MA = EpubReaderMenuActivity::MenuAction;
  if (tool == ReaderToolbarUi::kTranslateTool) {
    if (!translateAvailable_) return;
    // An image-only page has nothing to translate: stay on the dock, as the list menu greys it out.
    if (currentPageText().empty()) return;
    runOverlayLeafAction(MA::TRANSLATE_PAGE);
    return;
  }
  focusedTool = tool;
  openOverlay(kToolPanels[tool % ReaderToolbarUi::kToolCount]);
}

void EpubReaderActivity::runOverlayLeafAction(const EpubReaderMenuActivity::MenuAction action) {
  using MA = EpubReaderMenuActivity::MenuAction;
  applyPageDraft();
  saveTextSettingsIfDirty();
  {
    RenderLock lock;  // several actions launch screens that paint the framebuffer
    settleOverlayRefresh();
  }
  // Leaf actions open their own screen / perform the action; close the overlay first. The sheet's
  // tables go too: left allocated they split the heap the next screen or a chapter build needs.
  {
    RenderLock lock;  // the render task may be inside renderOverlay()
    overlay = Overlay::None;
    toolbarUi.reset();
  }
  if (action == MA::GO_TO_PERCENT && overlayPageStored) {
    // The percent dialog is a popup over the current frame: wipe the toolbar
    // chrome back to the clean page first so the dialog draws over the page,
    // not the sheet. No refresh push — the dialog's first frame carries it.
    RenderLock lock;
    settleOverlayRefresh();
    renderer.restoreBwBuffer(/*resyncPanelBaseline=*/false);
    overlayPageStored = false;
  } else {
    discardOverlayPage();
  }
  if (action == MA::TOGGLE_BOOKMARK) {
    // No child activity here to trigger the re-render the list menu relies on:
    // show the same confirmation popup the long-press path does.
    addBookmark();
    showBookmarkMessage = true;
    bookmarkMessageTime = millis();
    requestUpdate();
    return;
  }
  onReaderMenuConfirm(action);
  // Child screens re-render the reader on Pop; GO_HOME/DELETE_CACHE leave the
  // reader entirely. In-place actions would otherwise leave the closed panel
  // on screen.
  if (action != MA::GO_HOME && action != MA::DELETE_CACHE) requestUpdate();
}

void EpubReaderActivity::navigateToHref(const std::string& hrefStr, const bool savePosition) {
  if (!epub) return;

  std::string anchor;
  const auto hashPos = hrefStr.find('#');
  if (hashPos != std::string::npos && hashPos + 1 < hrefStr.size()) {
    anchor = hrefStr.substr(hashPos + 1);
  }

  // Check for same-file anchor reference (#anchor only)
  bool sameFile = !hrefStr.empty() && hrefStr[0] == '#';

  int targetSpineIndex;
  if (sameFile) {
    targetSpineIndex = currentSpineIndex;
  } else {
    targetSpineIndex = epub->resolveHrefToSpineIndex(hrefStr);
  }

  if (targetSpineIndex < 0) {
    LOG_DBG("ERS", "Could not resolve href: %s", hrefStr.c_str());
    return;
  }

  if (savePosition) {
    // Full: drop the oldest entry so Back always returns from the newest jump.
    if (footnoteDepth == MAX_FOOTNOTE_DEPTH) {
      std::copy(savedPositions + 1, savedPositions + MAX_FOOTNOTE_DEPTH, savedPositions);
      footnoteDepth--;
    }
    // A child screen (menu, footnote list) may have released the section;
    // nextPageNumber then holds the page it was on.
    const int page = shownPage(nextPageNumber);
    savedPositions[footnoteDepth] = {currentSpineIndex, page};
    footnoteDepth++;
    LOG_DBG("ERS", "Saved position [%d]: spine %d, page %d", footnoteDepth, currentSpineIndex, page);
  }

  {
    RenderLock lock(*this);
    clearDeferredReposition();
    pendingAnchor = std::move(anchor);
    currentSpineIndex = targetSpineIndex;
    nextPageNumber = 0;
    section.reset();
    dropVerticalSection();
  }
  requestUpdate();
  LOG_DBG("ERS", "Navigated to spine %d for href: %s", targetSpineIndex, hrefStr.c_str());
}

void EpubReaderActivity::saveLinkStack() const {
  // [depth] then depth x (spine u16 LE, page u16 LE)
  uint8_t data[1 + MAX_FOOTNOTE_DEPTH * 4];
  size_t size = 0;
  data[size++] = static_cast<uint8_t>(footnoteDepth);
  for (int i = 0; i < footnoteDepth; i++) {
    const SavedPosition& pos = savedPositions[i];
    data[size++] = pos.spineIndex & 0xFF;
    data[size++] = (pos.spineIndex >> 8) & 0xFF;
    data[size++] = pos.pageNumber & 0xFF;
    data[size++] = (pos.pageNumber >> 8) & 0xFF;
  }
  HalFile f;
  if (!Storage.openFileForWrite("ERS", epub->getCachePath() + "/links.bin", f)) return;
  if (f.write(data, size) != size) LOG_ERR("ERS", "Failed to write link stack");
}

void EpubReaderActivity::loadLinkStack() {
  const std::string path = epub->getCachePath() + "/links.bin";
  if (!Storage.exists(path.c_str())) return;
  {
    HalFile f;
    uint8_t data[1 + MAX_FOOTNOTE_DEPTH * 4];
    if (Storage.openFileForRead("ERS", path, f)) {
      const int size = f.read(data, sizeof(data));
      const int depth = size > 0 ? data[0] : 0;
      if (depth >= 1 && depth <= MAX_FOOTNOTE_DEPTH && size == 1 + depth * 4) {
        const int spineCount = epub->getSpineItemsCount();
        bool valid = true;
        for (int i = 0; i < depth; i++) {
          const uint8_t* p = data + 1 + i * 4;
          savedPositions[i] = {p[0] | (p[1] << 8), p[2] | (p[3] << 8)};
          valid = valid && savedPositions[i].spineIndex < spineCount;
        }
        if (valid) {
          footnoteDepth = depth;
          LOG_DBG("ERS", "Loaded link stack, depth %d", depth);
        }
      }
    }
  }
  // Consumed once: a later exit rewrites it, and an unclean shutdown must not
  // resurrect a stale stack.
  Storage.remove(path.c_str());
}

void EpubReaderActivity::restoreSavedPosition() {
  if (footnoteDepth <= 0) return;
  footnoteDepth--;
  const auto& pos = savedPositions[footnoteDepth];
  LOG_DBG("ERS", "Restoring position [%d]: spine %d, page %d", footnoteDepth, pos.spineIndex, pos.pageNumber);

  {
    RenderLock lock(*this);
    clearDeferredReposition();
    currentSpineIndex = pos.spineIndex;
    nextPageNumber = pos.pageNumber;
    section.reset();
    dropVerticalSection();
  }
  requestUpdate();
}

void EpubReaderActivity::rememberJumpOrigin() {
  // Past the last spine item is the end-of-book screen, not a page to return to.
  if (!epub || currentSpineIndex < 0 || currentSpineIndex >= epub->getSpineItemsCount()) return;
  RenderLock lock(*this);  // the render task re-faults the section's page slot
  const ChapterPosition position = chapterPosition();
  JumpOrigin origin;
  origin.spineIndex = currentSpineIndex;
  origin.page = std::max(0, position.pageIndex);
  origin.totalPages = position.totalPages;
  origin.bookPercent = bookPercentFor(position);
  // The content offset survives re-pagination; a child screen may have released the section,
  // leaving the offset rememberCurrentContentOffset() cached. Vertical text returns by page.
  if (section) {
    if (origin.page < section->pageCount) {
      origin.visibleTextOffset = section->getVisibleTextOffsetForPage(static_cast<uint16_t>(origin.page));
    }
  } else if (!verticalSection && cachedSpineIndex == currentSpineIndex) {
    origin.visibleTextOffset = cachedVisibleTextOffset;
  }
  jumpOrigin = origin;
}

void EpubReaderActivity::formatJumpBackTarget(char* buf, const size_t size) const {
  if (size == 0) return;
  buf[0] = '\0';
  if (jumpOrigin) snprintf(buf, size, "%d%%", jumpOrigin->bookPercent);
}

void EpubReaderActivity::jumpBack() {
  if (!jumpOrigin) return;
  ProgressChangeResult target;
  target.spineIndex = jumpOrigin->spineIndex;
  target.page = jumpOrigin->page;
  target.totalPages = jumpOrigin->totalPages;
  // applyProgressChange() resolves content offsets only for the horizontal layout.
  target.hasVisibleTextOffset = jumpOrigin->visibleTextOffset.has_value();
  target.visibleTextOffset = jumpOrigin->visibleTextOffset.value_or(0);
  // Records the current page as the new origin, so Jump Back toggles between the two.
  applyProgressChange(target);
}

namespace {
constexpr uint8_t JUMP_FILE_VERSION = 1;
// [version] [spine u16] [page u16] [totalPages u16] [percent u8] [hasOffset u8] [offset u32], LE
constexpr size_t JUMP_FILE_SIZE = 13;
}  // namespace

void EpubReaderActivity::saveJumpOrigin() const {
  uint8_t data[JUMP_FILE_SIZE];
  const uint32_t offset = jumpOrigin->visibleTextOffset.value_or(0);
  data[0] = JUMP_FILE_VERSION;
  data[1] = jumpOrigin->spineIndex & 0xFF;
  data[2] = (jumpOrigin->spineIndex >> 8) & 0xFF;
  data[3] = jumpOrigin->page & 0xFF;
  data[4] = (jumpOrigin->page >> 8) & 0xFF;
  data[5] = jumpOrigin->totalPages & 0xFF;
  data[6] = (jumpOrigin->totalPages >> 8) & 0xFF;
  data[7] = static_cast<uint8_t>(jumpOrigin->bookPercent);
  data[8] = jumpOrigin->visibleTextOffset.has_value() ? 1 : 0;
  for (int i = 0; i < 4; i++) data[9 + i] = (offset >> (8 * i)) & 0xFF;
  HalFile f;
  if (!Storage.openFileForWrite("ERS", epub->getCachePath() + "/jump.bin", f)) return;
  if (f.write(data, sizeof(data)) != sizeof(data)) LOG_ERR("ERS", "Failed to write jump origin");
}

void EpubReaderActivity::loadJumpOrigin() {
  const std::string path = epub->getCachePath() + "/jump.bin";
  if (!Storage.exists(path.c_str())) return;
  bool readable = false;
  {
    HalFile f;
    uint8_t data[JUMP_FILE_SIZE];
    readable = Storage.openFileForRead("ERS", path, f) && f.read(data, sizeof(data)) == static_cast<int>(sizeof(data));
    if (readable && data[0] == JUMP_FILE_VERSION) {
      JumpOrigin origin;
      origin.spineIndex = data[1] | (data[2] << 8);
      origin.page = data[3] | (data[4] << 8);
      origin.totalPages = data[5] | (data[6] << 8);
      origin.bookPercent = std::min<int>(data[7], 100);
      if (data[8]) {
        origin.visibleTextOffset = static_cast<uint32_t>(data[9]) | (static_cast<uint32_t>(data[10]) << 8) |
                                   (static_cast<uint32_t>(data[11]) << 16) | (static_cast<uint32_t>(data[12]) << 24);
      }
      if (origin.spineIndex < epub->getSpineItemsCount()) jumpOrigin = origin;
    }
  }
  // Consumed once: a later exit rewrites it, and an unclean shutdown must not resurrect a stale one.
  // A read that failed now keeps the file for the next open.
  if (readable) Storage.remove(path.c_str());
}

void EpubReaderActivity::noteRecentPage(const int spineIndex, const int page, const int pageCount,
                                        const uint8_t percent, const std::optional<uint32_t> offset) {
  RecentPages::Place place;
  place.spineIndex = static_cast<uint16_t>(spineIndex);
  place.page = static_cast<uint16_t>(std::clamp(page, 0, 0xFFFF));
  place.totalPages = static_cast<uint16_t>(std::clamp(pageCount, 0, 0xFFFF));
  place.bookPage = static_cast<uint16_t>(std::clamp(bookPageFor(spineIndex, page + 1), 0, 0xFFFF));
  place.percent = percent;
  place.hasOffset = offset.has_value();
  place.offset = offset.value_or(0);
  struct tm local = {};
  // An unset clock reads as a date before 2020; such places show no time.
  if (halClock.localTime(local) && local.tm_year + 1900 >= 2020) {
    place.year = static_cast<uint16_t>(local.tm_year + 1900);
    place.month = static_cast<uint8_t>(local.tm_mon + 1);
    place.day = static_cast<uint8_t>(local.tm_mday);
    place.hour = static_cast<uint8_t>(local.tm_hour);
    place.minute = static_cast<uint8_t>(local.tm_min);
  }
  std::lock_guard<std::mutex> lock(recentPagesMutex);
  recentPages.note(place, millis());
}

bool EpubReaderActivity::hasRecentPages() const {
  std::lock_guard<std::mutex> lock(recentPagesMutex);
  return recentPages.count() > 1;
}

std::vector<std::string> EpubReaderActivity::recentPageLabels() const {
  static constexpr StrId kMonths[] = {StrId::STR_MONTH_JAN, StrId::STR_MONTH_FEB, StrId::STR_MONTH_MAR,
                                      StrId::STR_MONTH_APR, StrId::STR_MONTH_MAY, StrId::STR_MONTH_JUN,
                                      StrId::STR_MONTH_JUL, StrId::STR_MONTH_AUG, StrId::STR_MONTH_SEP,
                                      StrId::STR_MONTH_OCT, StrId::STR_MONTH_NOV, StrId::STR_MONTH_DEC};
  struct tm now = {};
  const bool haveNow = halClock.localTime(now) && now.tm_year + 1900 >= 2020;
  const int today = haveNow ? RecentPages::dayNumber(now.tm_year + 1900, now.tm_mon + 1, now.tm_mday) : 0;
  const bool use12Hour = SETTINGS.clockFormat == 1;

  // Copied out first: the table-of-contents lookups below read book.bin, which the render task also
  // reads, so they run under the render lock -- never inside recentPagesMutex, which the render task
  // takes (saveProgress -> noteRecentPage) while it holds the render lock.
  std::vector<RecentPages::Place> places;  // off the stack: a few dozen bytes, only while a menu opens
  {
    std::lock_guard<std::mutex> lock(recentPagesMutex);
    places.reserve(RecentPages::MAX_PLACES);
    // Place 0 is the page on screen.
    for (int i = 1; i < recentPages.count(); i++) places.push_back(recentPages.at(i));
  }
  const int count = static_cast<int>(places.size());
  std::vector<std::string> labels;
  if (count == 0) return labels;
  // At most five short strings, built only while a menu is open.
  labels.reserve(count);
  RenderLock renderLock;
  for (int i = 0; i < count; i++) {
    const RecentPages::Place& place = places[i];
    // "Chapter · Page 3 · 21:14". A long chapter name is shortened, so the page and time after it
    // stay on the dialog's one line.
    std::string label;
    const int tocIndex = epub ? epub->getTocIndexForSpineIndex(place.spineIndex) : -1;
    if (tocIndex != -1) {
      const std::string title = epub->getTocItem(tocIndex).title;
      constexpr int kMaxTitleChars = 16;
      size_t end = 0;
      int chars = 0;
      while (end < title.size() && chars < kMaxTitleChars) {
        end++;
        while (end < title.size() && (static_cast<unsigned char>(title[end]) & 0xC0) == 0x80) end++;
        chars++;
      }
      label = title.substr(0, end);
      if (end < title.size()) label += "\u2026";
      if (!label.empty()) label += " \u00b7 ";
    }
    // The page within the chapter, as the status bar counts it. Without its total: a chapter still
    // being laid out when the place was recorded had fewer pages than it ends up with.
    char part[64];
    snprintf(part, sizeof(part), tr(STR_PAGE_NUMBER_FORMAT), place.page + 1);
    label += part;
    if (place.year != 0) {
      // Same format as the status bar clock (HalClock::formatTime()).
      char time[12];
      const int hour = place.hour;
      const int minute = place.minute;
      if (use12Hour) {
        snprintf(time, sizeof(time), "%d:%02d %s", hour % 12 == 0 ? 12 : hour % 12, minute, hour >= 12 ? "PM" : "AM");
      } else {
        snprintf(time, sizeof(time), "%02d:%02d", hour, minute);
      }
      const int day = RecentPages::dayNumber(place.year, place.month, place.day);
      if (haveNow && day == today) {
        snprintf(part, sizeof(part), " \u00b7 %s", time);
      } else if (haveNow && day == today - 1) {
        snprintf(part, sizeof(part), " \u00b7 %s %s", tr(STR_YESTERDAY), time);
      } else {
        snprintf(part, sizeof(part), " \u00b7 %s %d, %s", I18N.get(kMonths[place.month - 1]),
                 static_cast<int>(place.day), time);
      }
      label += part;
    }
    labels.push_back(std::move(label));
  }
  return labels;
}

void EpubReaderActivity::goToRecentPage(const int index) {
  ProgressChangeResult target;
  {
    std::lock_guard<std::mutex> lock(recentPagesMutex);
    // Labels skip place 0, the page on screen.
    const int placeIndex = index + 1;
    if (index < 0 || placeIndex >= recentPages.count()) return;
    const RecentPages::Place& place = recentPages.at(placeIndex);
    target.spineIndex = place.spineIndex;
    target.page = place.page;
    target.totalPages = place.totalPages;
    // applyProgressChange() resolves content offsets only for the horizontal layout.
    target.hasVisibleTextOffset = place.hasOffset;
    target.visibleTextOffset = place.offset;
  }
  // Also records the page left as Jump Back's origin.
  applyProgressChange(target);
}

void EpubReaderActivity::saveRecentPages() const {
  uint8_t data[RecentPages::MAX_SERIALIZED_SIZE];
  size_t size = 0;
  {
    std::lock_guard<std::mutex> lock(recentPagesMutex);
    size = recentPages.serialize(data, sizeof(data));
  }
  if (size == 0) return;
  HalFile f;
  if (!Storage.openFileForWrite("ERS", epub->getCachePath() + "/recent.bin", f)) return;
  if (f.write(data, size) != size) LOG_ERR("ERS", "Failed to write recent pages");
}

void EpubReaderActivity::loadRecentPages() {
  const std::string path = epub->getCachePath() + "/recent.bin";
  if (!Storage.exists(path.c_str())) return;
  HalFile f;
  uint8_t data[RecentPages::MAX_SERIALIZED_SIZE];
  if (!Storage.openFileForRead("ERS", path, f)) return;
  const int size = f.read(data, sizeof(data));
  std::lock_guard<std::mutex> lock(recentPagesMutex);
  if (size <= 0 || !recentPages.deserialize(data, static_cast<size_t>(size), epub->getSpineItemsCount())) {
    LOG_ERR("ERS", "Ignoring unreadable recent.bin (%d bytes)", size);
  }
}

void EpubReaderActivity::prepareForSleep() {
  ReaderActivity::prepareForSleep();
  if (!epub || !KOREADER_STORE.getSyncOnSleep() || !KOREADER_STORE.hasCredentials()) return;
  // Sync On Sleep runs after this activity is gone, so hand over the position now.
  // ActivityManager already holds the render lock here; taking it again would deadlock.
  CrossPointPosition position = getCurrentPosition();
  if (isAtEndOfBook() && epub->getSpineItemsCount() > 0) {
    // The finished screen sits one past the last chapter, which has no size or XPath.
    // Hand over the end of the last chapter instead.
    position = {epub->getSpineItemsCount() - 1, 1, 2};
    position.hasResolvedSpineIndex = true;
  } else if (position.pageNumber < 0) {
    LOG_INF("ERS", "Sync on sleep skipped: chapter still being laid out");
    return;
  }
  syncEngine::noteSleepBook(epub->getPath(), position);
}

void EpubReaderActivity::loadCachedBookmarks() {
  cachedBookmarks.clear();
  if (!epub) {
    currentPageBookmarked = false;
    return;
  }

  BookmarkFile::load(epub->getPath(), cachedBookmarks);
  updateBookmarkFlag();
}

void EpubReaderActivity::addBookmark() {
  if ((!section && !verticalSection) || !epub) {
    return;
  }
  const int curPage = shownPage(-1);
  LOG_DBG("ERS", "Toggle bookmark at spine %d, page %d", currentSpineIndex, curPage);
  int currentPage;
  int pageCount;
  {
    RenderLock lock(*this);
    pageCount = chapterPageTotal(0);
    currentPage = shownPage(0);
  }

  SavedProgressPosition progress = ProgressMapper::toSavedProgress(epub, getCurrentPosition());
  const ProgressRange pageRange = getPageProgressRange(epub, currentSpineIndex, currentPage, pageCount);

  const size_t bookmarkCountBeforeToggle = cachedBookmarks.size();
  cachedBookmarks.erase(std::remove_if(cachedBookmarks.begin(), cachedBookmarks.end(),
                                       [&](const BookmarkEntry& b) {
                                         return bookmarkMatchesProgress(b, currentSpineIndex, currentPage, pageCount,
                                                                        pageRange);
                                       }),
                        cachedBookmarks.end());
  if (cachedBookmarks.size() != bookmarkCountBeforeToggle) {
    bookmarkRemoved = true;
    currentPageBookmarked = false;
  } else {
    std::string pageText;
    std::optional<uint32_t> offset;
    if (verticalSection) {
      // The render task's warm tail re-faults the section's single page slot; read it under the lock.
      RenderLock lock(*this);
      const VerticalPage* vp = verticalSection->getPage();
      if (vp) pageText = PageTextExtractor::fromVerticalPage(*vp);
      offset = visibleOffsetForPage(currentPage);
    } else if (section && currentPage >= 0 && currentPage < pageCount) {
      pageText = section->getTextFromSectionFile();
    }
    BookmarkEntry entry;
    entry.percentage = progress.percentage;
    entry.xpath = progress.xpath;
    entry.summary = BookmarkUtil::sanitizeBookmarkSummary(pageText);
    entry.computedSpineIndex = currentSpineIndex;
    entry.computedChapterPageCount = pageCount;
    entry.computedChapterProgress = currentPage;
    // The exact content offset, so the bookmark lands correctly after any re-pagination.
    if (!verticalSection) offset = visibleOffsetForPage(currentPage);
    if (offset.has_value()) {
      entry.visibleTextOffset = *offset;
      entry.hasVisibleTextOffset = true;
    }
    cachedBookmarks.insert(cachedBookmarks.begin(), entry);
    bookmarkRemoved = false;
    currentPageBookmarked = true;
  }

  if (!BookmarkFile::save(epub->getPath(), cachedBookmarks)) {
    LOG_ERR("ERS", "Failed to save bookmarks");
  }
  requestUpdate();
}

void EpubReaderActivity::updateBookmarkFlag() {
  if ((!section && !verticalSection) || !epub || cachedBookmarks.empty()) {
    currentPageBookmarked = false;
    return;
  }
  const int page = shownPage(0);
  const int pageCount = chapterPageTotal(0);
  const ProgressRange pageRange = getPageProgressRange(epub, currentSpineIndex, page, pageCount);
  currentPageBookmarked = std::any_of(cachedBookmarks.begin(), cachedBookmarks.end(), [&](const BookmarkEntry& b) {
    return bookmarkMatchesProgress(b, currentSpineIndex, page, pageCount, pageRange);
  });
}

ScreenshotInfo EpubReaderActivity::getScreenshotInfo() const {
  ScreenshotInfo info;
  info.readerType = ScreenshotInfo::ReaderType::Epub;
  if (epub) {
    snprintf(info.title, sizeof(info.title), "%s", epub->getTitle().c_str());
    info.spineIndex = currentSpineIndex;
  }
  // With the section released (reader left from the chapter list), the saved position stands in.
  const ChapterPosition position = chapterPosition();
  if (section || verticalSection || position.hasTotal()) {
    info.currentPage = position.displayPage();
    info.totalPages = position.totalPages;
    // A vertical chapter still laying out has a partial total, which would overstate progress.
    if (epub && epub->getBookSize() > 0 && position.hasTotal() && !verticalBuildInProgress_) {
      info.progressPercent = bookPercentFor(position);
      // 100 only on the last page of a fully laid-out chapter: rounding must not
      // report a long book finished early. Without the section that is unknown.
      const bool lastPage = section && currentSpineIndex == epub->getSpineItemsCount() - 1 && !section->isBuilding() &&
                            !section->isPartial() && position.displayPage() >= position.totalPages;
      const float chapterEnd = static_cast<float>(position.displayPage()) / static_cast<float>(position.totalPages);
      const int endPct = static_cast<int>(epub->calculateProgress(currentSpineIndex, chapterEnd) * 100.0f);
      info.endProgressPercent = lastPage ? 100 : std::clamp(endPct, 0, 99);
    }
  }
  if (isAtEndOfBook()) info.endProgressPercent = 100;
  return info;
}

float EpubReaderActivity::textProgress() const {
  if (isAtEndOfBook()) return 1.0f;
  // chapterPosition() answers for the vertical and the horizontal section alike.
  const ChapterPosition position = chapterPosition();
  if (!epub || (!section && !verticalSection) || !position.hasTotal() || epub->getBookSize() == 0) return -1.0f;
  // A vertical chapter's page count covers only the pages laid out so far while it builds, which
  // would put the page on screen near the chapter's end.
  if (verticalSection && verticalBuildInProgress_.load(std::memory_order_relaxed)) return -1.0f;
  return epub->calculateProgress(currentSpineIndex, position.chapterFraction());
}

int EpubReaderActivity::getProgressBasisPoints() const {
  const float progress = textProgress();
  if (progress < 0.0f) return getProgressPercent() * 100;
  return std::clamp(static_cast<int>(progress * 10000.0f + 0.5f), 0, 10000);
}

std::optional<uint32_t> EpubReaderActivity::visibleOffsetForPage(const int page) const {
  if (page < 0 || page >= builtPageCount(0)) return std::nullopt;
  if (verticalSection) return verticalSection->getVisibleTextOffsetForPage(page);
  // The page on screen had its offset captured at load; reuse it rather than reopen the section file.
  if (page == section->currentPage && currentPageVisibleOffset.has_value()) return currentPageVisibleOffset;
  return section->getVisibleTextOffsetForPage(static_cast<uint16_t>(page));
}

int EpubReaderActivity::shownPage(const int fallback) const {
  return verticalSection ? verticalSection->currentPage : section ? section->currentPage : fallback;
}

int EpubReaderActivity::builtPageCount(const int fallback) const {
  return verticalSection ? verticalSection->pageCount : section ? section->pageCount : fallback;
}

int EpubReaderActivity::chapterPageTotal(const int fallback) const {
  return verticalSection ? verticalSection->pageCount : section ? section->estimatedTotalPages() : fallback;
}

CrossPointPosition EpubReaderActivity::getCurrentPosition() const {
  const int currentPage = shownPage(nextPageNumber);
  const int totalPages = chapterPageTotal(cachedChapterTotalPageCount);
  std::optional<uint16_t> paragraphIndex;
  if (section && currentPage >= 0 && currentPage < section->pageCount) {
    const uint16_t paragraphPage =
        currentPage > 0 ? static_cast<uint16_t>(currentPage - 1) : static_cast<uint16_t>(currentPage);
    if (const auto pIdx = section->getParagraphIndexForPage(paragraphPage)) {
      paragraphIndex = *pIdx;
    }
  }

  CrossPointPosition localPos = {currentSpineIndex, currentPage, totalPages};
  localPos.hasResolvedSpineIndex = true;
  localPos.hasMappedPage = true;
  // Both layouts report the same offset units, so a position anchors on exact content in either.
  if (const auto offset = visibleOffsetForPage(currentPage)) {
    localPos.visibleTextOffset = *offset;
    localPos.hasVisibleTextOffset = true;
  }
  if (paragraphIndex.has_value()) {
    localPos.paragraphIndex = *paragraphIndex;
    localPos.hasParagraphIndex = true;
  }
  return localPos;
}

CjkScript EpubReaderActivity::bookScript() const { return bookScript_; }

void EpubReaderActivity::refreshBookScript() {
  effectiveLanguage_ = effectiveLanguage();
  bookScript_ = cjk::scriptForLanguage(effectiveLanguage_);
}

CjkScript EpubReaderActivity::fontScript() const {
  const CjkScript script = bookScript();
  if (script != CjkScript::None) return script;
  return verticalOverride == 1 ? CjkScript::Japanese : CjkScript::None;
}

bool EpubReaderActivity::isJapaneseBook() const { return bookScript() == CjkScript::Japanese; }

bool EpubReaderActivity::isChineseBook() const { return cjk::isChinese(bookScript()); }

// The generic (StarDict) lookup row is redundant where the scan-based panel serves the book:
// always for Japanese, and for Chinese once its converted dictionary is present.
void EpubReaderActivity::lookupDictionaryFolders(std::vector<std::string>& out) const {
  DictionaryRegistry::foldersForLanguage(effectiveLanguage(), SETTINGS.dictionaryName,
                                         DictionaryWordSelectActivity::MAX_DICTIONARIES, out);
}

bool EpubReaderActivity::hideGenericLookup() const {
  return isJapaneseBook() || (isChineseBook() && DictIndex::isAvailable());
}

// Whether Vertical Text / Furigana are meaningful for this book at all -- shared by opening
// Reader Settings (to decide whether to show the two toggles there) and this menu's own
// MenuResult (kept in sync even though nothing here can change them anymore).
//
// verticalOverride is persisted per book in progress.bin, so a book whose metadata isn't a CJK
// language but that has vertical forced on reopens in tategaki -- vertical columns, CJK
// breaking, no word spaces. Gating on isCjkBook() alone would then hide the only control
// that turns it back off, leaving the book permanently unreadable.
bool EpubReaderActivity::showVerticalToggle() const { return isCjkBook() || verticalOverride == 1; }

bool EpubReaderActivity::useReversedPageTurn() const {
  // Gated on useVerticalText(), not just the toggle: that is already the authority on whether this
  // book reads right-to-left, and it refuses tategaki for a non-Japanese book. So a horizontal
  // Latin book stays normal even if the toggle is still on from a Japanese one -- which is what
  // the setting's own name promises by scoping itself to vertical text and manga.
  return SETTINGS.reversePageTurn != 0 && useVerticalText();
}

bool EpubReaderActivity::useVerticalText() const {
  // Vertical (tategaki) is a CJK typesetting mode: it stacks characters in
  // columns and breaks per-character, so a Latin book laid out this way loses its
  // word spaces and is unreadable. Never apply it to a non-CJK book, not even
  // with the per-book override forced on -- that override is persisted in
  // progress.bin, so once set it would follow the book forever.
  if (!isCjkBook()) return false;
  if (verticalOverride == 0) return false;
  if (verticalOverride == 1) return true;
  // No per-book choice: Tategaki (Japanese) or the Zhipai setting of the book's Chinese script
  // decides. Automatic opens a spine declared right-to-left (Japanese novels; Taiwanese novels from
  // Readmoo, Kobo, Books.com.tw) in columns, anything else horizontal.
  return globalVerticalText();
}

bool EpubReaderActivity::globalVerticalText() const {
  return CrossPointSettings::verticalFor(profileVerticalMode(), epub && epub->pageProgressionRtl());
}

uint8_t EpubReaderActivity::profileVerticalMode() const {
  return isJapaneseBook()                               ? SETTINGS.tategaki
         : bookScript() == CjkScript::SimplifiedChinese ? SETTINGS.zhipaiSimplified
                                                        : SETTINGS.zhipai;
}

uint8_t EpubReaderActivity::readerBottomReserve(const bool verticalMode) const {
  const uint8_t statusBarHeight = UITheme::getInstance().getStatusBarHeight();
  // reserves space for automatic page turn indicator when no status bar or progress bar only
  const bool needsPageTurnLane =
      automaticPageTurnActive &&
      (statusBarHeight == 0 || statusBarHeight == UITheme::getInstance().getProgressBarHeight());
  // Everything actually drawn at the bottom of the screen: the status bar, plus a text lane for
  // the page-turn indicator when nothing else is using one.
  const auto drawnHeight = static_cast<uint8_t>(
      statusBarHeight + (needsPageTurnLane ? UITheme::getInstance().getMetrics().statusBarVerticalMargin : 0));
  return verticalMode ? static_cast<uint8_t>(drawnHeight + SETTINGS.screenMargin)
                      : std::max(SETTINGS.screenMargin, drawnHeight);
}

uint8_t EpubReaderActivity::furiganaSize() const {
  const int size = furiganaSizeOverride >= 0 ? furiganaSizeOverride : SETTINGS.furiganaSize;
  return size < ruby::SIZE_COUNT ? static_cast<uint8_t>(size) : ruby::DEFAULT_SIZE;
}

bool EpubReaderActivity::useFurigana() const {
  if (furiganaOverride == 0) return false;
  if (furiganaOverride == 1) return true;
  return SETTINGS.furigana != 0;
}
