#pragma once

#include <memory>
#include <vector>

#include "activities/UiListActivity.h"

// Chapter list for books with fixed pages. The result is the first page of the chapter.
class PageChapterSelectionActivity final : public UiListActivity {
 public:
  struct Chapter {
    const char* title;  // owned by the book
    uint32_t page;
  };

  // The book is only kept alive for its titles.
  explicit PageChapterSelectionActivity(GfxRenderer& renderer, MappedInputManager& mappedInput,
                                        std::shared_ptr<const void> book, std::vector<Chapter> chapters, int current)
      : UiListActivity("PageChapterSelection", renderer, mappedInput),
        book(std::move(book)),
        chapters(std::move(chapters)),
        current(current) {}
  void onEnter() override;

 private:
  int listCount() const override { return static_cast<int>(chapters.size()); }
  void buildScreen(UiScreen& screen) override;
  void activateIndex(int index) override;
  // Both buttons act on release, so that the reader below does not see the same press.
  bool handleButtons() override;
  void drawChrome() override;

  std::shared_ptr<const void> book;
  std::vector<Chapter> chapters;
  int current;
  std::vector<freeink::ui::ListItem> rows;  // built once; the chapters do not change
};
