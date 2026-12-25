#include "PdfReaderActivity.h"

#if CROSSPOINT_BOOK_MODULES

#include <BitmapHelpers.h>
#include <I18n.h>
#include <Memory.h>

#include <algorithm>
#include <cmath>

#include "CrossPointSettings.h"
#include "EpubReaderPercentSelectionActivity.h"
#include "PdfReaderChapterSelectionActivity.h"
#include "ProgressFile.h"
#include "ReaderUtils.h"
#include "SettingLabels.h"
#include "activities/RenderLock.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "util/BookModuleError.h"

namespace {
constexpr const char* TAG = "PDFR";
constexpr uint16_t LAST_VIEW = UINT16_MAX;
constexpr uint8_t WHITE = 3;
// A whole page is rendered at once up to this size, so that its other views come without waiting.
constexpr int MAX_IMAGE_BYTES = 1536 * 1024;
// Left for the module, which needs a few megabytes for a scanned page.
constexpr size_t PSRAM_RESERVE = 2560 * 1024;
// Text cut by the end of a view is repeated at the start of the next.
constexpr int VIEW_OVERLAP = 24;
constexpr int STATUS_BAR_GAP = 6;
// A page that is only this much too high is shown whole.
constexpr float SPLIT_FROM = 1.15f;
// Pages with little on them are not enlarged beyond their neighbors.
constexpr float MIN_CONTENT_WIDTH = 0.6f;
}  // namespace

bool PdfReaderActivity::loadBook() {
  auto loaded = makeUniqueNoThrow<Pdf>(bookPath);
  if (!loaded) {
    LOG_ERR(TAG, "OOM: PDF book");
    loadError = BookModule::Error::OutOfMemory;
    return false;
  }
  loadError = loaded->load();
  if (loadError != BookModule::Error::None) return false;
  if (loaded->loadDetails() != BookModule::Error::None) LOG_ERR(TAG, "No title and chapters");
  pdf = std::move(loaded);

  if (!Pdf::loadProgress(pdf->getCachePath(), progress)) progress = {};
  if (progress.page >= pdf->getPageCount()) progress.page = pdf->getPageCount() - 1;
  if (progress.viewMode >= static_cast<uint8_t>(ViewMode::COUNT)) progress.viewMode = 0;
  return true;
}

bool PdfReaderActivity::handleLoadFailure() {
  if (loadError == BookModule::Error::None) return false;
  const char* options[] = {I18N.get(StrId::STR_OK_BUTTON)};
  popup.showMessage("", I18N.get(bookModuleErrorText(loadError)), options, 1, 0, [](int) {});
  requestUpdate();
  return true;
}

void PdfReaderActivity::applyInitialOrientation() {
  ReaderActivity::applyInitialOrientation();
  appliedOrientation = SETTINGS.orientation;
}

void PdfReaderActivity::discardImages() {
  layout = nextLayout = {};
  shown.reset();
  next.reset();
}

bool PdfReaderActivity::handleFormatInput() {
  if (popup.isActive()) {
    popup.handleInput(mappedInput, [this] { requestUpdate(); });
    // The message about a failed load is all there is to see.
    if (!pdf && !popup.isActive()) finish();
    return true;
  }
  if (!pdf) return true;
  if (appliedOrientation != SETTINGS.orientation) {  // also changed outside the reader
    RenderLock lock(*this);
    applyInitialOrientation();
    discardImages();
    requestUpdate();
  }
  if (isAtEndOfBook()) return false;
  const bool touchMenu = ReaderUtils::isTouchMenuGesture(renderer, mappedInput);
  if (!touchMenu && !mappedInput.wasReleased(MappedInputManager::Button::Confirm)) return false;
  if (touchMenu) haptic_feedback::touchAction();
  openMenu();
  return true;
}

void PdfReaderActivity::openMenu() {
  struct Item {
    StrId label;
    void (PdfReaderActivity::*action)();
  };
  static constexpr Item ITEMS[] = {{StrId::STR_SELECT_CHAPTER, &PdfReaderActivity::selectChapter},
                                   {StrId::STR_GO_TO_PERCENT, &PdfReaderActivity::selectPercent},
                                   {StrId::STR_PDF_VIEW, &PdfReaderActivity::selectViewMode},
                                   {StrId::STR_ORIENTATION, &PdfReaderActivity::selectOrientation}};
  const int first = pdf->getChapters().empty() ? 1 : 0;
  StrId labels[std::size(ITEMS)];
  const int count = static_cast<int>(std::size(ITEMS)) - first;
  for (int i = 0; i < count; i++) labels[i] = ITEMS[first + i].label;
  popup.show(StrId::STR_READER_MENU, labels, count, 0,
             [this, first](const int index) { (this->*ITEMS[first + index].action)(); });
  requestUpdate();
}

