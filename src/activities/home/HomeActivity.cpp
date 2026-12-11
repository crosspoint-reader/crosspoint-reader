#include "HomeActivity.h"

#include <Bitmap.h>
#include <Epub.h>
#include <FsHelpers.h>
#include <GfxRenderer.h>
#include <HalDisplay.h>
#include <HalStorage.h>
#include <I18n.h>
#include <LibraryBuilder.h>
#include <LibraryIndexFile.h>
#include <Memory.h>
#include <ThumbCache.h>
#include <Txt.h>
#include <Utf8.h>
#include <Xtc.h>

#include <algorithm>
#include <cstring>
#include <vector>

#include "CrossPointSettings.h"
#include "CrossPointState.h"
#include "HapticFeedback.h"
#include "MappedInputManager.h"
#include "OpdsServerStore.h"
#include "RecentBooksStore.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "util/BookProgress.h"

int HomeActivity::getMenuItemCount() const {
  int count = 4;  // File Browser, Library, File transfer, Settings
  if (!recentBooks.empty()) {
    count += recentBooks.size();
  }
  if (slotItem() != HomeMenuItem::NONE) {
    count++;
  }
  return count;
}

void HomeActivity::loadRecentBooks(int maxBooks) {
  recentBooks.clear();
  const auto& books = RECENT_BOOKS.getBooks();
  recentBooks.reserve(coverGridUi ? maxBooks : std::min(static_cast<int>(books.size()), maxBooks));

  for (const RecentBook& book : books) {
    // Limit to maximum number of recent books
    if (recentBooks.size() >= maxBooks) {
      break;
    }

    // Skip if file no longer exists
    if (RecentBooksStore::isMissing(book)) {
      continue;
    }

    recentBooks.push_back(book);
  }
}

void HomeActivity::fillCoverGridFromLibrary() {
  if (recentBooks.size() >= CoverGridHomeUi::MAX_BOOKS) return;
  // Keep the index and record together off the task stack; reuse for every row.
  struct LibraryReader {
    library::LibraryIndexFile index;
    library::ClixRecord record;
  };
  auto reader = makeUniqueNoThrow<LibraryReader>();
  if (!reader) {
    LOG_ERR("HOME", "OOM: library index");
    return;
  }
  auto& index = reader->index;
  auto& record = reader->record;
  if (!index.open(library::libraryIndexPath())) {
    index.close();
    GUI.drawPopup(renderer, tr(STR_LIBRARY_REBUILDING));
    library::BuildStats stats;
    if (!library::buildLibraryIndex("/", stats, SETTINGS.libraryUseMetadata != 0) ||
        !index.open(library::libraryIndexPath())) {
      LOG_ERR("HOME", "Cannot populate cover grid from library");
      return;
    }
  }
  for (uint16_t row = 0; row < index.bookCount() && recentBooks.size() < CoverGridHomeUi::MAX_BOOKS; ++row) {
    RecentBook book;
    if (!index.readRecord(index.ordinalForRow(library::SortOrder::RecentDesc, row), record) ||
        !index.readPath(record, book.path))
      continue;
    if (std::any_of(recentBooks.begin(), recentBooks.end(),
                    [&](const RecentBook& existing) { return existing.path == book.path; }) ||
        RecentBooksStore::isMissing(book))
      continue;
    if (!index.readTitle(record, book.title) && !index.readName(record, book.title)) continue;
    index.readAuthor(record, book.author);
    if (index.ioFailed()) break;
    recentBooks.push_back(std::move(book));
  }
}

