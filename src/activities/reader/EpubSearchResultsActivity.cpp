#include "EpubSearchResultsActivity.h"

#include <FontCacheManager.h>
#include <GfxRenderer.h>
#include <I18n.h>

#include <algorithm>
#include <cstdio>

#include "MappedInputManager.h"
#include "components/UIScale.h"
#include "components/UITheme.h"
#include "fontIds.h"

namespace fui = freeink::ui;

EpubSearchResultsActivity::EpubSearchResultsActivity(GfxRenderer& renderer, MappedInputManager& mappedInput,
                                                     std::string query, EpubSearchOutput searchOutput)
    : UiListActivity("EpubSearchResults", renderer, mappedInput),
      query(std::move(query)),
      results(std::move(searchOutput.results)),
      chapterTitles(std::move(searchOutput.chapterTitles)),
      resultsTruncated(searchOutput.truncated) {}

void EpubSearchResultsActivity::onEnter() {
  if (auto* fcm = renderer.getFontCacheManager()) {
    fcm->clearCache();
  }
  UiListActivity::onEnter();
}

const char* EpubSearchResultsActivity::chapterLabelFor(const size_t index, char* fallbackBuf,
                                                       const size_t fallbackBufSize) const {
  if (index >= results.size()) return "";
  const auto& res = results[index];
  if (res.chapterTitleIndex < chapterTitles.size() && !chapterTitles[res.chapterTitleIndex].empty()) {
    return chapterTitles[res.chapterTitleIndex].c_str();
  }
  snprintf(fallbackBuf, fallbackBufSize, "%zu.", index + 1);
  return fallbackBuf;
}

void EpubSearchResultsActivity::formatSnippetFor(const size_t index, char* buf, const size_t bufSize) const {
  if (!buf || bufSize == 0) return;
  if (index >= results.size()) {
    buf[0] = '\0';
    return;
  }
  const auto& res = results[index];
  const char* ellipsis = tr(STR_ELLIPSIS);
  snprintf(buf, bufSize, "%s%s%s%s%s", res.preContext.empty() ? "" : ellipsis, res.preContext.c_str(),
           res.match.c_str(), res.postContext.c_str(), res.postContext.empty() ? "" : ellipsis);
}

void EpubSearchResultsActivity::provideRow(void* ctx, const uint16_t index, fui::ListItem& item) {
  auto* self = static_cast<EpubSearchResultsActivity*>(ctx);
  if (index >= self->results.size()) return;

  item.label = self->chapterLabelFor(index, self->rowLabelBuf, sizeof(self->rowLabelBuf));
  self->formatSnippetFor(index, self->rowSnippetBuf, sizeof(self->rowSnippetBuf));
  item.subtitle = self->rowSnippetBuf;
  item.actionValue = static_cast<int16_t>(index);
}

void EpubSearchResultsActivity::prewarmRowGlyphs(const int start) {
  const int total = listCount();
  int clamped = start;
  if (clamped > total - PREWARM_WINDOW) clamped = total - PREWARM_WINDOW;
  if (clamped < 0) clamped = 0;
  if (clamped == prewarmedStart) return;
  prewarmedStart = clamped;

  const int count = std::min(PREWARM_WINDOW, total - clamped);
  struct PrewarmCtx {
    const EpubSearchResultsActivity* self;
    int base;
    int count;
    mutable char labelScratch[ROW_LABEL_BUF_SIZE];
    mutable char snippetScratch[ROW_SNIPPET_BUF_SIZE];
  } ctx{this, clamped, count, {}, {}};

  const auto scale = uiScaleSpec();
  renderer.prewarmFallbackText(
      scale.bodyFontId,
      [](const void* p, const uint32_t i) -> const char* {
        const auto* c = static_cast<const PrewarmCtx*>(p);
        if (i >= static_cast<uint32_t>(c->count)) return nullptr;
        return c->self->chapterLabelFor(static_cast<size_t>(c->base) + i, c->labelScratch, sizeof(c->labelScratch));
      },
      &ctx, static_cast<uint32_t>(count));

  renderer.prewarmFallbackText(
      scale.smallFontId,
      [](const void* p, const uint32_t i) -> const char* {
        const auto* c = static_cast<const PrewarmCtx*>(p);
        if (i == static_cast<uint32_t>(c->count)) return c->self->query.c_str();
        if (i > static_cast<uint32_t>(c->count)) return nullptr;
        c->self->formatSnippetFor(static_cast<size_t>(c->base) + i, c->snippetScratch, sizeof(c->snippetScratch));
        return c->snippetScratch;
      },
      &ctx, static_cast<uint32_t>(count + 1));
}

