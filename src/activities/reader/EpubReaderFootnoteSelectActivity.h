#pragma once

#include <Epub/Page.h>
#include <Epub/PageLink.h>
#include <I18n.h>

#include <memory>
#include <vector>

#include "activities/Activity.h"

// Footnote reference selection overlaid on the current reader page. Each
// reference gets a dotted background and outline without redrawing its text.
// Direction buttons move between markers, Confirm jumps to that footnote,
// Back returns to the reader. On touch boards, all links are highlighted and
// tapping one jumps to it immediately.
class EpubReaderFootnoteSelectActivity final : public Activity {
 public:
  explicit EpubReaderFootnoteSelectActivity(GfxRenderer& renderer, MappedInputManager& mappedInput,
                                            std::unique_ptr<Page> page, int marginLeft, int marginTop)
      : Activity("EpubReaderFootnoteSelect", renderer, mappedInput),
        page(std::move(page)),
        marginLeft(marginLeft),
        marginTop(marginTop) {}

 private:
  void onEnter() override;
  void loop() override;
  void render(RenderLock&&) override;

 private:
  void buildFootnoteLinks();
  void performJump(const char* href);
  void drawLinkHighlight(const PageLink& link) const;
  // Shifts the page so the button hints never cover the selected link.
  // Returns true when the shift changed and the page needs a full repaint.
  bool keepSelectionVisible();
  bool drawHighlightWithSnapshot();
  void drawHints() const;

  std::unique_ptr<Page> page;
  const int marginLeft;
  const int marginTop;
  int shiftX = 0;
  int shiftY = 0;

  struct FootnoteLink {
    const PageLink* link;
    const FootnoteEntry* footnote;
  };
  std::vector<FootnoteLink> footnoteLinks;
  int selected = 0;

  // Differential highlight repaint: pixels under the current highlight box.
  static constexpr size_t SNAPSHOT_CAPACITY = 4096;
  std::unique_ptr<uint8_t[]> snapshot;
  int16_t snapshotX = 0;
  int16_t snapshotY = 0;
  int16_t snapshotW = 0;
  int16_t snapshotH = 0;
  int snapshotIdx = -1;
  bool cursorActive = true;

  unsigned long lastHorizontalMoveTime = 0;
};
