#include "ReadingStatsActivity.h"

#include <GfxRenderer.h>
#include <I18n.h>

#include <algorithm>
#include <cstdio>

#include "MappedInputManager.h"
#include "activities/RenderLock.h"
#include "components/CatalogScreens.h"
#include "components/UITheme.h"
#include "sync/ReadingSessionLog.h"

namespace fui = freeink::ui;
using UiScreen = UiAppHost::UiScreen;

namespace {
constexpr size_t LOAD_LINES_PER_LOOP = 8;

const StrId WEEKDAY_KEYS[7] = {
    StrId::STR_READING_STATS_MON, StrId::STR_READING_STATS_TUE, StrId::STR_READING_STATS_WED,
    StrId::STR_READING_STATS_THU, StrId::STR_READING_STATS_FRI, StrId::STR_READING_STATS_SAT,
    StrId::STR_READING_STATS_SUN,
};

const char* weekdayLabel(const int index) {
  if (index < 0 || index >= 7) return "";
  return I18N.get(WEEKDAY_KEYS[index]);
}

const char* pluralLabel(const uint32_t count, const StrId singular, const StrId plural) {
  return I18N.get(count == 1 ? singular : plural);
}

void formatDurationLocalized(const uint32_t seconds, char* out, const size_t outSize) {
  const ReadingStatsDurationFormats formats{
      tr(STR_READING_STATS_DURATION_SECONDS), tr(STR_READING_STATS_DURATION_MINUTES),
      tr(STR_READING_STATS_DURATION_HOURS), tr(STR_READING_STATS_DURATION_HOURS_MINUTES)};
  ReadingStats::formatDuration(seconds, formats, out, outSize);
}

void drawCardBackground(UiScreen& screen, const fui::Rect& rect) {
  screen.target().fill(rect, fui::Paint::solid(fui::Color::White), 8);
  screen.target().stroke(rect, fui::Paint::solid(fui::Color::Black), 1, 8);
}

// Draws a tiny bar chart inside chartRect from the bottom edge up. All-zero
// data still leaves the baseline visible.
void drawBars(UiScreen& screen, const fui::Rect& chartRect, const uint32_t* values, const int count,
              const int16_t barWidth, const uint32_t maxValue) {
  const int16_t baselineY = chartRect.bottom();
  screen.target().fill(fui::Rect{chartRect.x, baselineY, chartRect.width, 1}, fui::Paint::solid(fui::Color::Black));
  if (count <= 0 || chartRect.width <= 0 || maxValue == 0) return;
  const int16_t slotW = static_cast<int16_t>(chartRect.width / count);
  if (slotW <= 0) return;
  const int16_t usedW = static_cast<int16_t>(slotW * count);
  const int16_t startX = static_cast<int16_t>(chartRect.x + (chartRect.width - usedW) / 2);
  const int16_t w = std::min<int16_t>(barWidth, slotW);
  for (int i = 0; i < count; ++i) {
    if (values[i] == 0) continue;
    int32_t h = static_cast<int32_t>(chartRect.height) * values[i] / maxValue;
    if (h < 2) h = 2;
    if (h > chartRect.height) h = chartRect.height;
    const int16_t x = static_cast<int16_t>(startX + i * slotW + (slotW - w) / 2);
    screen.target().fill(fui::Rect{x, static_cast<int16_t>(baselineY - h), w, static_cast<int16_t>(h)},
                         fui::Paint::solid(fui::Color::Black));
  }
}

void appendText(char* buffer, const size_t size, size_t& used, const char* text) {
  if (!buffer || used + 1 >= size) return;
  const int written = std::snprintf(buffer + used, size - used, "%s", text ? text : "");
  if (written < 0) return;
  used += std::min<size_t>(static_cast<size_t>(written), size - 1 - used);
}
}  // namespace

