#include "PdfReaderActivity.h"

#if CROSSPOINT_BOOK_MODULES

#include <BitmapHelpers.h>
#include <I18n.h>
#include <Memory.h>

#include <algorithm>
#include <array>
#include <cmath>

#include "CrossPointSettings.h"
#include "EpubReaderBookmarksActivity.h"
#include "EpubReaderPercentSelectionActivity.h"
#include "HapticFeedback.h"
#include "PageChapterSelectionActivity.h"
#include "ProgressFile.h"
#include "ReaderUtils.h"
#include "SettingLabels.h"
#include "activities/RenderLock.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "util/BookModuleError.h"
#include "util/BookmarkFile.h"
#include "util/BookmarkUtil.h"

namespace {
constexpr const char* TAG = "PDFR";
constexpr uint16_t LAST_VIEW = UINT16_MAX;
constexpr uint8_t WHITE = 3;
// A whole page is rendered at once up to this size, so that its other views come without waiting.
constexpr int MAX_IMAGE_BYTES = 1536 * 1024;
// Left for the module, which needs a few megabytes for a scanned page.
constexpr size_t PSRAM_RESERVE = 2560 * 1024;
// Text cut by the end of a view is repeated at the start of the next.
constexpr int VIEW_OVERLAP = static_cast<int>(24 * HalDisplay::UI_SCALE + 0.5f);
constexpr int STATUS_BAR_GAP = 6;
// A page that is only this much too high is shown whole.
constexpr float SPLIT_FROM = 1.15f;
// Pages with little on them are not enlarged beyond their neighbors.
constexpr float MIN_CONTENT_WIDTH = 0.6f;
constexpr float MAX_ZOOM = 6;
// A zoom this close to the view mode or to the whole page becomes exactly that.
constexpr float ZOOM_SNAP = 1.1f;
constexpr float SWIPE_STEP = 0.75f;  // of the screen width
constexpr float VIEW_EDGE = 0.002f;  // of the page

const char* chapterText(const Pdf::Chapter& chapter) {  // without the indent for its level
  return chapter.title.c_str() + strspn(chapter.title.c_str(), " ");
}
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

  progressKnown = Pdf::loadProgress(pdf->getCachePath(), progress);
  if (!progressKnown) progress = {};
  if (progress.page >= pdf->getPageCount()) {  // left at the end of the book, or the file is shorter now
    progress.page = pdf->getPageCount() - 1;
    progress.view = LAST_VIEW;
  }
  if (progress.viewMode >= static_cast<uint8_t>(ViewMode::COUNT)) progress.viewMode = 0;
  BookmarkFile::load(bookPath, bookmarks);
  return true;
}

bool PdfReaderActivity::handleLoadFailure() {
  if (loadError == BookModule::Error::None) return false;
  showBookModuleError(popup, loadError, [](int) {});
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
  if (bookmarkMessage && millis() - bookmarkMessageTime >= ReaderUtils::BOOKMARK_MESSAGE_DURATION_MS) {
    bookmarkMessage = false;
    requestUpdate();
  }
  if (isAtEndOfBook()) return false;
  if (handlePinch() || followLink()) return true;
  if (mappedInput.homeButtonAction() == HomeButtonAction::Bookmark ||
      (!mappedInput.hasTouch() && SETTINGS.longPressMenuFunction == CrossPointSettings::LP_MENU_BOOKMARK &&
       mappedInput.wasLongPressed(MappedInputManager::Button::Confirm, ReaderUtils::BOOKMARK_HOLD_MS))) {
    toggleBookmark();
    return true;
  }
  if (originCount && !mappedInput.wasBackGesture() && mappedInput.wasReleased(MappedInputManager::Button::Back) &&
      mappedInput.getHeldTime() < ReaderUtils::GO_BACK_OR_HOME_MS) {
    return goBack();
  }
  const bool touchMenu = ReaderUtils::isTouchMenuGesture(renderer, mappedInput);
  if (touchMenu || mappedInput.homeButtonAction() == HomeButtonAction::ReaderMenu ||
      mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    if (touchMenu) haptic_feedback::touchAction();
    openMenu();
    return true;
  }
  return handleZoomedSwipe();
}