void PdfReaderActivity::goToPage(const uint32_t page) {
  RenderLock lock(*this);
  progress.page = std::min(page, pdf->getPageCount() - 1);
  progress.view = 0;
}

void PdfReaderActivity::selectChapter() {
  startActivityForResult(std::make_unique<PdfReaderChapterSelectionActivity>(renderer, mappedInput, pdf, progress.page),
                         [this](const ActivityResult& result) {
                           if (!result.isCancelled) goToPage(std::get<PageResult>(result.data).page);
                           requestUpdate();
                         });
}

void PdfReaderActivity::selectPercent() {
  startActivityForResult(
      std::make_unique<EpubReaderPercentSelectionActivity>(renderer, mappedInput, getProgressPercent()),
      [this](const ActivityResult& result) {
        if (!result.isCancelled) {
          goToPage(static_cast<uint64_t>(pdf->getPageCount()) * std::get<PercentResult>(result.data).percent / 100);
        }
        requestUpdate();
      });
}

void PdfReaderActivity::selectViewMode() {
  // The modes, with and without the page's margins.
  static constexpr StrId LABELS[] = {StrId::STR_PDF_FIT_WIDTH, StrId::STR_PDF_FIT_PAGE, StrId::STR_PDF_TWO_COLUMNS,
                                     StrId::STR_PDF_WHOLE_PAGE};
  constexpr int WHOLE_PAGE = 3;
  popup.show(StrId::STR_PDF_VIEW, LABELS, static_cast<int>(std::size(LABELS)),
             progress.keepMargins ? WHOLE_PAGE : progress.viewMode, [this](const int index) {
               RenderLock lock(*this);
               progress.keepMargins = index == WHOLE_PAGE;
               progress.viewMode = index == WHOLE_PAGE ? static_cast<uint8_t>(ViewMode::FitPage) : index;
               progress.view = 0;
               discardImages();
             });
}

void PdfReaderActivity::selectOrientation() {
  popup.show(StrId::STR_ORIENTATION, ORIENTATION_IDS, static_cast<int>(std::size(ORIENTATION_IDS)),
             SETTINGS.orientation, [](const int index) {
               SETTINGS.orientation = index;  // applied by handleFormatInput()
               SETTINGS.saveToFile();
             });
}

bool PdfReaderActivity::pageTurn(const bool isForward) {
  if (!pdf) return false;
  RenderLock lock(*this);
  if (isForward) {
    if (isAtEndOfBook()) return false;
    if (layout.page == progress.page && progress.view + 1 < layout.views()) {
      ++progress.view;
    } else {
      ++progress.page;
      progress.view = 0;
    }
    return true;
  }
  if (progress.view > 0) {
    --progress.view;
  } else if (progress.page > 0) {
    --progress.page;
    progress.view = LAST_VIEW;
  } else {
    return false;
  }
  return true;
}

bool PdfReaderActivity::skipPages(const int amount) {
  if (!pdf) return false;
  RenderLock lock(*this);
  const int64_t target = std::clamp<int64_t>(int64_t{progress.page} + amount, 0, pdf->getPageCount());
  if (target == progress.page) return false;
  progress.page = target;
  progress.view = 0;
  return true;
}

void PdfReaderActivity::onReturnFromEndOfBook() {
  progress.page = pdf->getPageCount() - 1;
  progress.view = LAST_VIEW;
}

Rect PdfReaderActivity::pageArea() const {
  int top, right, bottom, left;
  renderer.getOrientedViewableTRBL(&top, &right, &bottom, &left);
  const int statusBar = UITheme::getStatusBarHeight();
  return Rect{left, top, renderer.getScreenWidth() - left - right,
              renderer.getScreenHeight() - top - bottom - (statusBar > 0 ? statusBar + STATUS_BAR_GAP : 0)};
}

bool PdfReaderActivity::layOut(const uint32_t page, Layout& out) {
  if (out.page == page) return true;
  out = {};
  CpmPageInfo info;
  if (pdf->pageInfo(page, info) != BookModule::Error::None) return false;
  if (progress.keepMargins) {
    info.contentX = info.contentY = 0;
    info.contentWidth = info.width;
    info.contentHeight = info.height;
  }
  const float minWidth = info.width * MIN_CONTENT_WIDTH;
  if (info.contentWidth < minWidth) {
    info.contentX = std::clamp(info.contentX - (minWidth - info.contentWidth) / 2, 0.0f, info.width - minWidth);
    info.contentWidth = minWidth;
  }

  const Rect screen = pageArea();
  const auto mode = static_cast<ViewMode>(progress.viewMode);
  const float fitWidth = screen.width / info.contentWidth;
  const float fitPage = std::min(fitWidth, screen.height / info.contentHeight);
  if (mode == ViewMode::TwoColumns) {
    out.scale = (2 * screen.width - VIEW_OVERLAP) / info.contentWidth;
    out.columns = 2;
  } else if (mode == ViewMode::FitWidth && info.contentHeight * fitWidth > screen.height * SPLIT_FROM) {
    out.scale = fitWidth;
  } else {
    out.scale = fitPage;
  }
  out.left = static_cast<int>(info.contentX * out.scale);
  out.top = static_cast<int>(info.contentY * out.scale);
  out.width = std::max(1, static_cast<int>(info.contentWidth * out.scale));
  out.height = std::max(1, static_cast<int>(info.contentHeight * out.scale));
  const int step = std::max(1, screen.height - VIEW_OVERLAP);
  out.rows = out.height <= screen.height ? 1 : (out.height - VIEW_OVERLAP + step - 1) / step;
  out.page = page;
  return true;
}