ReadingStatsActivity::ReadingStatsActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
    : Activity("ReadingStats", renderer, mappedInput), UiAppHost(renderer) {
  cardStyles_.explicitlySet = true;
  cardStyles_.normal.background = fui::Paint::solid(fui::Color::White);
  cardStyles_.normal.foreground = fui::Paint::solid(fui::Color::Black);
  cardStyles_.normal.border = fui::Paint::solid(fui::Color::Black);
  cardStyles_.normal.borderWidth = 1;
  cardStyles_.normal.radius = 8;
}

void ReadingStatsActivity::onEnter() {
  Activity::onEnter();
  resetUi();
  loader_.cancel();
  loadStatus = loader_.begin(stats_, readingSessionLog::clockNow());
  app.on(ACTION_TAB, &ReadingStatsActivity::tabActionTrampoline, this);
  app.on(ACTION_PAGE, &ReadingStatsActivity::pageActionTrampoline, this);
  app.setScreen(&ReadingStatsActivity::screenTrampoline, this);
  requestUpdate();
}

void ReadingStatsActivity::onExit() {
  loader_.cancel();
  Activity::onExit();
}

void ReadingStatsActivity::screenTrampoline(UiScreen& screen, void* user) {
  static_cast<ReadingStatsActivity*>(user)->buildScreen(screen);
}

void ReadingStatsActivity::tabActionTrampoline(const fui::ActionEvent& event, void* user) {
  static_cast<ReadingStatsActivity*>(user)->handleTabAction(event.value);
}

void ReadingStatsActivity::pageActionTrampoline(const fui::ActionEvent& event, void* user) {
  static_cast<ReadingStatsActivity*>(user)->handlePageAction(event.value);
}

int ReadingStatsActivity::bookPageCount() const {
  if (stats_.bookCount == 0) return 1;
  return (stats_.bookCount + BOOKS_PER_PAGE - 1) / BOOKS_PER_PAGE;
}

int ReadingStatsActivity::clampedBooksPage() const { return std::clamp(booksPage, 0, bookPageCount() - 1); }

void ReadingStatsActivity::changeTab(const int tab) {
  if (tab < 0 || tab > 1 || tab == activeTab) return;
  {
    RenderLock lock;
    activeTab = tab;
    booksPage = 0;
  }
  app.clearTapFlash();
  requestUpdate();
}

void ReadingStatsActivity::changePage(const int page) {
  const int next = std::clamp(page, 0, bookPageCount() - 1);
  if (next == booksPage) return;
  {
    RenderLock lock;
    booksPage = next;
  }
  app.clearTapFlash();
  requestUpdate();
}

void ReadingStatsActivity::handleTabAction(const int tab) { changeTab(tab); }

void ReadingStatsActivity::handlePageAction(const int delta) {
  if (activeTab != 1) return;
  changePage(clampedBooksPage() + delta);
}

void ReadingStatsActivity::loop() {
  const auto route = routeTouch(mappedInput);
  if (route.routed && app.invalidated()) requestUpdate();
  if (route) return;

  using Button = MappedInputManager::Button;
  if (mappedInput.wasReleased(Button::Back)) {
    finish();
    return;
  }
  if (loadStatus == ReadingStatsLoader::Status::Loading) {
    const auto next = loader_.step(LOAD_LINES_PER_LOOP);
    if (next != ReadingStatsLoader::Status::Loading) {
      {
        RenderLock lock;
        loadStatus = next;
      }
      requestUpdate();
    }
    return;
  }
  if (mappedInput.wasReleased(Button::Confirm)) {
    changeTab(activeTab == 0 ? 1 : 0);
    return;
  }
  if (mappedInput.wasReleased(Button::Left) || mappedInput.wasReleased(Button::ScreenLeft)) {
    changeTab(activeTab - 1);
    return;
  }
  if (mappedInput.wasReleased(Button::Right) || mappedInput.wasReleased(Button::ScreenRight)) {
    changeTab(activeTab + 1);
    return;
  }
  const bool up = mappedInput.wasReleased(Button::Up) || mappedInput.wasReleased(Button::ScreenUp);
  const bool down = mappedInput.wasReleased(Button::Down) || mappedInput.wasReleased(Button::ScreenDown);
  if (activeTab == 0) {
    if (up || down) {
      changeTab(1);
      return;
    }
  } else {
    if (up) {
      changePage(clampedBooksPage() + 1);
      return;
    }
    if (down) {
      changePage(clampedBooksPage() - 1);
      return;
    }
  }

  const auto swipe = mappedInput.wasSwipe();
  if (swipe == MappedInputManager::SwipeDir::Left) {
    if (activeTab == 0) changeTab(1);
    return;
  }
  if (swipe == MappedInputManager::SwipeDir::Right) {
    if (activeTab == 1) changeTab(0);
    return;
  }
  if (activeTab == 1) {
    if (swipe == MappedInputManager::SwipeDir::Up) {
      changePage(clampedBooksPage() + 1);
      return;
    }
    if (swipe == MappedInputManager::SwipeDir::Down) {
      changePage(clampedBooksPage() - 1);
      return;
    }
  }
}

