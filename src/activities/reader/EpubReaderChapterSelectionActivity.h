#pragma once
#include <Epub.h>

#include <memory>
#include <string>

#include "activities/UiListActivity.h"

class EpubReaderChapterSelectionActivity final : public UiListActivity {
  std::shared_ptr<Epub> epub;
  int currentTocIndex = 0;

  // Windowed row buffers: TOC entries are SD-backed (BookMetadataCache LUT
  // reads), so only the rows around the viewport are materialized. A
  // several-hundred-entry TOC (547 in a large collection) built up front cost
  // ~60KB of labels + ListItems — starving the CJK glyph arena into
  // SD-per-repaint — for rows that were never drawn. The window follows
  // nav.top via itemsWindowFirst (see fui::ListProps); refreshing it also
  // batch-prewarms the window's fallback glyphs, so each page of the list
  // pays one bounded SD pass and repaints stay RAM-only.
  static constexpr int TOC_WINDOW = 24;
  std::string windowLabels[TOC_WINDOW];
  freeink::ui::ListItem windowItems[TOC_WINDOW];
  int windowStart = -1;
  int windowCount = 0;
  void refreshTocWindow(int start);

  // Outline view: the list shows only the shallowest TOC level, so a deeply
  // nested book can be crossed in a few steps. outlineRows maps a list row to
  // its TOC index. Built in onEnter() and freed in onExit().
  std::unique_ptr<uint16_t[]> outlineRows;
  int outlineCount = 0;
  bool outlineScanned = false;
  bool outlineActive = false;
  bool buildOutline();
  int outlineRowFor(int tocIndex) const;
  void enterOutline();
  void leaveOutline(int row);
  int tocIndexForRow(int row) const { return outlineActive ? outlineRows[row] : row; }

  int listCount() const override {
    if (!epub) return 0;
    return outlineActive ? outlineCount : epub->getTocItemsCount();
  }
  void buildScreen(UiScreen& screen) override;
  void activateIndex(int index) override;
  // Back cancels with a result and Confirm activates on RELEASE here, and a
  // missing epub swallows everything past Back. Holding Confirm toggles the
  // outline of a nested TOC.
  bool handleButtons() override;
  // Header is drawn inside the safe area (not full-width like the base).
  void drawChrome() override;

 public:
  explicit EpubReaderChapterSelectionActivity(GfxRenderer& renderer, MappedInputManager& mappedInput,
                                              const std::shared_ptr<Epub>& epub, int currentTocIndex);
  void onEnter() override;
  void onExit() override;
};
