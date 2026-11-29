/**
 * XtcReaderActivity.cpp
 *
 * XTC ebook reader activity implementation
 * Displays pre-rendered XTC pages on e-ink display
 */

#include "XtcReaderActivity.h"

#include <Arduino.h>
#include <FontCacheManager.h>
#include <FsHelpers.h>
#include <GfxRenderer.h>
#include <HalStorage.h>
#include <I18n.h>
#include <Memory.h>

#include <algorithm>

#include "CrossPointSettings.h"
#include "CrossPointState.h"
#include "KOReaderCredentialStore.h"
#include "KOReaderSyncActivity.h"
#include "MappedInputManager.h"
#include "ProgressFile.h"
#include "ReaderUtils.h"
#include "SdCardFontSystem.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "util/ScreenshotUtil.h"

bool XtcReaderActivity::loadBook() {
  xtc = makeUniqueNoThrow<Xtc>(bookPath, "/.crosspoint");
  if (!xtc) {
    LOG_ERR("READER", "Failed to allocate XTC object");
    return false;
  }
  if (xtc->load()) {
    sdFontSystem.setCjkFallbackNeeded(renderer, CjkScript::None);
    return true;
  }
  LOG_ERR("READER", "Failed to load XTC");
  xtc.reset();
  return false;
}

void XtcReaderActivity::onReaderEnter() {
  // Press-driven entry leaves a release pending; release/touch-driven entry does not.
  ignoreNextConfirmRelease = mappedInput.isPressed(MappedInputManager::Button::Confirm);
  xtc->setupCacheDir();

  // Smart sync moves to another device's position without asking, before the saved one is read.
  if (KOREADER_STORE.getSyncBehavior() == KOReaderSyncBehavior::SMART) writeSyncedPosition();
  // Load saved progress
  loadProgress();
  loadCachedBookmarks();
}

void XtcReaderActivity::onReaderExit() {
  freePageBuffer();
  xtc.reset();
}

void XtcReaderActivity::readerLoop() {
  // Auto-dismiss the bookmark toast.
  if (expireBookmarkMessage()) requestUpdate();

  if (!xtc) {
    return;
  }

  const auto touch = ReaderUtils::detectTouchPageTurn(renderer, mappedInput);

  clearEndOfBookOptionsIfNeeded();

  // While the end screen suggestion menu is showing it owns Confirm/Back/navigation
  // input. Anything it doesn't handle (e.g. long-press Back to the file browser) falls
  // through to the regular handlers below; page turns are absorbed by the end-of-book
  // block.
  if (endOfBookMenuActive()) {
    handleEndOfBookMenu();
    return;
  }

  // Open the reader menu on Confirm (swallow the release that opened the book from the library),
  // or on the touch menu gesture.
  if (handleMenuInput(ReaderUtils::isTouchMenuGesture(renderer, mappedInput))) return;

  if (handleBackNavigation()) return;

  auto [prevTriggered, nextTriggered, fromTilt] = ReaderUtils::detectPageTurn(mappedInput);
  prevTriggered = prevTriggered || touch.prev;
  nextTriggered = nextTriggered || touch.next;
  if (!prevTriggered && !nextTriggered) {
    return;
  }

  // At end of the book with no suggestion menu, forward button goes home and back
  // button returns to last page
  if (handleEndOfBookPageTurn(prevTriggered, nextTriggered)) return;

  const unsigned long heldMs = (touch.prev || touch.next) ? touch.heldMs : mappedInput.getHeldTime();
  const bool skipPages =
      !fromTilt && SETTINGS.longPressButtonBehavior == SETTINGS.CHAPTER_SKIP && heldMs >= ReaderUtils::SKIP_HOLD_MS;
  const int skipAmount = skipPages ? 10 : 1;

  const uint32_t before = currentPage;
  if (prevTriggered) {
    if (currentPage >= static_cast<uint32_t>(skipAmount)) {
      currentPage -= skipAmount;
    } else {
      currentPage = 0;
    }
  } else if (nextTriggered) {
    currentPage += skipAmount;
    if (currentPage >= xtc->getPageCount()) {
      currentPage = xtc->getPageCount();  // Allow showing "End of book"
    }
  }
  const bool changed = currentPage != before;
  // A skip is navigation, not reading: it never counts toward session dwell.
  notePageTurn(!skipPages && !prevTriggered, changed);
  if (changed && (touch.prev || touch.next)) haptic_feedback::touchAction(skipPages);
  requestUpdate();
}

