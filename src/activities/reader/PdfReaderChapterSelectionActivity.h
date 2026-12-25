#pragma once

#include <Pdf.h>

#if CROSSPOINT_BOOK_MODULES

#include <memory>
#include <vector>

#include "activities/UiListActivity.h"

class PdfReaderChapterSelectionActivity final : public UiListActivity {
 public:
  explicit PdfReaderChapterSelectionActivity(GfxRenderer& renderer, MappedInputManager& mappedInput,
                                             std::shared_ptr<Pdf> pdf, uint32_t currentPage)
      : UiListActivity("PdfReaderChapterSelection", renderer, mappedInput),
        pdf(std::move(pdf)),
        currentPage(currentPage) {}
  void onEnter() override;

 private:
  int listCount() const override { return static_cast<int>(rows.size()); }
  void buildScreen(UiScreen& screen) override;
  void activateIndex(int index) override;
  bool handleButtons() override;
  const char* headerTitle() const override;

  std::shared_ptr<Pdf> pdf;
  uint32_t currentPage;
  std::vector<freeink::ui::ListItem> rows;  // built once; the chapters do not change
};

#endif