void ReadingStatsActivity::render(RenderLock&&) {
  renderer.clearScreen();
  renderUi();
  const auto labels = mappedInput.mapLabels(tr(STR_BACK), "", "", "");
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  renderer.displayBuffer();
}

void ReadingStatsActivity::buildScreen(UiScreen& screen) {
  catalogScreenHeader(screen, renderer, tr(STR_READING_STATS));
  buildTabs(screen);

  if (loadStatus == ReadingStatsLoader::Status::Failed) {
    catalogCenteredBlock(screen, {{tr(STR_READING_STATS_LOAD_ERROR), true}});
    return;
  }
  if (loadStatus == ReadingStatsLoader::Status::Loading || !stats_.loaded) {
    catalogCenteredBlock(screen, {{tr(STR_LOADING_POPUP), true}});
    return;
  }
  if (stats_.totalSessions == 0) {
    catalogCenteredBlock(screen,
                         {{tr(STR_READING_STATS_NO_SESSIONS), true}, {tr(STR_READING_STATS_NO_SESSIONS_HINT), false}});
    return;
  }
  if (activeTab == 0) {
    buildOverview(screen);
  } else {
    buildBooks(screen);
  }
}

void ReadingStatsActivity::buildTabs(UiScreen& screen) {
  const auto& theme = screen.theme();
  const auto& metrics = UITheme::getInstance().getMetrics();

  fui::TabItem tabs[2] = {
      fui::tabItem(0, activeTab == 0, true, tr(STR_READING_STATS_OVERVIEW)),
      fui::tabItem(1, activeTab == 1, true, tr(STR_READING_STATS_BOOKS)),
  };
  tabProps_.tabs = tabs;
  tabProps_.count = 2;
  tabProps_.action = ACTION_TAB;
  tabProps_.inputMask = fui::InputTouch;
  tabProps_.text = theme.smallText;
  tabProps_.gap = static_cast<int16_t>(metrics.tabSpacing);
  tabProps_.tabInset = fui::Insets{2, 4, 4, 4};
  tabProps_.contentInset = fui::Insets{2, 0, 2, 0};
  tabProps_.minTouchSize = theme.minTouchSize;
  tabProps_.tabStyles.explicitlySet = true;
  tabProps_.tabStyles.normal.foreground = fui::Paint::solid(fui::Color::Black);
  tabProps_.tabStyles.selected.background = fui::Paint::solid(fui::Color::Black);
  tabProps_.tabStyles.selected.foreground = fui::Paint::solid(fui::Color::White);
  tabProps_.tabStyles.selected.radius = theme.listRowRadius > 0 ? theme.listRowRadius : 6;
  tabProps_.tabStyles.focused = tabProps_.tabStyles.selected;
  tabProps_.tabStyles.active = tabProps_.tabStyles.selected;

  const int16_t lineHeight = screen.target().lineHeight(tabProps_.text.font);
  const int16_t preferredHeight = mappedInput.hasTouch() ? 44 : static_cast<int16_t>(metrics.tabBarHeight);
  const int16_t bandHeight = std::max<int16_t>(preferredHeight, static_cast<int16_t>(lineHeight + 10));
  const fui::Rect contentTabRect = screen.takeTop(bandHeight);
  const int16_t divider = std::max<int16_t>(1, static_cast<int16_t>(metrics.headerUnderlineSize));
  const int16_t side = static_cast<int16_t>(metrics.contentSidePadding);
  const fui::Rect slotsRect{static_cast<int16_t>(contentTabRect.x + side), contentTabRect.y,
                            static_cast<int16_t>(contentTabRect.width - 2 * side),
                            static_cast<int16_t>(contentTabRect.height - divider)};
  tabProps_.divider = false;
  fui::tabBar(screen.frame(), slotsRect, tabProps_);
  screen.target().fill(fui::Rect{contentTabRect.x, static_cast<int16_t>(contentTabRect.bottom() - divider),
                                 contentTabRect.width, divider},
                       fui::Paint::solid(fui::Color::Black));
  screen.spacer(static_cast<int16_t>(metrics.verticalSpacing));
}