void XtcReaderActivity::onReturnFromEndOfBook() { currentPage = xtc->getPageCount() > 0 ? xtc->getPageCount() - 1 : 0; }

void XtcReaderActivity::render(RenderLock&&) {
  if (!xtc) {
    return;
  }

  // Bounds check
  if (currentPage >= xtc->getPageCount()) {
    renderEndOfBook("XTC");
    return;
  }

  updateBookmarkFlag();
  renderPage();
  saveProgress();

  if (pendingScreenshot) {
    pendingScreenshot = false;
    ScreenshotUtil::takeScreenshot(renderer);
  }
  if (showBookmarkMessage) {
    GUI.drawPopup(renderer, bookmarkRemoved ? tr(STR_BOOKMARK_REMOVED) : tr(STR_BOOKMARK_ADDED));
  }
}

std::vector<manga::TocEntry> XtcReaderActivity::chapters() const {
  std::vector<manga::TocEntry> list;
  if (!xtc || !xtc->hasChapters()) return list;
  const auto& source = xtc->getChapters();
  list.reserve(source.size());
  for (const auto& chapter : source) list.push_back({chapter.startPage, chapter.name});
  return list;
}

void XtcReaderActivity::launchMenu() {
  if (!xtc) return;
  // Free the ~50KB page buffer while the menu is on top: the reader doesn't render underneath a
  // pushed activity, and holding it left too little heap for the menu to load the (Japanese)
  // title glyphs -- the header rendered blank. render() re-allocates it on return. Take the
  // render lock so the render task can't be mid-use of the buffer when it's freed.
  if (!psramPageBuffer) {  // a PSRAM buffer costs the menu nothing
    RenderLock lock;
    freePageBuffer();
  }
  const int totalPages = static_cast<int>(xtc->getPageCount());
  const int curPage = static_cast<int>(currentPage) + 1;
  const int bookProgressPercent = totalPages > 0 ? static_cast<int>((currentPage + 1) * 100 / totalPages) : 0;
  const bool hasChapters = xtc->hasChapters() && !xtc->getChapters().empty();

  // imageReaderMinimal=true builds the compact XTC menu (chapter-if-present, Go-to-page,
  // bookmarks, screenshot, clear cache). hasFootnotes is repurposed as "has chapters" there.
  startActivityForResult(
      std::make_unique<EpubReaderMenuActivity>(renderer, mappedInput, xtc->getTitle(), curPage, totalPages,
                                               bookProgressPercent, SETTINGS.orientation, /*hasFootnotes=*/hasChapters,
                                               /*hasBookmarks=*/!cachedBookmarks.empty(), /*hasWordLookup=*/false,
                                               /*verticalEnabled=*/false, /*furiganaEnabled=*/true,
                                               /*hasPageText=*/false, /*imageReaderMinimal=*/true),
      [this](const ActivityResult& result) {
        if (!result.isCancelled) {
          const auto& menu = std::get<MenuResult>(result.data);
          onReaderMenuConfirm(static_cast<EpubReaderMenuActivity::MenuAction>(menu.action));
        }
        requestUpdate();
      });
}

void XtcReaderActivity::onReaderMenuConfirm(EpubReaderMenuActivity::MenuAction action) {
  if (handlePagedMenuAction(action)) return;
  switch (action) {
    case EpubReaderMenuActivity::MenuAction::DELETE_CACHE: {
      if (xtc) {
        const std::string cachePath = xtc->getCachePath();
        if (Storage.exists(cachePath.c_str())) Storage.removeDir(cachePath.c_str());
      }
      onGoHome();
      return;
    }
    default:
      break;
  }
}

