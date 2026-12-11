#pragma once

#include <LibraryIndexFile.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "RecentBooksStore.h"
#include "TabVisibilityPopup.h"
#include "activities/UiTabListActivity.h"
#include "components/OptionPopup.h"
#include "util/LibraryTabMask.h"

// One Library screen: every indexed book on the card shown by recency, title,
// author, or series. The Recent shelf orders by file modification time (when a book
// landed on the card) and pins the recently OPENED books from RecentBooksStore
// on top, so active reads and fresh arrivals share one list.
//
// The two-slot row is the whole point rather than a styling choice: the problem
// being solved is "I cannot find my books because I do not know the authors",
// and that is answered by a column the eye can sweep, not by a tidier filename.
//
// Rows render through fui::list on the UiTabListActivity ring (0 = the sort
// strip, 1..N = the books), which is what brings touch to rows and tabs. Titles
// wrap to two lines and are ellipsized beyond that; only rows with a long
// title grow taller. Title, Author, and Series collapse to their group
// headings; Series rows keep the volume number under a series-name heading.
//
// Only the visible window of rows is materialized per render (strings and
// ListItems for at most one page). The ordinary shelf therefore keeps one page
// of strings; an active search additionally uses one fallible uint16_t slot per
// indexed book so an allocation failure remains recoverable on the C3.
class LibraryListActivity final : public UiTabListActivity {
 public:
  LibraryListActivity(GfxRenderer& renderer, MappedInputManager& mappedInput);

  void onEnter() override;
  void onExit() override;

 protected:
  // --- UiListActivity / UiTabListActivity contract ---------------------------
  int listCount() const override;
  void buildScreen(UiScreen& screen) override;
  void activateIndex(int index) override;
  void onRowLongPress(int index) override;
#if FREEINK_CAP_TOUCH
  bool canSwipeDelete(int index) const override { return !groupsCollapsed && index >= 0 && index < listCount(); }
  void swipeDelete(int index) override;
#endif
  int tabCount() const override;
  int tabNavCount() const override { return library_tabs::COUNT; }
  int tabIdAt(int slot) const override;
  int activeTab() const override;
  const char* tabLabel(int index) const override;
  freeink::ui::TabIndicator tabIndicator(int index) const override;
  void onTabAction(int index) override;
  void onTabBarTrailingAction() override;
  void stepTab(int direction) override;
  freeink::ui::BitmapRef tabBarTrailingIcon() const override;
  bool tabBarTrailingFocused() const override;
  bool tabBarCompactText() const override;
  bool handleCustomInput() override;
  bool handleButtons() override;
  void navigateButtons() override;
  // The FreeInkUI header owns both the title and search touch target.
  void drawChrome() override {}
  void drawFooter() override;
  // OptionPopup is a self-contained modal: it owns rendering (and the button
  // hints) whenever it is up.
  void render(RenderLock&& lock) override;

 private:
  // The screen's own actions, after the base's ACTION_ROW / ACTION_TAB.
  static constexpr freeink::ui::ActionId ACTION_SEARCH = ACTION_TAB_USER;
  static constexpr freeink::ui::ActionId ACTION_REBUILD = ACTION_SEARCH + 1;
  static constexpr freeink::ui::ActionId ACTION_BACK = ACTION_REBUILD + 1;
#if FREEINK_CAP_TOUCH
  // A tap on an author heading in Author-sorted search results.
  static constexpr freeink::ui::ActionId ACTION_AUTHOR_HEADING = ACTION_BACK + 1;
#endif

  // Walk the card and write a fresh index. Blocking, with a popup: at ~70 books
  // it is well under a second, and it only runs when the index is missing or the
  // user asks.
  bool rebuildIndex();

  // Input
  void openSelectedBook();
  void openSearch();
  // Shared tail of row activation and the options menu's Open entry.
  void openBookByPath(const std::string& path);
  void promptRebuildIndex();
  void resetAfterRebuild();
  // Recent-row long-press menu: open / remove from recents / delete / rebuild.
  void showRecentBookOptions(int entry);
  void promptRemoveRecentBook(const std::string& path, const std::string& title);
  // Long-press delete owns the gesture where grouping does not apply: the
  // Recent sort, degraded lists, and any active search result.
  bool deleteEligible() const;
  // Resolves the row's path and title, then confirms via promptDeleteBookByPath.
  void promptDeleteBook(int entry);
  void promptDeleteBookByPath(const std::string& path, const std::string& title);
  bool collapseGroups(int bookEntry);
  void expandGroup(int groupEntry);
  void restoreExpandedList();
  void selectTab(int index, bool toggleIfActive);
  void toggleSortDirection();
  // Visible tab slots, in the fixed Recent/Title/Author/Series order.
  void rebuildVisibleTabs();
  bool isTabVisible(int tabId) const;
  int slotForTab(int tabId) const;
  void openTabPicker(bool fromGearButton = false);
  void applyVisibleTabs(uint8_t mask);
  // Sub-screens act on button press, so a button still held when we resume must
  // not also act here. Records what to swallow on the next release.
  void swallowHeldReleases();
  // Staged back-out shared by Button::Back and the header back arrow.
  void handleBackAction();
  static void searchActionTrampoline(const freeink::ui::ActionEvent& event, void* user);
  static void rebuildActionTrampoline(const freeink::ui::ActionEvent& event, void* user);
  static void backActionTrampoline(const freeink::ui::ActionEvent& event, void* user);
#if FREEINK_CAP_TOUCH
  static void authorHeadingTrampoline(const freeink::ui::ActionEvent& event, void* user);
  // Author-sorted search results: a heading tap narrows the list to every book
  // by that author; a tap on the heading there returns to the results.
  void toggleAuthorOnly(int entry);
  void leaveAuthorOnly();
#endif