namespace {
// Per-boot guard for covers that failed thumbnail generation at a specific height
// (e.g., corrupt/unsupported raster, OOM, or storage error). Keyed by cache path
// in RAM so replaced EPUBs retry immediately and transient errors clear on sleep/reboot.
struct DecodeFailure {
  std::string cachePath;
  int height;
};
constexpr size_t MAX_DECODE_FAILURES = 16;
std::vector<DecodeFailure> bootDecodeFailures;

bool hasBootDecodeFailure(const std::string& cachePath, const int height) {
  return std::any_of(bootDecodeFailures.begin(), bootDecodeFailures.end(),
                     [&](const DecodeFailure& f) { return f.height == height && f.cachePath == cachePath; });
}

void recordBootDecodeFailure(const std::string& cachePath, const int height) {
  if (hasBootDecodeFailure(cachePath, height)) return;
  if (bootDecodeFailures.size() >= MAX_DECODE_FAILURES) {
    bootDecodeFailures.erase(bootDecodeFailures.begin());
  }
  bootDecodeFailures.push_back({cachePath, height});
}
}  // namespace

bool HomeActivity::loadRecentCovers(const int coverHeight, void (*preparePopupBackdrop)(void*), void* backdropCtx) {
  recentsLoading = true;
  bool coversChanged = false;
  bool showingLoading = false;
  Rect popupRect;

  const auto showLoading = [&](const size_t bookIndex) {
    if (!showingLoading) {
      if (preparePopupBackdrop) preparePopupBackdrop(backdropCtx);
      showingLoading = true;
      popupRect = GUI.drawPopup(renderer, tr(STR_LOADING_POPUP));
    } else if (recentBooks.size() > 1) {
      GUI.fillPopupProgress(renderer, popupRect, static_cast<int>(bookIndex * 100 / recentBooks.size()));
    }
  };

  const int thumbHeight = coverGridUi ? coverGridUi->thumbHeightFor() : coverHeight;
  for (size_t i = 0; i < recentBooks.size(); ++i) {
    const std::string& bookPath = recentBooks[i].path;
    std::string resolved;
    // Only one parser lives at a time; EPUB/XTC objects exceed the render-task stack budget.
    if (FsHelpers::hasReflowableBookExtension(bookPath)) {
      const std::string cachePath = Epub::makeCachePath(bookPath, "/.crosspoint", bookPath);
      const std::string thumbPath = ThumbCache::thumbBmpPath(cachePath, thumbHeight);
      if (ThumbCache::validateOrRemoveThumbBmp(thumbPath)) {
        resolved = thumbPath;
      } else if (hasBootDecodeFailure(cachePath, thumbHeight)) {
        // Already failed thumbnail generation at this height during this boot.
      } else if (Txt::isTxtOrMd(bookPath)) {
        const std::string companion = Txt::findCompanionCoverImage(bookPath);
        if (!companion.empty()) {
          showLoading(i);
          Storage.mkdir(cachePath.c_str());
          if (Txt::convertCoverImageToBmp(companion, thumbPath, thumbHeight) &&
              ThumbCache::validateOrRemoveThumbBmp(thumbPath)) {
            resolved = thumbPath;
          } else {
            recordBootDecodeFailure(cachePath, thumbHeight);
          }
        }
      } else if (!ThumbCache::hasNoCoverMarker(cachePath)) {
        auto epub = makeUniqueNoThrow<Epub>(bookPath, "/.crosspoint");
        if (!epub) {
          LOG_ERR("HOME", "OOM: cover EPUB");
        } else {
          const std::string coverHref = epub->prepareThumbCover();
          if (!coverHref.empty()) {
            showLoading(i);
            const std::string generatedThumbPath = epub->getThumbBmpPath(thumbHeight);
            if (epub->generateThumbBmpForCover(thumbHeight, coverHref) &&
                ThumbCache::validateOrRemoveThumbBmp(generatedThumbPath)) {
              resolved = generatedThumbPath;
            } else {
              recordBootDecodeFailure(epub->getCachePath(), thumbHeight);
            }
          }
        }
      }
    } else if (FsHelpers::hasXtcExtension(bookPath)) {
      const std::string cachePath = Xtc::cachePathFor(bookPath, "/.crosspoint");
      const std::string thumbPath = ThumbCache::thumbBmpPath(cachePath, thumbHeight);
      if (ThumbCache::validateOrRemoveThumbBmp(thumbPath)) {
        resolved = thumbPath;
      } else if (hasBootDecodeFailure(cachePath, thumbHeight)) {
        // Already failed thumbnail generation at this height during this boot.
      } else if (!ThumbCache::hasNoCoverMarker(cachePath)) {
        auto xtc = makeUniqueNoThrow<Xtc>(bookPath, "/.crosspoint");
        if (!xtc) {
          LOG_ERR("HOME", "OOM: cover XTC");
        } else if (xtc->prepareThumbCover()) {
          showLoading(i);
          if (xtc->generateThumbBmp(thumbHeight) && ThumbCache::validateOrRemoveThumbBmp(thumbPath)) {
            resolved = thumbPath;
          } else {
            recordBootDecodeFailure(cachePath, thumbHeight);
          }
        }
      }
    }
    if (resolved != recentBooks[i].coverBmpPath) {
      recentBooks[i].coverBmpPath = std::move(resolved);
      coversChanged = true;
    }
  }

  if (showingLoading) coversChanged = true;
  loadedThumbHeight = thumbHeight;
  recentsLoaded = true;
  recentsLoading = false;
  return coversChanged;
}