XtcReaderActivity::StatusBarInfo XtcReaderActivity::getStatusBarInfo() const {
  const auto sb = SETTINGS.statusBarSpec();
  const int bookPageCount = static_cast<int>(xtc->getPageCount());
  const int bookPage = static_cast<int>(currentPage) + 1;
  std::string title = sb.titleMode == CrossPointSettings::STATUS_BAR_TITLE::BOOK_TITLE ? xtc->getTitle() : "";

  if (!xtc->hasChapters()) {
    return StatusBarInfo{bookPage, bookPageCount, std::move(title)};
  }

  const auto& chapters = xtc->getChapters();
  const auto chapterIt = std::find_if(chapters.begin(), chapters.end(), [this](const xtc::ChapterInfo& chapter) {
    return currentPage >= chapter.startPage && currentPage <= chapter.endPage;
  });

  if (chapterIt == chapters.end() || chapterIt->endPage < chapterIt->startPage) {
    return StatusBarInfo{bookPage, bookPageCount, std::move(title)};
  }

  if (sb.titleMode == CrossPointSettings::STATUS_BAR_TITLE::CHAPTER_TITLE) {
    title = chapterIt->name.empty() ? tr(STR_UNNAMED) : chapterIt->name;
  }

  return StatusBarInfo{static_cast<int>(currentPage - chapterIt->startPage) + 1,
                       static_cast<int>(chapterIt->endPage - chapterIt->startPage) + 1, std::move(title)};
}

void XtcReaderActivity::renderStatusBarOverlay(const StatusBarOverlayPosition position) const {
  const auto sb = SETTINGS.statusBarSpec();
  const bool drawBottom = sb.xtcMode == CrossPointSettings::XTC_STATUS_BAR_MODE::XTC_STATUS_BAR_BOTTOM &&
                          position == StatusBarOverlayPosition::Bottom;
  const bool drawTop = sb.xtcMode == CrossPointSettings::XTC_STATUS_BAR_MODE::XTC_STATUS_BAR_TOP &&
                       position == StatusBarOverlayPosition::Top;
  if (!drawBottom && !drawTop) {
    return;
  }

  const int statusBarHeight = UITheme::getInstance().getStatusBarHeight();
  if (statusBarHeight <= 0) {
    return;
  }

  int orientedMarginTop, orientedMarginRight, orientedMarginBottom, orientedMarginLeft;
  renderer.getOrientedViewableTRBL(&orientedMarginTop, &orientedMarginRight, &orientedMarginBottom,
                                   &orientedMarginLeft);

  int clearY;
  int paddingBottom = 0;
  if (position == StatusBarOverlayPosition::Bottom) {
    clearY = renderer.getScreenHeight() - orientedMarginBottom - statusBarHeight - 4;
    if (clearY < 0) {
      clearY = 0;
    }
  } else {
    clearY = orientedMarginTop;
    paddingBottom = renderer.getScreenHeight() - statusBarHeight - orientedMarginBottom - orientedMarginTop - 4;
  }
  const int clearHeight = position == StatusBarOverlayPosition::Bottom
                              ? renderer.getScreenHeight() - orientedMarginBottom - clearY
                              : statusBarHeight + 4;
  if (clearHeight > 0) {
    renderer.fillRect(0, clearY, renderer.getScreenWidth(), clearHeight, false);
  }

  const int pageCount = static_cast<int>(xtc->getPageCount());
  const int displayPage = static_cast<int>(currentPage) + 1;
  const float progress = pageCount > 0 ? (static_cast<float>(displayPage) * 100.0f) / pageCount : 0.0f;
  const auto pageInfo = getStatusBarInfo();
  GUI.drawStatusBar(renderer, progress, pageInfo.currentPage, pageInfo.pageCount, pageInfo.title, paddingBottom);
}