void ReadingStatsActivity::buildOverview(UiScreen& screen) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int16_t pad = static_cast<int16_t>(metrics.contentSidePadding);
  const int16_t gap = screen.theme().spaceSm;
  buildHero(screen, pad, gap);
  buildSummaryCards(screen, pad, gap);
  buildWeekChart(screen, pad, gap);
  buildHourChart(screen, pad, gap);
}

void ReadingStatsActivity::buildHero(UiScreen& screen, const int16_t pad, const int16_t gap) {
  const auto& theme = screen.theme();
  const int16_t smallLh = screen.target().lineHeight(theme.smallText.font);
  const int16_t bodyLh = screen.target().lineHeight(theme.bodyText.font);
  // Height follows the active font metrics so label, value and caption never
  // collide on other themes or fonts.
  const int16_t heroH = static_cast<int16_t>(8 + smallLh + 3 + bodyLh + 4 + smallLh + 8);
  const int16_t h = std::min<int16_t>(heroH, screen.body().height);
  fui::Rect hero = screen.takeTop(h, gap).inset(fui::Insets{0, pad, 0, pad});
  drawCardBackground(screen, hero);

  char duration[20];
  formatDurationLocalized(stats_.totalSeconds, duration, sizeof(duration));
  fui::TextStyle label = theme.smallText;
  label.align = fui::TextAlign::Left;
  fui::TextStyle value = theme.bodyText;
  value.align = fui::TextAlign::Left;
  value.bold = true;
  fui::TextStyle caption = theme.smallText;
  caption.align = fui::TextAlign::Left;

  const int16_t textX = static_cast<int16_t>(hero.x + 12);
  const int16_t textW = static_cast<int16_t>(hero.width - 24);
  const int16_t labelY = static_cast<int16_t>(hero.y + 8);
  const int16_t valueY = static_cast<int16_t>(labelY + smallLh + 3);
  const int16_t captionY = static_cast<int16_t>(valueY + bodyLh + 4);
  screen.target().text(fui::Rect{textX, labelY, textW, smallLh}, tr(STR_READING_STATS_TOTAL_TIME), label);
  screen.target().text(fui::Rect{textX, valueY, textW, bodyLh}, duration, value);

  char activeBuf[28];
  std::snprintf(
      activeBuf, sizeof(activeBuf), "%u %s", static_cast<unsigned>(stats_.activeDays),
      pluralLabel(stats_.activeDays, StrId::STR_READING_STATS_ACTIVE_DAY, StrId::STR_READING_STATS_ACTIVE_DAYS));
  char sessionsBuf[28];
  std::snprintf(sessionsBuf, sizeof(sessionsBuf), "%u %s", static_cast<unsigned>(stats_.totalSessions),
                pluralLabel(stats_.totalSessions, StrId::STR_READING_STATS_SESSION, StrId::STR_READING_STATS_SESSIONS));
  char captionBuf[72];
  std::snprintf(captionBuf, sizeof(captionBuf), "%s · %s", activeBuf, sessionsBuf);
  screen.target().text(fui::Rect{textX, captionY, textW, smallLh}, captionBuf, caption);
}