void HomeActivity::onEnter() {
  Activity::onEnter();

  hasOpdsServers = OPDS_STORE.hasServers();
  // Plugin System is the global opt-in. Once enabled, expose the Plugins entry
  // even when no SD plugins are installed yet so Plugin Hub can be installed
  // from inside the Plugins screen (or users can sideload plugins manually).
  hasPlugins = SETTINGS.pluginsEnabled != 0;

  const auto& metrics = UITheme::getInstance().getMetrics();
  if (UITheme::getInstance().hasCoverGridHome()) {
    // Screen-lifetime interaction tables and component properties exceed the stack budget.
    coverGridUi = makeUniqueNoThrow<CoverGridHomeUi>(renderer);
    if (!coverGridUi) LOG_ERR("HOME", "OOM: cover grid UI; using standard home");
  }
  loadRecentBooks(coverGridUi ? CoverGridHomeUi::MAX_BOOKS : metrics.homeRecentBooksCount);
  hasContinueReading = !recentBooks.empty();
  if (coverGridUi) {
    fillCoverGridFromLibrary();
  }
  // Clear unverified persisted templates on the local working copy so themes
  // only ever see verified existing BMP paths produced by loadRecentCovers().
  for (auto& book : recentBooks) {
    book.coverBmpPath.clear();
  }
  if (coverGridUi) {
    const HomeMenuItem slot = slotItem();
    coverGridUi->begin(recentBooks,
                       slot == HomeMenuItem::PLUGINS        ? CoverGridHomeUi::SlotTab::PLUGINS
                       : slot == HomeMenuItem::OPDS_BROWSER ? CoverGridHomeUi::SlotTab::OPDS
                                                            : CoverGridHomeUi::SlotTab::NONE,
                       hasContinueReading);
  } else if (hasContinueReading &&
             (SETTINGS.uiTheme == CrossPointSettings::LYRA || SETTINGS.uiTheme == CrossPointSettings::COVER_GRID)) {
    continueReadingProgress = loadBookProgress(recentBooks.front().path);
  }

  const auto base = static_cast<int>(recentBooks.size());
  selectorIndex = initialMenuItem == HomeMenuItem::NONE ? 0 : base + menuItemToIndex(initialMenuItem, slotItem());

  // Trigger first update
  requestUpdate();
}

void HomeActivity::onExit() {
  Activity::onExit();

  coverGridUi.reset();

  // Free the stored cover buffer if any
  freeCoverBuffer();
}