Rect PdfReaderActivity::viewArea(const Layout& layout, const Rect& screen, const int view) {
  const int column = view / layout.rows;
  const int row = view % layout.rows;
  const int spareWidth = std::max(0, layout.width - screen.width);
  const int spareHeight = std::max(0, layout.height - screen.height);
  return Rect{layout.left + (layout.columns > 1 ? spareWidth * column / (layout.columns - 1) : 0),
              layout.top + (layout.rows > 1 ? spareHeight * row / (layout.rows - 1) : 0),
              std::min(layout.width, screen.width), std::min(layout.height, screen.height)};
}

bool PdfReaderActivity::prepareImage(const Layout& layout, const Rect& view, PageImage& image) {
  if (image.page == layout.page && view.x >= image.area.x && view.y >= image.area.y &&
      view.x + view.width <= image.area.x + image.area.width &&
      view.y + view.height <= image.area.y + image.area.height) {
    return true;
  }
  image.reset();
  const bool whole = layout.width <= MAX_IMAGE_BYTES / layout.height;
  const Rect area = whole ? Rect{layout.left, layout.top, layout.width, layout.height} : view;
  image.levels = HalMemory::allocatePsram(size_t(area.width) * area.height);
  if (!image.levels) {
    LOG_ERR(TAG, "OOM: %dx%d page image", area.width, area.height);
    return false;
  }
  const uint32_t start = millis();
  const CpmPageRequest request = {layout.page,
                                  layout.scale,
                                  area.x,
                                  area.y,
                                  static_cast<uint32_t>(area.width),
                                  static_cast<uint32_t>(area.height),
                                  image.levels.get()};
  if (pdf->renderPage(request) != BookModule::Error::None) {
    image.reset();
    return false;
  }
  const uint32_t rendered = millis();

  // From here on only what the panel can show.
  const bool gray = SETTINGS.textAntiAliasing && renderer.grayscaleCapabilities().supported();
  AtkinsonDitherer levels(area.width, true);
  Atkinson1BitDitherer mono(area.width);
  uint8_t* pixel = image.levels.get();
  for (int y = 0; y < area.height; y++) {
    for (int x = 0; x < area.width; x++, pixel++) {
      *pixel = gray ? levels.processPixel(*pixel, x) : mono.processPixel(*pixel, x) * WHITE;
    }
    levels.nextRow();
    mono.nextRow();
  }
  image.page = layout.page;
  image.area = area;
  LOG_DBG(TAG, "Page %lu: %dx%d rendered in %lu ms, dithered in %lu ms", static_cast<unsigned long>(layout.page + 1),
          area.width, area.height, static_cast<unsigned long>(rendered - start),
          static_cast<unsigned long>(millis() - rendered));
  return true;
}

void PdfReaderActivity::prepareNextPage() {
  if (progress.view + 1 < layout.views() || progress.page + 1 >= pdf->getPageCount()) return;
  if (HalMemory::getPsramHeap().freeBytes < PSRAM_RESERVE + MAX_IMAGE_BYTES) return;
  if (layOut(progress.page + 1, nextLayout)) prepareImage(nextLayout, viewArea(nextLayout, pageArea(), 0), next);
}

void PdfReaderActivity::drawLevels(const PageImage& image, const Rect& view, const Rect& screen,
                                   const GfxRenderer::RenderMode mode) const {
  const int left = screen.x + (screen.width - view.width) / 2;
  const int top = screen.y + (screen.height - view.height) / 2;
  for (int y = 0; y < view.height; y++) {
    const uint8_t* row =
        image.levels.get() + size_t(view.y - image.area.y + y) * image.area.width + (view.x - image.area.x);
    for (int x = 0; x < view.width; x++) {
      if (row[x] == WHITE) continue;
      if (mode == GfxRenderer::BW) {
        renderer.drawPixel(left + x, top + y, true);
        continue;
      }
      const auto plane = grayPlanePixel(row[x], mode == GfxRenderer::GRAYSCALE_MSB, false);
      if (plane.write) renderer.drawPixel(left + x, top + y, plane.black);
    }
  }
}

