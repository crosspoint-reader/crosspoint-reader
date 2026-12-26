#pragma once

#include <Epub/EpubSearch.h>

#include <string>
#include <vector>

#include "activities/UiListActivity.h"

class EpubSearchResultsActivity final : public UiListActivity {
 public:
  explicit EpubSearchResultsActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, std::string query,
                                     EpubSearchOutput searchOutput);

  void onEnter() override;

 private:
  static constexpr size_t ROW_LABEL_BUF_SIZE = 16;
  static constexpr size_t ROW_SNIPPET_BUF_SIZE = 160;
  static constexpr int PREWARM_WINDOW = 16;

  int listCount() const override { return static_cast<int>(results.size()); }
  void buildScreen(UiScreen& screen) override;
  void activateIndex(int index) override;
  void onBackButton() override;
  void drawChrome() override;
  void drawFooter() override;

  const char* chapterLabelFor(size_t index, char* fallbackBuf, size_t fallbackBufSize) const;
  void formatSnippetFor(size_t index, char* buf, size_t bufSize) const;
  static void provideRow(void* ctx, uint16_t index, freeink::ui::ListItem& item);
  void prewarmRowGlyphs(int start);

  std::string query;
  std::vector<EpubSearchResult> results;
  std::vector<std::string> chapterTitles;
  bool resultsTruncated = false;
  char rowLabelBuf[ROW_LABEL_BUF_SIZE]{};
  char rowSnippetBuf[ROW_SNIPPET_BUF_SIZE]{};
  int prewarmedStart = -1;
};