bool HomeActivity::storeCoverBuffer() {
  // Skip snapshotting during loading-backdrop draws so we don't pin a throwaway
  // 15-26 KB buffer right before image decoding requests its largest DRAM block.
  if (recentsLoading || coverRectW <= 0 || coverRectH <= 0) return false;
  freeCoverBuffer();
  const size_t needed = renderer.getRegionByteSize(coverRectX, coverRectY, coverRectW, coverRectH);
  if (needed == 0) return false;
  coverBuffer = static_cast<uint8_t*>(malloc(needed));
  if (!coverBuffer) {
    LOG_ERR("HOME", "OOM: cover buffer (%u bytes)", (unsigned)needed);
    return false;
  }
  coverBufferSize = needed;
  coverBufferInverted = display.isInverted();
  if (!renderer.copyRegionToBuffer(coverRectX, coverRectY, coverRectW, coverRectH, coverBuffer, coverBufferSize)) {
    free(coverBuffer);
    coverBuffer = nullptr;
    coverBufferSize = 0;
    return false;
  }
  return true;
}

bool HomeActivity::restoreCoverBuffer() {
  if (!coverBuffer || coverRectW <= 0 || coverRectH <= 0) return false;
  return renderer.copyBufferToRegion(coverRectX, coverRectY, coverRectW, coverRectH, coverBuffer, coverBufferSize);
}

void HomeActivity::freeCoverBuffer() {
  if (coverBuffer) {
    free(coverBuffer);
    coverBuffer = nullptr;
  }
  coverBufferSize = 0;
  coverBufferStored = false;
}