void ReadingStatsActivity::drawMetricRow(UiScreen& screen, const char* leftLabel, const char* leftValue,
                                         const char* leftCaption, const char* rightLabel, const char* rightValue,
                                         const char* rightCaption, const int16_t pad, const int16_t gap) {
  const auto& theme = screen.theme();
  const int16_t smallLh = screen.target().lineHeight(theme.smallText.font);
  const int16_t bodyLh = screen.target().lineHeight(theme.bodyText.font);
  const int16_t cardH = static_cast<int16_t>(4 + smallLh + 1 + bodyLh + 4 + smallLh + 4);
  const int16_t h = std::min<int16_t>(cardH, screen.body().height);
  const int16_t columnGap = theme.spaceSm;
  const int16_t columnW = static_cast<int16_t>((screen.body().width - 2 * pad - columnGap) / 2);

  fui::Rect row = screen.takeTop(h, gap);
  row.x = static_cast<int16_t>(row.x + pad);
  row.width = static_cast<int16_t>(row.width - 2 * pad);
  const fui::Rect cards[2] = {
      fui::Rect{row.x, row.y, columnW, row.height},
      fui::Rect{static_cast<int16_t>(row.x + columnW + columnGap), row.y,
                static_cast<int16_t>(row.width - columnW - columnGap), row.height},
  };
  const char* labels[2] = {leftLabel, rightLabel};
  const char* values[2] = {leftValue, rightValue};
  const char* captions[2] = {leftCaption, rightCaption};
  for (int i = 0; i < 2; ++i) {
    auto& props = metricCardProps_;
    props.label = labels[i];
    props.value = values[i];
    props.caption = captions[i];
    props.labelText = theme.smallText;
    props.valueText = theme.bodyText;
    props.valueText.bold = true;
    props.captionText = theme.smallText;
    props.styles = cardStyles_;
    props.padding = fui::Insets{4, 4, 4, 4};
    props.gap = 1;
    props.centered = true;
    fui::metricCard(screen.frame(), cards[i], props);
  }
}

void ReadingStatsActivity::buildSummaryCards(UiScreen& screen, const int16_t pad, const int16_t gap) {
  {
    char todayBuf[16];
    const char* todayCaption = nullptr;
    if (!stats_.hasClock) {
      std::snprintf(todayBuf, sizeof(todayBuf), "--");
      todayCaption = tr(STR_READING_STATS_NO_CLOCK);
    } else {
      formatDurationLocalized(stats_.todaySeconds, todayBuf, sizeof(todayBuf));
      todayCaption =
          stats_.todaySeconds == 0 ? tr(STR_READING_STATS_NO_READING_TODAY) : weekdayLabel(stats_.todayWeekIndex);
    }
    char streakBuf[28];
    std::snprintf(streakBuf, sizeof(streakBuf), "%u %s", static_cast<unsigned>(stats_.currentStreak),
                  pluralLabel(stats_.currentStreak, StrId::STR_READING_STATS_DAY, StrId::STR_READING_STATS_DAYS));
    char longestBuf[36];
    std::snprintf(longestBuf, sizeof(longestBuf), tr(STR_READING_STATS_LONGEST_STREAK),
                  static_cast<unsigned>(stats_.longestStreak),
                  pluralLabel(stats_.longestStreak, StrId::STR_READING_STATS_DAY, StrId::STR_READING_STATS_DAYS));
    drawMetricRow(screen, tr(STR_READING_STATS_TODAY), todayBuf, todayCaption, tr(STR_READING_STATS_CURRENT_STREAK),
                  streakBuf, longestBuf, pad, gap);
  }
  {
    char booksBuf[12];
    std::snprintf(booksBuf, sizeof(booksBuf), "%u", static_cast<unsigned>(stats_.startedBooks));
    char finishedBuf[24];
    std::snprintf(finishedBuf, sizeof(finishedBuf), tr(STR_READING_STATS_FINISHED_COUNT),
                  static_cast<unsigned>(stats_.finishedBooks));
    char averageBuf[20];
    const uint32_t averageSeconds = stats_.activeDays > 0 ? stats_.totalSeconds / stats_.activeDays : 0;
    formatDurationLocalized(averageSeconds, averageBuf, sizeof(averageBuf));
    drawMetricRow(screen, tr(STR_READING_STATS_BOOKS_STARTED), booksBuf, finishedBuf,
                  tr(STR_READING_STATS_DAILY_AVERAGE), averageBuf, tr(STR_READING_STATS_PER_ACTIVE_DAY), pad, gap);
  }
}