void PdfReaderActivity::drawStatusBar() const {
  if (UITheme::getStatusBarHeight() <= 0) return;
  const auto titleMode = SETTINGS.statusBarSpec().titleMode;
  std::string title = titleMode == CrossPointSettings::STATUS_BAR_TITLE::HIDE_TITLE ? "" : pdf->getTitle();
  if (titleMode == CrossPointSettings::STATUS_BAR_TITLE::CHAPTER_TITLE) {
    for (const auto& chapter : pdf->getChapters()) {
      const size_t start = chapter.title.find_first_not_of(' ');  // titles are indented by level
      if (chapter.page <= progress.page && start != std::string::npos) title = chapter.title.substr(start);
    }
  }
  const int page = static_cast<int>(progress.page) + 1;
  const int count = static_cast<int>(pdf->getPageCount());
  GUI.drawStatusBar(renderer, page * 100.0f / count, page, count, title);
}

void PdfReaderActivity::display(const PageImage& image, const Rect& view, const Rect& screen) {
  const ReaderUtils::ReaderRefreshScope readerRefresh;
  const auto drawBase = [&] {
    renderer.clearScreen();
    drawLevels(image, view, screen, GfxRenderer::BW);
    drawStatusBar();
  };
  drawBase();
  const auto grayscale = renderer.grayscaleCapabilities();
  if (!SETTINGS.textAntiAliasing || !grayscale.supported()) {
    ReaderUtils::displayWithRefreshCycle(renderer, pagesUntilFullRefresh);
    return;
  }

  // Every gray starts as black in the base and is lightened by the planes.
  if (pagesUntilFullRefresh <= 1) {
    if (grayscale.base == HalDisplay::GrayscaleBase::Combined) {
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
  for (const auto mode : {GfxRenderer::GRAYSCALE_LSB, GfxRenderer::GRAYSCALE_MSB}) {
    renderer.clearScreen(0x00);
    drawLevels(image, view, screen, mode);
    if (mode == GfxRenderer::GRAYSCALE_LSB) {
      renderer.copyGrayscaleLsbBuffers();
    } else {
      renderer.copyGrayscaleMsbBuffers();
    }
  }
  renderer.displayGrayBuffer();
  drawBase();
  renderer.cleanupGrayscaleWithFrameBuffer();
}

void PdfReaderActivity::render(RenderLock&& lock) {
  if (popup.isActive()) {
    if (!pdf) renderer.clearScreen();
    popup.processRender(renderer, mappedInput);
    return;
  }
  if (!pdf) return;
  ReaderActivity::render(std::move(lock));
}

void PdfReaderActivity::renderBook() {
  if (next.page == progress.page) {
    layout = nextLayout;
    shown = std::move(next);
    next.reset();
  } else if (shown.page != progress.page) {
    shown.reset();
    next.reset();
  }

  const Rect screen = pageArea();
  bool ready = layOut(progress.page, layout);
  Rect view;
  if (ready) {
    progress.view = std::min<int>(progress.view, layout.views() - 1);
    view = viewArea(layout, screen, progress.view);
    ready = prepareImage(layout, view, shown);
  } else {
    progress.view = 0;
  }
  if (ready) {
    display(shown, view, screen);
  } else {
    renderer.clearScreen();
    renderer.drawCenteredText(UI_12_FONT_ID, renderer.getScreenHeight() / 2, tr(STR_PAGE_LOAD_ERROR), true,
                              EpdFontFamily::BOLD);
    drawStatusBar();
    renderer.displayBuffer();
  }
  markPageRendered();
  saveProgress();
  prepareNextPage();
}

void PdfReaderActivity::saveProgress() const {
  Pdf::Progress saved = progress;
  saved.pageCount = pdf->getPageCount();
  if (!ProgressFile::writeAtomic(pdf->getCachePath(), reinterpret_cast<const uint8_t*>(&saved), sizeof(saved))) {
    LOG_ERR(TAG, "Failed to save progress: page %lu", static_cast<unsigned long>(progress.page));
  }
}

ScreenshotInfo PdfReaderActivity::getScreenshotInfo() const {
  ScreenshotInfo info;
  info.readerType = ScreenshotInfo::ReaderType::Pdf;
  if (!pdf) return info;
  snprintf(info.title, sizeof(info.title), "%s", pdf->getTitle().c_str());
  info.totalPages = pdf->getPageCount();
  info.currentPage = std::min<int>(progress.page + 1, info.totalPages);
  info.progressPercent = info.currentPage * 100 / info.totalPages;
  info.endProgressPercent = info.progressPercent;
  return info;
}

#endif