void XtcReaderActivity::freePageBuffer() {
  if (psramPageBuffer) {
    psramPageBuffer.reset();
  } else {
    free(pageBuffer);
  }
  pageBuffer = nullptr;
  pageBufferSize = 0;
}

bool XtcReaderActivity::ensurePsramPageBuffer(const size_t needed) {
  if (psramPageBuffer && pageBufferSize >= needed) return true;
  auto buffer = HalMemory::allocatePsram(needed);  // null without PSRAM
  if (!buffer) return false;
  freePageBuffer();
  psramPageBuffer = std::move(buffer);
  pageBuffer = psramPageBuffer.get();
  pageBufferSize = needed;
  return true;
}

// Allocate the page buffer once (or grow it if a later page is somehow larger). After the library
// warmed the font caches the biggest free block can be smaller than the buffer, so reclaim the
// font decompressor's hot-group + glyph slab first to coalesce the heap (same as the EPUB build
// path); doing it once here, not per page turn, keeps turns fast. Fonts re-warm lazily.
bool XtcReaderActivity::ensurePageBuffer(size_t needed) {
  if (pageBuffer && pageBufferSize >= needed) return true;
  freePageBuffer();
  if (auto* fcm = renderer.getFontCacheManager()) {
    if (ESP.getMaxAllocHeap() < needed + 8 * 1024) {
      fcm->releaseAllFontMemory();
      LOG_INF("XTR", "Freed font memory for page buffer: maxAlloc=%u (need %lu)", ESP.getMaxAllocHeap(),
              static_cast<unsigned long>(needed));
    }
  }
  pageBuffer = static_cast<uint8_t*>(malloc(needed));
  if (!pageBuffer) return false;
  pageBufferSize = needed;
  return true;
}

