#pragma once

#include "activities/Activity.h"
#include "components/UiAppHost.h"
#include "util/ReadingStats.h"

// On-device reading statistics computed from the local session log.
// Two tabs: Overview (totals, streaks, weekly and hourly charts) and Books
// (per-book time, furthest progress and paged navigation).
class ReadingStatsActivity final : public Activity, private UiAppHost {
 public:
  ReadingStatsActivity(GfxRenderer& renderer, MappedInputManager& mappedInput);

  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;

 private:
  static constexpr freeink::ui::ActionId ACTION_TAB = 1;
  static constexpr freeink::ui::ActionId ACTION_PAGE = 2;
  static constexpr int BOOKS_PER_PAGE = 5;

  ReadingStats stats_;
  ReadingStatsLoader loader_;
  ReadingStatsLoader::Status loadStatus = ReadingStatsLoader::Status::Failed;
  int activeTab = 0;
  int booksPage = 0;

  // FreeInkUI prop structs embed a ~324-byte StyleSet. Keep them off the
  // render-task stack (locals stay under 256 bytes).
  freeink::ui::StyleSet cardStyles_;
  freeink::ui::TabBarProps tabProps_;
  freeink::ui::MetricCardProps metricCardProps_;
  freeink::ui::ButtonProps pagerButtonProps_;
  freeink::ui::ProgressBarProps bookProgressProps_;

  static void screenTrampoline(UiScreen& screen, void* user);
  static void tabActionTrampoline(const freeink::ui::ActionEvent& event, void* user);
  static void pageActionTrampoline(const freeink::ui::ActionEvent& event, void* user);

  void buildScreen(UiScreen& screen);
  void buildTabs(UiScreen& screen);
  void buildOverview(UiScreen& screen);
  void buildHero(UiScreen& screen, int16_t pad, int16_t gap);
  void buildSummaryCards(UiScreen& screen, int16_t pad, int16_t gap);
  void drawMetricRow(UiScreen& screen, const char* leftLabel, const char* leftValue, const char* leftCaption,
                     const char* rightLabel, const char* rightValue, const char* rightCaption, int16_t pad,
                     int16_t gap);
  void buildWeekChart(UiScreen& screen, int16_t pad, int16_t gap);
  void buildHourChart(UiScreen& screen, int16_t pad, int16_t gap);
  void buildBooks(UiScreen& screen);
  void drawBookEntry(UiScreen& screen, const ReadingStatsBook& book, int16_t pad, int16_t gap);
  void buildBookPager(UiScreen& screen, const freeink::ui::Rect& pager, int page, int pageCount);
  void handleTabAction(int tab);
  void handlePageAction(int delta);
  int bookPageCount() const;
  void changeTab(int tab);
  void changePage(int page);

  int clampedBooksPage() const;
};