  // Data
  void applyFilter();
  int bookRowCount() const;
  int rowFor(int entry) const;
  // fileName, when asked for, is the on-card name the row's icon derives from
  // (the display title may come from metadata and carry no extension).
  // seriesName/seriesIndex, when asked for, are read only for index rows;
  // seriesName alone skips the volume-number blob walk.
  bool rowTextFor(int entry, std::string& title, std::string& author, std::string* fileName = nullptr,
                  std::string* seriesName = nullptr, std::string* seriesIndex = nullptr);
  uint32_t titleInitialFor(int entry);
  bool buildGroupStarts();
  int groupForBook(int bookEntry) const;
  bool groupable() const;

  // Screen building
  void buildHeader(UiScreen& screen);
  // Materializes ListItems and their strings for the visible window only.
  void buildRows(UiScreen& screen);
  static void formatInitialHeading(uint32_t initial, std::string& out);
  void formatAuthorHeading(const std::string& author, std::string& out) const;
  void drawPositionReadout() const;
  void drawHoldHelp() const;
  const char* headerTitle() const override;

  // Ring 0 is the strip; the selected BOOK is ring - 1, with the strip keeping
  // row 0 as the working selection exactly as the pre-ring code did.
  int selectedEntry() const;
  bool tabsFocused() const { return ringPos() == 0; }

  // --- pinned recently-opened overlay ---------------------------------------
  // On the unfiltered Recent shelf the RecentBooksStore entries sit on top, in
  // read order; the modification-time list follows with those books skipped.
  // Entries below pinnedCount() are store rows; the rest go through rowFor().
  int pinnedCount() const;
  // Setting: the Recent tab lists opened books only.
  bool openedOnly() const;
  const RecentBook* storeBook(int entry) const;
  // Re-match the store against the index (chunked scan). Call whenever the
  // index or the store changes.
  void resolvePinned();
  // Direction-space translation of the matched rows. Call on sort toggles.
  void refreshOverlap();

  library::LibraryIndexFile index;
  int activeTabIndex = 0;
  // Visible tab IDs in display order; tabCount() is their count while
  // activeTabIndex stays the stable tab ID.
  uint8_t visibleTabIds[library_tabs::COUNT] = {0, 1, 2, 3};  // Recent, Title, Author, Series
  uint8_t visibleTabCount = library_tabs::COUNT;
  // The gear is the last stop in the tab-bar focus cycle on button devices.
  bool tabBarGearFocused = false;
  library::SortOrder sortOrder = library::SortOrder::RecentDesc;
  // One bit per tab; Recent starts descending (newest first).
  uint8_t descendingTabs = 1u << 0;
  // Set when the walk finished but the sort did not, so the screen can say the
  // order is discovery order rather than silently showing a wrong one.
  bool degraded = false;
  // The installed index has no trustworthy series order; hide the Series tab
  // without disabling the sorts that did build successfully.
  bool seriesUnavailable = false;
  // Reopening the index after a settings save or refresh failed. Keep the
  // refresh path available instead of pretending the sort is degraded.
  bool indexOpenFailed = false;

  // Rows surviving the current query, as positions in the active sort order.
  // Empty query means no filtering and this owns no allocation, so the ordinary
  // shelf pays nothing proportional to the library for the feature.
  std::string query;
  // The active query, pre-quoted for the header: headerTitle() returns a
  // stable c_str the render task can hold across a build.
  std::string headerSearchTitle;
  std::unique_ptr<uint16_t[]> filtered;
  uint16_t filteredCount = 0;
  bool filterFailed = false;
#if FREEINK_CAP_TOUCH
  // Author-only view of a search: while set, the filter keeps every book whose
  // author identity (LibraryIndexFile::readAuthorIdentity) is authorOnlyId
  // instead of the query's matches. The query stays, so leaving returns to its
  // results at the position saved in searchNav.
  bool authorOnly = false;
  std::string authorOnlyId;
  freeink::ui::ListNav searchNav;
#endif

  // One start row per group. Grouping is only offered for the sorted index, so
  // this fallible allocation is at most 8 KiB at the 4,096-book format cap and
  // is reused after its first successful allocation.
  std::unique_ptr<uint16_t[]> groupStarts;
  uint16_t groupCapacity = 0;
  uint16_t groupCount = 0;
  bool groupsCollapsed = false;
  freeink::ui::ListNav expandedNav;

  // Visible-window row storage, reused across renders (buildRows). Bounded by
  // the densest page, never by the library. Headings get their own storage:
  // the surname-first inversion must not overwrite the author slot, whose raw
  // value the next row's group comparison reads.
  std::vector<freeink::ui::ListItem> winItems;
  std::vector<std::string> winTitles;
  std::vector<std::string> winAuthors;
  std::vector<std::string> winHeaders;

  // Pinned overlay state: visible pins map to store entries and their RecentAsc
  // rows (0xFFFF when not indexed). Current-direction rows to skip are sorted
  // ascending, so unpinned entries map to sort rows with a <=10-step walk.
  uint16_t pinnedAscRows[RecentBooksStore::MAX_RECENT_BOOKS] = {};
  uint8_t pinnedStoreIndices[RecentBooksStore::MAX_RECENT_BOOKS] = {};
  uint16_t overlapRows[RecentBooksStore::MAX_RECENT_BOOKS] = {};
  uint8_t pinnedTotal = 0;
  uint8_t overlapCount = 0;

  bool lockNextConfirmRelease = false;
  bool lockNextBackRelease = false;

  // Row options modal (Recent long-press menu); owned here so it outlives the
  // touch event that opened it.
  OptionPopup optionPopup;
  TabVisibilityPopup tabVisibilityPopup;
};
