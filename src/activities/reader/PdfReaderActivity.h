#pragma once

#include <Pdf.h>

#if CROSSPOINT_BOOK_MODULES

#include "BookmarkEntry.h"
#include "ReaderActivity.h"
#include "components/OptionPopup.h"

// Shows PDF pages as images. A page that is larger than the screen is read in several views, or zoomed with two
// fingers.
class PdfReaderActivity final : public ReaderActivity {
 public:
  explicit PdfReaderActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, std::string bookPath,
                             bool allowFastInitialRefresh)
      : ReaderActivity("PdfReader", renderer, mappedInput, std::move(bookPath), allowFastInitialRefresh) {}

  bool pageTurn(bool isForward) override;
  bool skipPages(int amount) override;
  bool isAtEndOfBook() const override { return pdf && progress.page >= pdf->getPageCount(); }
  void onReturnFromEndOfBook() override;
  ScreenshotInfo getScreenshotInfo() const override;
  void render(RenderLock&& lock) override;

 private:
  enum class ViewMode : uint8_t { FitWidth, FitPage, TwoColumns, COUNT };

  // Where the used area of a page goes. Pixels of the scaled page.
  struct Layout {
    uint32_t page = UINT32_MAX;
    float scale = 1;
    int left = 0, top = 0, width = 0, height = 0;
    int columns = 1, rows = 1;  // views
    bool links = false;

    int views() const { return columns * rows; }
  };
  // A rendered part of a page, as gray levels 0 (black) to 3 (white).
  struct PageImage {
    uint32_t page = UINT32_MAX;
    float scale = 0;
    Rect area;
    HalMemory::PsramBuffer levels;

    void reset() {
      page = UINT32_MAX;
      levels.reset();
    }
  };

  bool loadBook() override;
  bool handleLoadFailure() override;
  std::string getBookTitle() const override { return pdf ? pdf->getTitle() : ""; }
  std::string getBookAuthor() const override { return pdf ? pdf->getAuthor() : ""; }
  std::string getBookThumbBmpPath() const override { return pdf ? pdf->getThumbBmpPath() : ""; }
  bool handleFormatInput() override;
#if FREEINK_CAP_TOUCH
  bool onTapZoneAction(tap_zones::Action action) override;
#endif
  bool inputOverPage() const override { return popup.isActive() || ReaderActivity::inputOverPage(); }
  void applyInitialOrientation() override;
  void renderBook() override;
  void onEndOfBookRendered() override { saveProgress(); }
  void onEndOfBookReplaced() override;

  // Where a link was followed.
  struct Origin {
    uint32_t page;
    uint16_t view;
    float left, top;
  };

  void openMenu();
  void selectChapter();
  void selectPercent();
  void selectViewMode();
  void selectOrientation();
  void moveTo(uint32_t page, bool atEnd = false);  // call with the render lock
  void goToPage(uint32_t page);
  bool goBack();
  void openBookmarks();
  void toggleBookmark();
  std::string chapterTitle(uint32_t page) const;
  bool handlePinch();
  bool handleZoomedSwipe();
  bool followLink();
  void discardImages();

  // Pages are drawn in panel pixels. Touches and the UI use units that are larger on a board with a UI scale.
  void toPanelPixels(int& x, int& y) const;
  Rect pageArea() const;  // of the screen
  bool layOut(uint32_t page, Layout& layout);
  bool zoomed() const { return wholePage || zoom != 1; }
  float zoomOf(const Layout& layout) const;
  Layout scaled(Layout layout) const;  // by the zoom
  static int viewAt(const Layout& layout, float left, float top);
  Rect viewArea(const Layout& scaled, const Rect& screen, int view, float top) const;
  // Turns a point on the screen into `layout` pixels. False when it is beside the page.
  bool pageOffset(int x, int y, float& left, float& top) const;
  // What prepareImage() renders to show `view`.
  static Rect imageArea(const Layout& layout, const Rect& view);
  bool prepareImage(const Layout& layout, const Rect& view, PageImage& image);
  void prepareNextPage();
  void drawLevels(const PageImage& image, const Rect& view, const Rect& screen, GfxRenderer::RenderMode mode) const;
  void drawStatusBar() const;
  void display(const PageImage& image, const Rect& view, const Rect& screen);
  void saveProgress();

  std::shared_ptr<Pdf> pdf;
  BookModule::Error loadError = BookModule::Error::None;
  OptionPopup popup;
  uint8_t appliedOrientation = 0;

  Pdf::Progress progress;      // `view` is LAST_VIEW after turning back to a page
  bool progressKnown = false;  // the saved page was read, or this reader has saved one
  Layout layout;
  Layout nextLayout;
  PageImage shown;
  PageImage next;

  float zoom = 1;          // of the page in its view mode
  bool wholePage = false;  // instead of `zoom`: whatever makes each page fit
  // Start of the visible part, as parts of the layout's width and height. A render brings it in line with
  // `progress.view`, or the other way around while zoomed.
  float viewLeft = 0, viewTop = 0;

  static constexpr int MAX_ORIGINS = 4;
  Origin origins[MAX_ORIGINS];
  int originCount = 0;

  std::vector<BookmarkEntry> bookmarks;  // by page
  bool bookmarkMessage = false;
  bool bookmarkRemoved = false;
  unsigned long bookmarkMessageTime = 0;
};

#endif