void XtcReaderActivity::renderPage() {
  const ReaderUtils::ReaderRefreshScope readerRefresh;
  const uint16_t pageWidth = xtc->getPageWidth();
  const uint16_t pageHeight = xtc->getPageHeight();
  const uint8_t bitDepth = xtc->getBitDepth();

  // XTG (1-bit): Row-major, ((width+7)/8) * height bytes, held whole.
  // XTH (2-bit): Two column-major bit planes of width * ((height + 7) / 8) bytes each. Only the
  // first plane is held; the second is streamed from SD for each drawing pass, because the whole
  // page is larger than the biggest free block on a warm heap. With PSRAM the whole page is held.
  const size_t planeSize = static_cast<size_t>(pageWidth) * ((static_cast<size_t>(pageHeight) + 7) / 8);
  const size_t pageSize = bitDepth == 2 ? 2 * planeSize : ((pageWidth + 7) / 8) * pageHeight;

  // Reuse a single page buffer for the whole session (allocated on first render, see
  // ensurePageBuffer()) instead of a large malloc/free on every page turn.
  const bool wholePage = ensurePsramPageBuffer(pageSize);
  const size_t neededSize = wholePage || bitDepth != 2 ? pageSize : planeSize;
  if (!wholePage && !ensurePageBuffer(neededSize)) {
    LOG_ERR("XTR", "Failed to allocate page buffer (%lu bytes, maxAlloc=%u)", neededSize, ESP.getMaxAllocHeap());
    renderer.clearScreen();
    renderer.drawCenteredText(UI_12_FONT_ID, 300, tr(STR_MEMORY_ERROR), true, EpdFontFamily::BOLD);
    renderer.displayBuffer();
    return;
  }

  // Load page data
  size_t bytesRead = 0;
  uint8_t* const buffer = pageBuffer;
  const xtc::XtcError loadError = xtc->loadPageStreaming(
      currentPage,
      [buffer, &bytesRead](const uint8_t* data, size_t size, size_t offset) {
        memcpy(buffer + offset, data, size);
        bytesRead = offset + size;
      },
      2048, nullptr, nullptr, 0, neededSize);
  if (loadError != xtc::XtcError::OK || bytesRead != neededSize) {
    LOG_ERR("XTR", "Failed to load page %lu: bufferSize=%lu bitDepth=%u error=%s", currentPage, neededSize, bitDepth,
            xtc::errorToString(loadError));
    renderer.clearScreen();
    renderer.drawCenteredText(UI_12_FONT_ID, 300, tr(STR_PAGE_LOAD_ERROR), true, EpdFontFamily::BOLD);
    renderer.displayBuffer();
    return;
  }

  // Clear screen first
  renderer.clearScreen();

  // Copy page bitmap using GfxRenderer's drawPixel
  // XTC/XTCH pages are pre-rendered with status bar included, so render full page
  const uint16_t maxSrcY = pageHeight;

  if (bitDepth == 2) {
    // XTH 2-bit mode: pixel value = (bit1 << 1) | bit2, 0=White, 1=Dark Grey, 2=Light Grey,
    // 3=Black. Columns run right to left, 8 vertical pixels per byte, MSB = topmost.
    // Each pass takes plane 2 (held with PSRAM, else streamed) and combines it bytewise with plane 1:
    //   any ink (value >= 1)    = bit1 | bit2
    //   dark gray (value 1)     = ~bit1 & bit2
    //   any gray (value 1 or 2) = bit1 ^ bit2
    enum class Pass : uint8_t { Ink, DarkGray, AnyGray };
    struct PassCtx {
      GfxRenderer* renderer;
      const uint8_t* plane1;
      size_t planeSize;
      size_t colBytes;
      uint16_t pageWidth;
      uint16_t pageHeight;
      Pass pass;
      bool state;
    };
    PassCtx ctx{&renderer, pageBuffer, planeSize, (pageHeight + 7u) / 8u, pageWidth, pageHeight, Pass::Ink, true};
    const auto combine = [](PassCtx* c, const uint8_t* data, const size_t size, const size_t offset) {
      for (size_t i = 0; i < size; i++) {
        const size_t index = offset + i - c->planeSize;
        const uint8_t bit1 = c->plane1[index], bit2 = data[i];
        const uint8_t mask = c->pass == Pass::Ink        ? (bit1 | bit2)
                             : c->pass == Pass::DarkGray ? static_cast<uint8_t>(~bit1 & bit2)
                                                         : static_cast<uint8_t>(bit1 ^ bit2);
        if (!mask) continue;
        const uint16_t x = c->pageWidth - 1 - index / c->colBytes;
        const uint16_t y0 = (index % c->colBytes) * 8;
        for (uint8_t bit = 0; bit < 8; bit++) {
          if ((mask & (0x80 >> bit)) && y0 + bit < c->pageHeight) c->renderer->drawPixel(x, y0 + bit, c->state);
        }
      }
    };
    const auto drawPass = [&](const Pass pass, const bool state) -> bool {
      ctx.pass = pass;
      ctx.state = state;
      if (wholePage) {
        combine(&ctx, pageBuffer + planeSize, planeSize, planeSize);
        return true;
      }
      const xtc::XtcError err = xtc->loadPageStreaming(
          currentPage,
          [c = &ctx, &combine](const uint8_t* data, size_t size, size_t offset) { combine(c, data, size, offset); },
          2048, nullptr, nullptr, planeSize, planeSize);
      if (err != xtc::XtcError::OK) LOG_ERR("XTR", "Plane 2 stream failed: %s", xtc::errorToString(err));
      return err == xtc::XtcError::OK;
    };

    // Optimized grayscale rendering without storeBwBuffer (saves 48KB peak memory)
    // Flow: BW display → LSB/MSB passes → grayscale display → re-render BW for next frame
    // Once the base is on screen a later failed pass only leaves a gray layer incomplete, which
    // the next page turn redraws.
    if (!drawPass(Pass::Ink, true)) {
      renderer.clearScreen();
      renderer.drawCenteredText(UI_12_FONT_ID, 300, tr(STR_PAGE_LOAD_ERROR), true, EpdFontFamily::BOLD);
      renderer.displayBuffer();
      return;
    }
    ReaderUtils::displayGrayBaseWithRefreshCycle(renderer, pagesUntilFullRefresh);

    // LSB buffer marks dark gray, MSB buffer marks both grays (in the LUT a 0 bit applies the
    // gray effect). A failed stream still shows what was drawn, as the page did before.
    auto drawPlane = [&](const GfxRenderer::RenderMode plane) {
      drawPass(plane == GfxRenderer::GRAYSCALE_LSB ? Pass::DarkGray : Pass::AnyGray, false);
      return true;
    };
    renderer.drawGrayPlanes(drawPlane, 0x00);

    // Re-render BW to the framebuffer for the next frame, instead of restoreBwBuffer.
    renderer.clearScreen();
    drawPass(Pass::Ink, true);

    // Cleanup grayscale buffers with current frame buffer
    renderer.cleanupGrayscaleWithFrameBuffer();

    LOG_DBG("XTR", "Rendered page %lu/%lu (2-bit grayscale)", currentPage + 1, xtc->getPageCount());
    markPageRendered();
    return;
  } else {
    // 1-bit mode: 8 pixels per byte, MSB first
    const size_t srcRowBytes = (pageWidth + 7) / 8;  // 60 bytes for 480 width

    for (uint16_t srcY = 0; srcY < maxSrcY; srcY++) {
      const size_t srcRowStart = srcY * srcRowBytes;

      for (uint16_t srcX = 0; srcX < pageWidth; srcX++) {
        // Read source pixel (MSB first, bit 7 = leftmost pixel)
        const size_t srcByte = srcRowStart + srcX / 8;
        const size_t srcBit = 7 - (srcX % 8);
        const bool isBlack = !((pageBuffer[srcByte] >> srcBit) & 1);  // XTC: 0 = black, 1 = white

        if (isBlack) {
          renderer.drawPixel(srcX, srcY, true);
        }
      }
    }
  }
  // White pixels are already cleared by clearScreen()

  // NOT freeing pageBuffer here. It is owned for the whole activity (see ensurePageBuffer's
  // comment) and released by freePageBuffer() in onExit(). A raw free() here left the pointer and
  // pageBufferSize intact, so the next page turn took ensurePageBuffer's "already big enough"
  // early return and rendered into freed memory -- heap corruption surfacing later as
  // "assert failed: multi_heap_free ... (head != NULL)". Leftover from the pre-reuse model, when
  // every page turn did its own malloc/free.

  if (SETTINGS.statusBarSpec().xtcMode == CrossPointSettings::XTC_STATUS_BAR_MODE::XTC_STATUS_BAR_TOP) {
    renderStatusBarOverlay(StatusBarOverlayPosition::Top);
  } else {
    renderStatusBarOverlay(StatusBarOverlayPosition::Bottom);
  }

  ReaderUtils::displayWithRefreshCycle(renderer, pagesUntilFullRefresh);

  LOG_DBG("XTR", "Rendered page %lu/%lu (%u-bit)", currentPage + 1, xtc->getPageCount(), bitDepth);
  markPageRendered();
}

void XtcReaderActivity::saveProgress() const {
  uint8_t data[4];
  data[0] = currentPage & 0xFF;
  data[1] = (currentPage >> 8) & 0xFF;
  data[2] = (currentPage >> 16) & 0xFF;
  data[3] = (currentPage >> 24) & 0xFF;
  if (!ProgressFile::writeAtomic(xtc->getCachePath(), data, sizeof(data))) {
    LOG_ERR("XTR", "Failed to save progress: page %lu", currentPage);
  }
}

void XtcReaderActivity::loadProgress() {
  HalFile f;
  if (Storage.openFileForRead("XTR", xtc->getCachePath() + "/progress.bin", f)) {
    uint8_t data[4];
    if (f.read(data, 4) == 4) {
      currentPage = data[0] | (data[1] << 8) | (data[2] << 16) | (data[3] << 24);
      LOG_DBG("XTR", "Loaded progress: page %lu", currentPage);

      // Validate page number
      if (currentPage >= xtc->getPageCount()) {
        currentPage = 0;
      }
    }
    f.close();
  }
}
