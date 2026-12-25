#pragma once

#include <Pdf.h>

#if CROSSPOINT_BOOK_MODULES

#include "ReaderActivity.h"
#include "components/OptionPopup.h"

// Shows PDF pages as images. A page that is larger than the screen is read in several views.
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

    int views() const { return columns * rows; }
  };
  // A rendered part of a page, as gray levels 0 (black) to 3 (white).
  struct PageImage {
    uint32_t page = UINT32_MAX;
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
  bool inputOverPage() const override { return popup.isActive() || ReaderActivity::inputOverPage(); }
  void applyInitialOrientation() override;
  void renderBook() override;

  void openMenu();
  void selectChapter();
  void selectPercent();
  void selectViewMode();
  void selectOrientation();
  void goToPage(uint32_t page);
  void discardImages();

  Rect pageArea() const;  // of the screen
  bool layOut(uint32_t page, Layout& layout);
  static Rect viewArea(const Layout& layout, const Rect& screen, int view);
  bool prepareImage(const Layout& layout, const Rect& view, PageImage& image);
  void prepareNextPage();
  void drawLevels(const PageImage& image, const Rect& view, const Rect& screen, GfxRenderer::RenderMode mode) const;
  void drawStatusBar() const;
  void display(const PageImage& image, const Rect& view, const Rect& screen);
  void saveProgress() const;

  std::shared_ptr<Pdf> pdf;
  BookModule::Error loadError = BookModule::Error::None;
  OptionPopup popup;
  uint8_t appliedOrientation = 0;

  Pdf::Progress progress;  // `view` is LAST_VIEW after turning back to a page
  Layout layout;
  Layout nextLayout;
  PageImage shown;
  PageImage next;
};

#endif