#if FREEINK_CAP_TOUCH
bool PdfReaderActivity::onTapZoneAction(const tap_zones::Action action) {
  if (action == tap_zones::Action::ToggleBookmark) {
    toggleBookmark();
  } else if (action == tap_zones::Action::Bookmarks) {
    openBookmarks();
  } else if (action != tap_zones::Action::Back || !goBack()) {
    return ReaderActivity::onTapZoneAction(action);
  }
  haptic_feedback::touchAction();
  return true;
}
#endif

void PdfReaderActivity::toPanelPixels(int& x, int& y) const {
  int width = 0;
  int height = 0;
  renderer.physicalRect(x, y, width, height);
}

bool PdfReaderActivity::pageOffset(const int x, const int y, float& left, float& top) const {
  const Rect screen = pageArea();
  const Rect view = viewArea(scaled(layout), screen, progress.view, viewTop);
  const int column = x - screen.x - (screen.width - view.width) / 2;
  const int row = y - screen.y - (screen.height - view.height) / 2;
  left = (view.x + column) / zoomOf(layout);
  top = (view.y + row) / zoomOf(layout);
  return column >= 0 && column < view.width && row >= 0 && row < view.height;
}

bool PdfReaderActivity::handlePinch() {
  float change;
  int x, y;
  if (!SETTINGS.touchReaderControls || !mappedInput.wasPinch(change, &x, &y)) return false;
  RenderLock lock(*this);
  if (layout.page != progress.page) return true;  // not on the screen yet
  toPanelPixels(x, y);
  float left, top;
  pageOffset(x, y, left, top);
  left = std::clamp((left - layout.left) / layout.width, 0.0f, 1.0f);
  top = std::clamp((top - layout.top) / layout.height, 0.0f, 1.0f);

  const float target = std::min(zoomOf(layout) * change, MAX_ZOOM);
  wholePage = true;
  const float fit = zoomOf(layout);
  wholePage = fit < 1 / ZOOM_SNAP && target < fit * ZOOM_SNAP;
  zoom = wholePage || (target > 1 / ZOOM_SNAP && target < ZOOM_SNAP) ? 1 : std::max(target, fit);
  if (zoomed()) {
    // The place between the fingers stays there. renderBook() keeps the view on the page.
    const Rect screen = pageArea();
    viewLeft = left - (x - screen.x) / (layout.width * zoomOf(layout));
    viewTop = top - (y - screen.y) / (layout.height * zoomOf(layout));
  } else {
    progress.view = viewAt(layout, left, top);
  }
  next.reset();  // its size is of no more use, and the zoomed page may need the memory
  haptic_feedback::touchAction();
  requestUpdate();
  return true;
}

// Moves a zoomed page. Past its left and right edge a swipe turns the page as usual.
bool PdfReaderActivity::handleZoomedSwipe() {
  if (!zoomed() || !SETTINGS.touchReaderControls) return false;
  using Swipe = MappedInputManager::SwipeDir;
  const Swipe direction = mappedInput.wasSwipe();
  if (direction == Swipe::None) return false;
  if (direction == Swipe::Up || direction == Swipe::Down) {
    notePageTurn(direction == Swipe::Up, pageTurn(direction == Swipe::Up));
  } else {
    RenderLock lock(*this);
    if (layout.page != progress.page) return true;
    const float visible = pageArea().width / (layout.width * zoomOf(layout));
    const float step = direction == Swipe::Left ? visible * SWIPE_STEP : -visible * SWIPE_STEP;
    const float target = std::clamp(viewLeft + step, 0.0f, std::max(0.0f, 1 - visible));
    if (std::fabs(target - viewLeft) < VIEW_EDGE) return false;
    viewLeft = target;
  }
  haptic_feedback::touchAction();
  requestUpdate();
  return true;
}

bool PdfReaderActivity::followLink() {
  int x, y;
  if (!SETTINGS.touchReaderControls || !mappedInput.wasScreenTapped(x, y)) return false;
  RenderLock lock(*this);
  if (layout.page != progress.page || !layout.links) return false;
  toPanelPixels(x, y);
  float left, top;
  uint32_t target;
  if (!pageOffset(x, y, left, top) || !pdf->findLink(progress.page, left / layout.scale, top / layout.scale, target) ||
      target == progress.page) {
    return false;
  }
  if (originCount == MAX_ORIGINS) {
    std::copy(origins + 1, origins + MAX_ORIGINS, origins);
    --originCount;
  }
  origins[originCount++] = {progress.page, progress.view, viewLeft, viewTop};
  moveTo(target);
  haptic_feedback::touchAction();
  requestUpdate();
  return true;
}