void EpubSearchResultsActivity::activateIndex(const int index) {
  if (index < 0 || index >= listCount()) return;
  app.clearTapFlash();

  ProgressChangeResult change;
  change.spineIndex = results[index].spineIndex;
  change.hasVisibleTextOffset = true;
  change.visibleTextOffset = results[index].visibleTextOffset;
  setResult(change);
  finish();
}

void EpubSearchResultsActivity::onBackButton() {
  ActivityResult res;
  res.isCancelled = true;
  setResult(std::move(res));
  finish();
}

void EpubSearchResultsActivity::buildScreen(UiScreen& screen) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, true, false);
  const int subheaderHeight = renderer.getLineHeight(SMALL_FONT_ID) + 12;

  screen.setContentMarginFromScreen(fui::Insets{
      static_cast<int16_t>(safe.y + metrics.topPadding + metrics.headerHeight + subheaderHeight),
      static_cast<int16_t>(renderer.getScreenWidth() - (safe.x + safe.width)),
      static_cast<int16_t>(renderer.getScreenHeight() - (safe.y + safe.height)), static_cast<int16_t>(safe.x)});
  screen.spacer(static_cast<int16_t>(metrics.verticalSpacing));

  if (results.empty()) {
    screen.centeredText(tr(STR_NO_MATCHES_FOUND), screen.theme().bodyText);
    return;
  }

  fui::ListProps props;
  props.rowProvider = &EpubSearchResultsActivity::provideRow;
  props.rowProviderCtx = this;
  props.count = static_cast<uint16_t>(results.size());
  props.action = ACTION_ROW;
  props.inputMask = fui::InputTouch;
  syncListViewport(screen, props);
  prewarmRowGlyphs(nav.top);
  screen.list(props);
}

void EpubSearchResultsActivity::drawChrome() {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, true, false);
  const int headerY = safe.y + metrics.topPadding;
  GUI.drawHeader(renderer, UITheme::getInstance().getHeaderRect(renderer, true, false), tr(STR_SEARCH_RESULTS));

  const int subheaderY = headerY + metrics.headerHeight;
  const int lineHeight = renderer.getLineHeight(SMALL_FONT_ID);
  const int subheaderHeight = lineHeight + 12;
  const int textY = subheaderY + (subheaderHeight - lineHeight) / 2;

  // Right: "<N> matches" (or "<N>+ matches" when capped at maxResults)
  char matchesBuf[32];
  const char* matchUnit = (results.size() == 1 && !resultsTruncated) ? tr(STR_MATCH) : tr(STR_MATCHES);
  snprintf(matchesBuf, sizeof(matchesBuf), "%zu%s %s", results.size(), resultsTruncated ? "+" : "", matchUnit);
  const int matchesWidth = renderer.getTextWidth(SMALL_FONT_ID, matchesBuf);
  renderer.drawText(SMALL_FONT_ID, safe.x + safe.width - matchesWidth - 8, textY, matchesBuf, true);

  // Left: Query: "<query>" (clamped so it never overlaps the match count)
  char queryBuf[160];
  snprintf(queryBuf, sizeof(queryBuf), "%s \"%s\"", tr(STR_QUERY), query.c_str());
  const int maxQueryWidth = std::max(0, safe.width - matchesWidth - 24);
  const std::string truncatedQuery = renderer.truncatedText(SMALL_FONT_ID, queryBuf, maxQueryWidth);
  renderer.drawText(SMALL_FONT_ID, safe.x + 8, textY, truncatedQuery.c_str(), true);

  // Subtle separator line below the subheader
  renderer.drawLine(safe.x, subheaderY + subheaderHeight - 1, safe.x + safe.width - 1,
                    subheaderY + subheaderHeight - 1);
}

void EpubSearchResultsActivity::drawFooter() {
  if (results.empty()) {
    const auto labels = mappedInput.mapLabels(tr(STR_BACK), "", "", "");
    GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
    return;
  }
  UiListActivity::drawFooter();
}