void ReadingStatsActivity::buildWeekChart(UiScreen& screen, const int16_t pad, const int16_t gap) {
  const auto& theme = screen.theme();
  const int16_t smallLh = screen.target().lineHeight(theme.smallText.font);
  const bool compact = screen.body().height < 480;
  const int16_t weekBars = compact ? 54 : 110;
  const int16_t weekH = static_cast<int16_t>(smallLh + 4 + weekBars + 4 + smallLh);
  const int16_t h = std::min<int16_t>(weekH, screen.body().height);
  const fui::Rect week = screen.takeTop(h, gap).inset(fui::Insets{0, pad, 0, pad});
  const fui::Rect titleRect{week.x, week.y, week.width, smallLh};
  const int16_t chartTop = static_cast<int16_t>(week.y + smallLh + 4);
  const fui::Rect chartRect{week.x, chartTop, week.width, weekBars};
  const int16_t labelsY = static_cast<int16_t>(chartRect.bottom() + 4);
  const fui::Rect labelsRect{week.x, labelsY, week.width, smallLh};

  uint32_t weekTotal = 0;
  uint32_t maxWeek = 0;
  for (int i = 0; i < 7; ++i) {
    weekTotal += stats_.weekSeconds[i];
    maxWeek = std::max(maxWeek, stats_.weekSeconds[i]);
  }
  char weekDur[20];
  formatDurationLocalized(weekTotal, weekDur, sizeof(weekDur));
  char titleBuf[72];
  std::snprintf(titleBuf, sizeof(titleBuf), tr(STR_READING_STATS_THIS_WEEK), weekDur);
  fui::TextStyle titleStyle = theme.smallText;
  titleStyle.bold = true;
  screen.target().text(titleRect, titleBuf, titleStyle);

  drawBars(screen, chartRect, stats_.weekSeconds, 7, 16, maxWeek);

  const int16_t slotW = static_cast<int16_t>(labelsRect.width / 7);
  const int16_t usedW = static_cast<int16_t>(slotW * 7);
  const int16_t startX = static_cast<int16_t>(labelsRect.x + (labelsRect.width - usedW) / 2);
  for (int i = 0; i < 7; ++i) {
    fui::TextStyle dayStyle = theme.smallText;
    dayStyle.align = fui::TextAlign::Center;
    dayStyle.bold = stats_.hasClock && i == stats_.todayWeekIndex;
    screen.target().text(fui::Rect{static_cast<int16_t>(startX + i * slotW), labelsRect.y, slotW, smallLh},
                         weekdayLabel(i), dayStyle);
  }
}