bool PdfReaderActivity::goBack() {
  if (!originCount) return false;
  RenderLock lock(*this);
  const Origin& origin = origins[--originCount];
  progress.page = origin.page;
  progress.view = origin.view;
  viewLeft = origin.left;
  viewTop = origin.top;
  requestUpdate();
  return true;
}

void PdfReaderActivity::openMenu() {
  struct Item {
    StrId label;
    void (*action)(PdfReaderActivity&);
  };
  static constexpr Item ITEMS[] = {{StrId::STR_BACK, [](PdfReaderActivity& self) { self.goBack(); }},
                                   {StrId::STR_SELECT_CHAPTER, [](PdfReaderActivity& self) { self.selectChapter(); }},
                                   {StrId::STR_BOOKMARKS, [](PdfReaderActivity& self) { self.openBookmarks(); }},
                                   {StrId::STR_TOGGLE_BOOKMARK, [](PdfReaderActivity& self) { self.toggleBookmark(); }},
                                   {StrId::STR_GO_TO_PERCENT, [](PdfReaderActivity& self) { self.selectPercent(); }},
                                   {StrId::STR_PDF_VIEW, [](PdfReaderActivity& self) { self.selectViewMode(); }},
                                   {StrId::STR_ORIENTATION, [](PdfReaderActivity& self) { self.selectOrientation(); }}};
  // Devices with a Back button use that.
  const bool available[] = {originCount > 0 && mappedInput.hasTouch(), !pdf->getChapters().empty(), !bookmarks.empty()};
  StrId labels[std::size(ITEMS)];
  std::array<uint8_t, std::size(ITEMS)> rows;
  int count = 0;
  for (size_t i = 0; i < std::size(ITEMS); i++) {
    if (i < std::size(available) && !available[i]) continue;
    rows[count] = static_cast<uint8_t>(i);
    labels[count++] = ITEMS[i].label;
  }
  popup.show(StrId::STR_READER_MENU, labels, count, 0,
             [this, rows](const int index) { ITEMS[rows[index]].action(*this); });
  requestUpdate();
}

void PdfReaderActivity::moveTo(const uint32_t page, const bool atEnd) {
  progress.page = page;
  progress.view = atEnd ? LAST_VIEW : 0;
  viewTop = atEnd ? 1 : 0;
}

void PdfReaderActivity::goToPage(const uint32_t page) {
  RenderLock lock(*this);
  moveTo(std::min(page, pdf->getPageCount() - 1));
}

void PdfReaderActivity::openBookmarks() {
  startActivityForResult(std::make_unique<EpubReaderBookmarksActivity>(renderer, mappedInput, nullptr, bookPath),
                         [this](const ActivityResult& result) {
                           {
                             RenderLock lock(*this);
                             BookmarkFile::load(bookPath, bookmarks);
                           }
                           if (!result.isCancelled) {
                             goToPage(std::get<ProgressChangeResult>(result.data).visibleTextOffset);
                           }
                           requestUpdate();
                         });
}

void PdfReaderActivity::toggleBookmark() {
  {
    RenderLock lock(*this);
    const auto place = std::lower_bound(
        bookmarks.begin(), bookmarks.end(), progress.page,
        [](const BookmarkEntry& bookmark, const uint32_t page) { return bookmark.visibleTextOffset < page; });
    bookmarkRemoved = place != bookmarks.end() && place->visibleTextOffset == progress.page;
    if (bookmarkRemoved) {
      bookmarks.erase(place);
    } else {
      const uint32_t count = pdf->getPageCount();
      BookmarkEntry entry;
      entry.summary = chapterTitle(progress.page);
      if (entry.summary.empty()) entry.summary = pdf->getTitle();
      entry.summary = BookmarkUtil::sanitizeBookmarkSummary(std::move(entry.summary));
      entry.percentage = static_cast<float>(progress.page) / count;
      if (count <= UINT16_MAX) {
        entry.computedChapterPageCount = count;
        entry.computedChapterProgress = progress.page;
      }
      entry.visibleTextOffset = progress.page;
      entry.hasVisibleTextOffset = true;
      bookmarks.insert(place, std::move(entry));
    }
  }
  if (!BookmarkFile::save(bookPath, bookmarks)) LOG_ERR(TAG, "Failed to save bookmarks");
  bookmarkMessage = true;
  bookmarkMessageTime = millis();
  requestUpdate();
}