void HomeActivity::loop() {
  const int menuCount = getMenuItemCount();
  const auto& metrics = UITheme::getInstance().getMetrics();

  auto activateSelection = [this] {
    if (selectorIndex < recentBooks.size()) {
      onRecentBookSelected(recentBooks[selectorIndex].path);
      return;
    }
    const int menuIndex = selectorIndex - static_cast<int>(recentBooks.size());
    switch (indexToMenuItem(menuIndex, slotItem())) {
      case HomeMenuItem::FILE_BROWSER:
        onFileBrowserOpen();
        break;
      case HomeMenuItem::LIBRARY:
        onLibraryOpen();
        break;
      case HomeMenuItem::PLUGINS:
        onPluginsOpen();
        break;
      case HomeMenuItem::OPDS_BROWSER:
        onOpdsBrowserOpen();
        break;
      case HomeMenuItem::FILE_TRANSFER:
        onFileTransferOpen();
        break;
      case HomeMenuItem::SETTINGS_MENU:
        onSettingsOpen();
        break;
      default:
        break;
    }
  };

  // Cover grid home splits navigation by button group (see below); the flat
  // next/previous cycle is for the classic list home only.
  if (!coverGridUi) {
    buttonNavigator.onNext([this, menuCount] {
      selectorIndex = ButtonNavigator::nextIndex(selectorIndex, menuCount);
      requestUpdate();
    });

    buttonNavigator.onPrevious([this, menuCount] {
      selectorIndex = ButtonNavigator::previousIndex(selectorIndex, menuCount);
      requestUpdate();
    });
  }

  const auto swipe = mappedInput.wasSwipe();
  if (swipe == MappedInputManager::SwipeDir::Up) {
    selectorIndex = ButtonNavigator::nextIndex(selectorIndex, menuCount);
    requestUpdate();
    return;
  }
  if (swipe == MappedInputManager::SwipeDir::Down) {
    selectorIndex = ButtonNavigator::previousIndex(selectorIndex, menuCount);
    requestUpdate();
    return;
  }

  // Back is otherwise unused on the home menu: open the most recently read
  // book directly (recentBooks is most-recent-first and already pruned of
  // files missing from the SD card).
  if (mappedInput.wasReleased(MappedInputManager::Button::Back) && hasContinueReading && !recentBooks.empty()) {
    onRecentBookSelected(recentBooks[0].path);
    return;
  }

  if (coverGridUi) {
    const int touched = coverGridUi->selectedAction(mappedInput);
    if (touched >= 0 && touched < menuCount) {
      selectorIndex = touched;
      activateSelection();
      return;
    }
    if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
      activateSelection();
      return;
    }
    // Side page buttons walk the covers, front Left/Right walk the tabs
    // (selectorIndex is flat: books first, then the tab items). A press while
    // selection sits in the other band jumps into this band first.
    const int bookCount = static_cast<int>(recentBooks.size());
    const auto cycleBand = [this](const int base, const int count, const int dir) {
      if (count <= 0) return;
      int idx = selectorIndex - base;
      if (idx < 0 || idx >= count) {
        idx = dir > 0 ? 0 : count - 1;
      } else {
        idx = (idx + count + dir) % count;
      }
      selectorIndex = base + idx;
      requestUpdate();
    };
    buttonNavigator.onPressAndContinuous({MappedInputManager::Button::Up},
                                         [&cycleBand, bookCount] { cycleBand(0, bookCount, -1); });
    buttonNavigator.onPressAndContinuous({MappedInputManager::Button::Down},
                                         [&cycleBand, bookCount] { cycleBand(0, bookCount, +1); });
    buttonNavigator.onPressAndContinuous({MappedInputManager::Button::Left}, [this, &cycleBand] {
      const int bookCount = static_cast<int>(recentBooks.size());
      cycleBand(bookCount, getMenuItemCount() - bookCount, -1);
    });
    buttonNavigator.onPressAndContinuous({MappedInputManager::Button::Right}, [this, &cycleBand] {
      const int bookCount = static_cast<int>(recentBooks.size());
      cycleBand(bookCount, getMenuItemCount() - bookCount, +1);
    });
    return;
  }

  // Match the rendered cover grid, which lays tiles inside getContentArea()
  // (origin content.x + contentSidePadding, span content.width). Using
  // screen-relative getScreenWidth()/contentSidePadding here offset the touch
  // targets from the drawn covers by content.x on bezel-inset panels (EEGO A4).
  const Rect content = UITheme::getInstance().getContentArea(renderer);
  const int coverColumnCount = std::max(1, metrics.homeRecentBooksCount);
  const int recentCount = std::min(static_cast<int>(recentBooks.size()), coverColumnCount);
  const int coverColumnWidth = (content.width - 2 * metrics.contentSidePadding) / coverColumnCount;
  int touchedBook = -1;
  const auto coverTouch = mappedInput.colTouch(touchedBook, content.x + metrics.contentSidePadding, coverColumnWidth,
                                               recentCount, metrics.homeTopPadding,
                                               metrics.homeTopPadding + metrics.homeCoverTileHeight, coverColumnWidth);
  if (coverTouch != MappedInputManager::RowTouch::None) {
    if (coverTouch == MappedInputManager::RowTouch::Down) {
      if (selectorIndex != touchedBook) {
        selectorIndex = touchedBook;
        requestUpdate();
      }
    } else {
      selectorIndex = touchedBook;
      haptic_feedback::touchAction();
      activateSelection();
    }
    return;
  }

  const int menuTop = metrics.homeTopPadding + metrics.homeCoverTileHeight + metrics.homeMenuTopOffset;
  const int renderedMenuCount =
      menuCount - (metrics.homeContinueReadingInMenu ? 0 : static_cast<int>(recentBooks.size()));
  int menuRow = -1;
  // Row height from the theme, not the metrics table: RoundedRaff draws
  // font-derived rows and the touch grid must match the visuals exactly.
  const int menuRowHeight = GUI.getMenuRowHeight(renderer);
  const auto menuTouch = mappedInput.rowTouch(menuRow, menuTop, menuRowHeight + metrics.menuSpacing, renderedMenuCount,
                                              0, INT32_MAX, menuRowHeight);
  if (menuTouch != MappedInputManager::RowTouch::None) {
    const int touchedIndex =
        metrics.homeContinueReadingInMenu ? menuRow : menuRow + static_cast<int>(recentBooks.size());
    if (menuTouch == MappedInputManager::RowTouch::Down) {
      if (selectorIndex != touchedIndex) {
        selectorIndex = touchedIndex;
        requestUpdate();
      }
    } else {
      selectorIndex = touchedIndex;
      haptic_feedback::touchAction();
      activateSelection();
    }
    return;
  }

  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    activateSelection();
  }
}