void ReadingStatsActivity::buildHourChart(UiScreen& screen, const int16_t pad, const int16_t gap) {
  const auto& theme = screen.theme();
  const int16_t smallLh = screen.target().lineHeight(theme.smallText.font);
  const bool compact = screen.body().height < 480;
  const int16_t hourBars = compact ? 38 : 70;
  const int16_t hourH = static_cast<int16_t>(smallLh + 4 + hourBars);
  const int16_t h = std::min<int16_t>(hourH, screen.body().height);
  const fui::Rect hour = screen.takeTop(h, gap).inset(fui::Insets{0, pad, 0, pad});
  const fui::Rect titleRect{hour.x, hour.y, hour.width, smallLh};
  const fui::Rect chartRect{hour.x, static_cast<int16_t>(hour.y + smallLh + 4), hour.width, hourBars};

  uint32_t maxHour = 0;
  int peakHour = -1;
  for (int i = 0; i < 24; ++i) {
    if (stats_.hourlySeconds[i] > maxHour) {
      maxHour = stats_.hourlySeconds[i];
      peakHour = i;
    }
  }
  fui::TextStyle titleStyle = theme.smallText;
  titleStyle.bold = true;
  if (peakHour >= 0) {
    char peakBuf[32];
    std::snprintf(peakBuf, sizeof(peakBuf), tr(STR_READING_STATS_PEAK_HOUR), peakHour);
    char titleBuf[72];
    std::snprintf(titleBuf, sizeof(titleBuf), tr(STR_READING_STATS_READING_BY_HOUR_PEAK), peakBuf);
    screen.target().text(titleRect, titleBuf, titleStyle);
  } else {
    screen.target().text(titleRect, tr(STR_READING_STATS_READING_BY_HOUR), titleStyle);
  }
  drawBars(screen, chartRect, stats_.hourlySeconds, 24, 10, maxHour);
}

void ReadingStatsActivity::buildBooks(UiScreen& screen) {
  const auto& theme = screen.theme();
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int16_t pad = static_cast<int16_t>(metrics.contentSidePadding);
  const int16_t gap = theme.spaceSm;
  const int16_t smallLh = screen.target().lineHeight(theme.smallText.font);
  const int pageCount = bookPageCount();
  const int page = std::max(0, std::min(booksPage, pageCount - 1));

  // Reserve the pager at the bottom before laying out the list.
  fui::Rect pager;
  if (pageCount > 1) {
    pager = screen.takeBottom(theme.minTouchSize, gap);
  }

  char summary[48];
  std::snprintf(summary, sizeof(summary), tr(STR_READING_STATS_BOOKS_SUMMARY),
                static_cast<unsigned>(stats_.startedBooks), static_cast<unsigned>(stats_.finishedBooks));
  fui::TextStyle summaryStyle = theme.smallText;
  screen.target().text(screen.takeTop(smallLh, gap).inset(fui::Insets{0, pad, 0, pad}), summary, summaryStyle);

  const int start = page * BOOKS_PER_PAGE;
  const int end = std::min(start + BOOKS_PER_PAGE, static_cast<int>(stats_.bookCount));
  for (int i = start; i < end; ++i) {
    drawBookEntry(screen, stats_.books[i], pad, gap);
  }

  if (pageCount > 1) buildBookPager(screen, pager, page, pageCount);
}