std::string PdfReaderActivity::chapterTitle(const uint32_t page) const {
  const char* title = "";
  for (const auto& chapter : pdf->getChapters()) {
    if (chapter.page <= page && *chapterText(chapter)) title = chapterText(chapter);
  }
  return title;
}

void PdfReaderActivity::selectChapter() {
  std::vector<PageChapterSelectionActivity::Chapter> rows;
  rows.reserve(pdf->getChapters().size());
  int current = 0;
  for (const auto& chapter : pdf->getChapters()) {
    if (chapter.page <= progress.page) current = static_cast<int>(rows.size());
    rows.push_back({chapter.title.c_str(), chapter.page});
  }
  startActivityForResult(
      std::make_unique<PageChapterSelectionActivity>(renderer, mappedInput, pdf, std::move(rows), current),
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
               zoom = 1;
               wholePage = false;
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
  if (isForward && isAtEndOfBook()) return false;
  // The end of a page is stored as a value beyond it, until the page is laid out.
  const bool laidOut = layout.page == progress.page;
  if (laidOut && zoomed()) {
    const float height = layout.height * zoomOf(layout);
    const float last = std::max(0.0f, 1 - pageArea().height / height);
    const float step = (pageArea().height - VIEW_OVERLAP) / height;
    viewTop = std::min(viewTop, last);
    if (isForward ? viewTop < last - VIEW_EDGE : viewTop > VIEW_EDGE) {
      viewTop = std::clamp(isForward ? viewTop + step : viewTop - step, 0.0f, last);
      return true;
    }
  } else if (laidOut) {
    progress.view = std::min<int>(progress.view, layout.views() - 1);
    if (isForward ? progress.view + 1 < layout.views() : progress.view > 0) {
      progress.view += isForward ? 1 : -1;
      return true;
    }
  }
  if (!isForward && progress.page == 0) return false;
  moveTo(isForward ? progress.page + 1 : progress.page - 1, !isForward);
  return true;
}

// To the next or previous chapter, or by a number of pages when the book has no chapters.
bool PdfReaderActivity::skipPages(const int amount) {
  if (!pdf) return false;
  RenderLock lock(*this);
  const bool inside = zoomed() ? viewTop > VIEW_EDGE : progress.view > 0;  // not at the top of the page
  int64_t target = int64_t{progress.page} + amount;
  const auto& chapters = pdf->getChapters();
  if (!chapters.empty()) {
    target = amount > 0 ? pdf->getPageCount() : 0;
    for (const auto& chapter : chapters) {
      if (amount > 0 && chapter.page > progress.page) target = std::min<int64_t>(target, chapter.page);
      if (amount < 0 && chapter.page < progress.page + inside) target = std::max<int64_t>(target, chapter.page);
    }
  }
  target = std::clamp<int64_t>(target, 0, pdf->getPageCount());
  if (target == progress.page && !(amount < 0 && inside)) return false;
  moveTo(target);
  return true;
}

void PdfReaderActivity::onEndOfBookReplaced() {
  RenderLock lock(*this);
  saveProgress();
}

void PdfReaderActivity::onReturnFromEndOfBook() { moveTo(pdf->getPageCount() - 1, true); }

Rect PdfReaderActivity::pageArea() const {
  const int statusBar = UITheme::getStatusBarHeight();
  const int reserved = statusBar > 0 ? lroundf((statusBar + STATUS_BAR_GAP) * GfxRenderer::uiScale()) : 0;
  [[maybe_unused]] const GfxRenderer::PhysicalScope physical(renderer);
  int top, right, bottom, left;
  renderer.getOrientedViewableTRBL(&top, &right, &bottom, &left);
  return Rect{left, top, renderer.getScreenWidth() - left - right,
              renderer.getScreenHeight() - top - bottom - reserved};
}

bool PdfReaderActivity::layOut(const uint32_t page, Layout& out) {
  if (out.page == page) return true;
  out = {};
  CpmPageInfo info;
  const uint32_t start = millis();
  if (pdf->pageInfo(page, info) != BookModule::Error::None) return false;
  LOG_DBG(TAG, "Page %lu: measured in %lu ms", static_cast<unsigned long>(page + 1),
          static_cast<unsigned long>(millis() - start));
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
  out.links = info.hasLinks;
  out.page = page;
  return true;
}

float PdfReaderActivity::zoomOf(const Layout& layout) const {
  if (!wholePage) return zoom;
  const Rect screen = pageArea();
  return std::min({1.0f, float(screen.width) / layout.width, float(screen.height) / layout.height});
}

PdfReaderActivity::Layout PdfReaderActivity::scaled(Layout layout) const {
  if (!zoomed()) return layout;
  const float factor = zoomOf(layout);
  layout.scale *= factor;
  layout.left = static_cast<int>(layout.left * factor);
  layout.top = static_cast<int>(layout.top * factor);
  layout.width = std::max(1, static_cast<int>(layout.width * factor));
  layout.height = std::max(1, static_cast<int>(layout.height * factor));
  return layout;
}

int PdfReaderActivity::viewAt(const Layout& layout, const float left, const float top) {
  const int row = std::min(static_cast<int>(top * layout.rows), layout.rows - 1);
  const int column = std::min(static_cast<int>(left * layout.columns), layout.columns - 1);
  return column * layout.rows + row;
}

Rect PdfReaderActivity::viewArea(const Layout& layout, const Rect& screen, const int view, const float top) const {
  const int column = view / layout.rows;
  const int row = view % layout.rows;
  const int spareWidth = std::max(0, layout.width - screen.width);
  const int spareHeight = std::max(0, layout.height - screen.height);
  if (zoomed()) {
    return Rect{layout.left + std::clamp(static_cast<int>(lroundf(viewLeft * layout.width)), 0, spareWidth),
                layout.top + std::clamp(static_cast<int>(lroundf(top * layout.height)), 0, spareHeight),
                std::min(layout.width, screen.width), std::min(layout.height, screen.height)};
  }
  return Rect{layout.left + (layout.columns > 1 ? spareWidth * column / (layout.columns - 1) : 0),
              layout.top + (layout.rows > 1 ? spareHeight * row / (layout.rows - 1) : 0),
              std::min(layout.width, screen.width), std::min(layout.height, screen.height)};
}

Rect PdfReaderActivity::imageArea(const Layout& layout, const Rect& view) {
  const bool whole = layout.width <= MAX_IMAGE_BYTES / layout.height;
  return whole ? Rect{layout.left, layout.top, layout.width, layout.height} : view;
}

bool PdfReaderActivity::prepareImage(const Layout& layout, const Rect& view, PageImage& image) {
  if (image.page == layout.page && image.scale == layout.scale && view.x >= image.area.x && view.y >= image.area.y &&
      view.x + view.width <= image.area.x + image.area.width &&
      view.y + view.height <= image.area.y + image.area.height) {
    return true;
  }
  image.reset();
  const Rect area = imageArea(layout, view);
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
  // The unused one gets no width and so no memory.
  AtkinsonDitherer levels(gray ? area.width : 0, true);
  Atkinson1BitDitherer mono(gray ? 0 : area.width);
  uint8_t* row = image.levels.get();
  for (int y = 0; y < area.height; y++, row += area.width) {
    if (gray && levels.isValid()) {
      levels.processPanelRow(row, area.width);
    } else {
      for (int x = 0; x < area.width; x++) {
        row[x] = gray ? levels.processPixel(row[x], x) : mono.processPixel(row[x], x) * WHITE;
      }
    }
    levels.nextRow();
    mono.nextRow();
  }
  image.page = layout.page;
  image.scale = layout.scale;
  image.area = area;
  LOG_DBG(TAG, "Page %lu: %dx%d rendered in %lu ms, dithered in %lu ms", static_cast<unsigned long>(layout.page + 1),
          area.width, area.height, static_cast<unsigned long>(rendered - start),
          static_cast<unsigned long>(millis() - rendered));
  return true;
}

void PdfReaderActivity::prepareNextPage() {
  const bool more = zoomed() ? viewTop + pageArea().height / (layout.height * zoomOf(layout)) < 1 - VIEW_EDGE
                             : progress.view + 1 < layout.views();
  if (more || progress.page + 1 >= pdf->getPageCount()) return;
  // Taken before the module keeps the next scan, which is part of the reserve.
  const size_t freeBytes = HalMemory::getPsramHeap().freeBytes;
  if (freeBytes < PSRAM_RESERVE || !layOut(progress.page + 1, nextLayout)) return;
  const Layout drawn = scaled(nextLayout);
  const Rect view = viewArea(drawn, pageArea(), 0, 0);
  const Rect area = imageArea(drawn, view);
  if (freeBytes < PSRAM_RESERVE + size_t(area.width) * area.height) return;
  prepareImage(drawn, view, next);
}

void PdfReaderActivity::drawLevels(const PageImage& image, const Rect& view, const Rect& screen,
                                   const GfxRenderer::RenderMode mode) const {
  [[maybe_unused]] const GfxRenderer::PhysicalScope physical(renderer);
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
    std::string chapter = chapterTitle(progress.page);
    if (!chapter.empty()) title = std::move(chapter);
  }
  const int page = static_cast<int>(progress.page) + 1;
  const int count = static_cast<int>(pdf->getPageCount());
  const bool bookmarked = std::any_of(bookmarks.begin(), bookmarks.end(), [this](const BookmarkEntry& bookmark) {
    return bookmark.visibleTextOffset == progress.page;
  });
  GUI.drawStatusBar(renderer, page * 100.0f / count, page, count, title, 0, 0, true, bookmarked);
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
    const Layout drawn = scaled(layout);
    view = viewArea(drawn, screen, progress.view, viewTop);
    viewLeft = float(view.x - drawn.left) / drawn.width;
    viewTop = float(view.y - drawn.top) / drawn.height;
    if (zoomed()) {
      // The column in the middle of the screen, or the first one when all are visible.
      const float middle = drawn.width > view.width ? viewLeft + view.width / 2.0f / drawn.width : 0;
      progress.view = viewAt(layout, middle, viewTop);
    }
    ready = prepareImage(drawn, view, shown);
    if (!ready && next.levels) {
      next.reset();  // the memory was needed here
      ready = prepareImage(drawn, view, shown);
    }
  } else {
    progress.view = 0;
  }
  if (ready) {
    const uint32_t start = millis();
    display(shown, view, screen);
    LOG_DBG(TAG, "Page %lu: displayed in %lu ms", static_cast<unsigned long>(progress.page + 1),
            static_cast<unsigned long>(millis() - start));
  } else {
    renderer.clearScreen();
    renderer.drawCenteredText(UI_12_FONT_ID, renderer.getScreenHeight() / 2, tr(STR_PAGE_LOAD_ERROR), true,
                              EpdFontFamily::BOLD);
    drawStatusBar();
    renderer.displayBuffer();
  }
  if (bookmarkMessage) {
    GUI.drawPopup(renderer, bookmarkRemoved ? tr(STR_BOOKMARK_REMOVED) : tr(STR_BOOKMARK_ADDED));
  }
  markPageRendered();
  saveProgress();
  prepareNextPage();
}

void PdfReaderActivity::saveProgress() {
  // The first page may only mean that the saved one could not be read. Keep that file until a page is turned.
  if (!progressKnown && progress.page == 0 && Storage.exists((pdf->getCachePath() + "/progress.bin").c_str())) {
    LOG_ERR(TAG, "Saved page could not be read; keeping it");
    return;
  }
  Pdf::Progress saved = progress;
  saved.pageCount = pdf->getPageCount();
  if (!ProgressFile::writeAtomic(pdf->getCachePath(), reinterpret_cast<const uint8_t*>(&saved), sizeof(saved))) {
    LOG_ERR(TAG, "Failed to save progress: page %lu", static_cast<unsigned long>(progress.page));
    return;
  }
  progressKnown = true;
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