void HomeActivity::render(RenderLock&&) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const auto pageWidth = renderer.getScreenWidth();
  const auto pageHeight = renderer.getScreenHeight();
  // Content columns clear the bezel insets on rounded panels. The header
  // self-insets in drawHeader, so only the cover/menu need it here.
  const Rect content = UITheme::getInstance().getContentArea(renderer);

  if (coverGridUi) {
    const auto drawGrid = [&] {
      renderer.clearScreen();
      coverGridUi->setSelection(selectorIndex);
      UITheme::getInstance().drawCoverGridHome(*coverGridUi);
      // Front Left/Right walk the tabs, so their hints read Left/Right; the
      // side page buttons (unhinted) walk the covers.
      const auto labels = mappedInput.mapLabels(hasContinueReading ? tr(STR_RESUME) : "", tr(STR_SELECT),
                                                tr(STR_DIR_LEFT), tr(STR_DIR_RIGHT));
      GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
    };
    struct GridBackdropCtx {
      CoverGridHomeUi* ui;
      const decltype(drawGrid)& draw;
    } gridBackdrop{coverGridUi.get(), drawGrid};
    const auto prepareGridBackdrop = [](void* raw) {
      auto* c = static_cast<GridBackdropCtx*>(raw);
      c->ui->refreshCoverPaths();
      c->draw();
    };

    // On warm visits, resolve covers before the first grid draw so Home paints once.
    if (coverGridUi->hasThumbHeight() && !recentsLoaded && !recentsLoading) {
      loadRecentCovers(coverGridUi->thumbHeightFor(), prepareGridBackdrop, &gridBackdrop);
      coverGridUi->refreshCoverPaths();
    }
    drawGrid();
    // On cold boot or orientation change, drawGrid() discovers the slot height.
    // Resolve covers for the new height and redraw into the framebuffer before
    // touching the panel.
    const bool heightChanged = coverGridUi->takeThumbHeightChanged();
    if (heightChanged) {
      coverGridUi->refreshCoverPaths();
      recentsLoaded = false;
    }
    if (!recentsLoaded && !recentsLoading) {
      // drawGrid() just populated the framebuffer above, so no extra backdrop draw is needed.
      const bool coversChanged = loadRecentCovers(coverGridUi->thumbHeightFor());
      if (coversChanged || heightChanged) {
        coverGridUi->refreshCoverPaths();
        drawGrid();
        if (coverGridUi->takeThumbHeightChanged()) {
          coverGridUi->refreshCoverPaths();
          recentsLoaded = false;
          requestUpdate();
        }
      }
    }
    renderer.displayBuffer(cleanInitialRefresh && !firstRenderDone ? HalDisplay::HALF_REFRESH
                                                                   : HalDisplay::FAST_REFRESH);
    firstRenderDone = true;
    return;
  }

  const auto drawStandardHome = [&] {
    renderer.clearScreen();
    // A cover snapshot from the other output polarity holds the other byte form (night mode keeps images pre-inverted
    // so they stay positive): pasting it back after a theme switch showed the cover as a negative. Redraw it instead.
    if (coverBufferStored && coverBufferInverted != display.isInverted()) {
      freeCoverBuffer();
      coverRendered = false;
    }
    bool bufferRestored = coverRendered && coverBufferStored && restoreCoverBuffer();

    // Band spans topPadding..homeTopPadding: the cover tile starts at the fixed
    // homeTopPadding, so the height must shrink by topPadding or the band (and a
    // centered title, e.g. RoundedRaff's book title) sinks into the tile.
    // Home is the stack root: no back button in its header.
    GUI.drawHeader(renderer, Rect{0, metrics.topPadding, pageWidth, metrics.homeTopPadding - metrics.topPadding},
                   metrics.homeContinueReadingInMenu && !recentBooks.empty() ? recentBooks[0].title.c_str() : nullptr,
                   nullptr, false);

    // Record the tile rect so storeCoverBuffer (called from the theme) knows
    // which sub-region of the framebuffer to snapshot. ~16 KB in Portrait
    // instead of the 48 KB full framebuffer the previous bind captured.
    coverRectX = content.x;
    coverRectY = metrics.homeTopPadding;
    coverRectW = content.width;
    coverRectH = metrics.homeCoverTileHeight;

    GUI.drawRecentBookCover(renderer,
                            Rect{content.x, metrics.homeTopPadding, content.width, metrics.homeCoverTileHeight},
                            recentBooks, selectorIndex, coverRendered, coverBufferStored, bufferRestored,
                            std::bind(&HomeActivity::storeCoverBuffer, this), continueReadingProgress);

    // Build menu items dynamically
    std::vector<const char*> menuItems = {tr(STR_BROWSE_FILES), tr(STR_LIBRARY), tr(STR_FILE_TRANSFER),
                                          tr(STR_SETTINGS_TITLE)};
    std::vector<UIIcon> menuIcons = {Folder, Library, Transfer, Settings};

    if (slotItem() != HomeMenuItem::NONE) {
      menuItems.insert(menuItems.begin() + 2, hasPlugins ? tr(STR_PLUGINS) : tr(STR_OPDS_BROWSER));
      menuIcons.insert(menuIcons.begin() + 2, hasPlugins ? Plugins : Book);
    }

    if (metrics.homeContinueReadingInMenu && !recentBooks.empty()) {
      // Insert Continue Reading at the top if enabled in theme
      menuItems.insert(menuItems.begin(), tr(STR_CONTINUE_READING));
      menuIcons.insert(menuIcons.begin(), Book);
    }

    GUI.drawButtonMenu(
        renderer,
        Rect{content.x, metrics.homeTopPadding + metrics.homeCoverTileHeight + metrics.homeMenuTopOffset, content.width,
             pageHeight - (metrics.headerHeight + metrics.homeTopPadding + metrics.verticalSpacing +
                           metrics.homeMenuTopOffset + metrics.buttonHintsHeight)},
        static_cast<int>(menuItems.size()),
        metrics.homeContinueReadingInMenu ? selectorIndex : selectorIndex - recentBooks.size(),
        [&menuItems](int index) { return std::string(menuItems[index]); },
        [&menuIcons](int index) { return menuIcons[index]; });

    const auto labels = mappedInput.mapLabels(recentBooks.empty() ? "" : tr(STR_RESUME), tr(STR_SELECT), tr(STR_DIR_UP),
                                              tr(STR_DIR_DOWN));
    GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  };

  const int themeThumbHeight = GUI.homeCoverThumbHeight(renderer);
  const int targetThumbHeight = themeThumbHeight > 0 ? themeThumbHeight : metrics.homeCoverHeight;
  if ((!recentsLoaded || loadedThumbHeight != targetThumbHeight) && !recentsLoading) {
    bool backdropDrawn = false;
    struct StandardBackdropCtx {
      const decltype(drawStandardHome)& draw;
      bool& drawn;
    } standardBackdrop{drawStandardHome, backdropDrawn};
    const bool coversChanged = loadRecentCovers(
        targetThumbHeight,
        [](void* raw) {
          auto* c = static_cast<StandardBackdropCtx*>(raw);
          c->drawn = true;
          c->draw();
        },
        &standardBackdrop);
    if (coversChanged || backdropDrawn) {
      freeCoverBuffer();
      coverRendered = false;
    }
  }

  drawStandardHome();
  renderer.displayBuffer(cleanInitialRefresh && !firstRenderDone ? HalDisplay::HALF_REFRESH : HalDisplay::FAST_REFRESH);
  firstRenderDone = true;
}

void HomeActivity::onRecentBookSelected(const std::string& path) { activityManager.goToReader(path); }

void HomeActivity::onFileBrowserOpen() { activityManager.goToFileBrowser(); }

void HomeActivity::onLibraryOpen() { activityManager.goToLibrary(); }

void HomeActivity::onSettingsOpen() { activityManager.goToSettings(); }

void HomeActivity::onFileTransferOpen() { activityManager.goToFileTransfer(); }

void HomeActivity::onOpdsBrowserOpen() { activityManager.goToBrowser(); }

void HomeActivity::onPluginsOpen() { activityManager.goToPlugins(); }