void ReadingStatsActivity::drawBookEntry(UiScreen& screen, const ReadingStatsBook& book, const int16_t pad,
                                         const int16_t gap) {
  const auto& theme = screen.theme();
  const int16_t smallLh = screen.target().lineHeight(theme.smallText.font);
  const int16_t bodyLh = screen.target().lineHeight(theme.bodyText.font);
  const int16_t entryH = static_cast<int16_t>(bodyLh + 2 + smallLh + 5 + 4);
  if (screen.body().height < entryH) return;
  const fui::Rect entry = screen.takeTop(entryH, gap).inset(fui::Insets{0, pad, 0, pad});

  fui::TextStyle titleStyle = theme.bodyText;
  titleStyle.bold = true;
  titleStyle.maxLines = 1;
  screen.target().text(fui::Rect{entry.x, entry.y, entry.width, bodyLh},
                       book.title[0] ? book.title : tr(STR_READING_STATS_UNKNOWN_BOOK), titleStyle);

  char duration[20];
  formatDurationLocalized(book.seconds, duration, sizeof(duration));
  char sessionsBuf[28];
  std::snprintf(sessionsBuf, sizeof(sessionsBuf), "%u %s", static_cast<unsigned>(book.sessions),
                pluralLabel(book.sessions, StrId::STR_READING_STATS_SESSION, StrId::STR_READING_STATS_SESSIONS));
  char meta[96];
  size_t used = 0;
  meta[0] = '\0';
  if (book.finished) {
    appendText(meta, sizeof(meta), used, tr(STR_READING_STATS_FINISHED));
    appendText(meta, sizeof(meta), used, " · ");
  } else if (book.maxProgressBp > 0) {
    char progress[8];
    const unsigned percent = (static_cast<unsigned>(book.maxProgressBp) + 50) / 100;
    std::snprintf(progress, sizeof(progress), "%u%%", percent);
    appendText(meta, sizeof(meta), used, progress);
    appendText(meta, sizeof(meta), used, " · ");
  }
  appendText(meta, sizeof(meta), used, duration);
  appendText(meta, sizeof(meta), used, " · ");
  appendText(meta, sizeof(meta), used, sessionsBuf);
  fui::TextStyle metaStyle = theme.smallText;
  metaStyle.maxLines = 1;
  screen.target().text(fui::Rect{entry.x, static_cast<int16_t>(entry.y + bodyLh + 2), entry.width, smallLh}, meta,
                       metaStyle);

  const fui::Rect barRect{entry.x, static_cast<int16_t>(entry.y + bodyLh + 2 + smallLh + 5), entry.width, 4};
  auto& progressProps = bookProgressProps_;
  progressProps.value = book.maxProgressBp;
  progressProps.max = 10000;
  progressProps.track = fui::Paint::solid(fui::Color::LightGray);
  progressProps.fill = fui::Paint::solid(fui::Color::Black);
  progressProps.radius = 2;
  progressProps.minFill = book.maxProgressBp > 0 ? 4 : 0;
  fui::progressBar(screen.frame(), barRect, progressProps);
}

void ReadingStatsActivity::buildBookPager(UiScreen& screen, const fui::Rect& pager, const int page,
                                          const int pageCount) {
  const auto& theme = screen.theme();
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int16_t pad = static_cast<int16_t>(metrics.contentSidePadding);
  const int16_t smallLh = screen.target().lineHeight(theme.smallText.font);
  const int16_t buttonW = std::min<int16_t>(110, static_cast<int16_t>(pager.width / 3));
  const fui::Rect prevRect{static_cast<int16_t>(pager.x + pad), pager.y, buttonW, pager.height};
  const fui::Rect nextRect{static_cast<int16_t>(pager.right() - pad - buttonW), pager.y, buttonW, pager.height};
  auto& button = pagerButtonProps_;
  button.action = ACTION_PAGE;
  button.inputMask = fui::InputTouch;
  button.text = theme.smallText;
  button.styles = theme.button;
  button.styles.normal.border = fui::Paint::solid(fui::Color::Black);
  button.styles.normal.borderWidth = 1;
  button.radius = theme.controlRadius;
  button.minTouchSize = theme.minTouchSize;
  button.label = tr(STR_READING_STATS_PREV);
  button.value = -1;
  button.enabled = page > 0;
  fui::button(screen.frame(), prevRect, button);
  button.label = tr(STR_READING_STATS_NEXT);
  button.value = 1;
  button.enabled = page + 1 < pageCount;
  fui::button(screen.frame(), nextRect, button);

  char pageBuf[32];
  std::snprintf(pageBuf, sizeof(pageBuf), tr(STR_READING_STATS_PAGE), static_cast<unsigned>(page + 1),
                static_cast<unsigned>(pageCount));
  fui::TextStyle pageStyle = theme.smallText;
  pageStyle.align = fui::TextAlign::Center;
  screen.target().text(fui::Rect{static_cast<int16_t>(prevRect.right() + 4),
                                 static_cast<int16_t>(pager.y + (pager.height - smallLh) / 2),
                                 static_cast<int16_t>(nextRect.x - prevRect.right() - 8), smallLh},
                       pageBuf, pageStyle);
}
