#pragma once

#include <vector>

#include "GfxRenderer.h"
#include "MappedInputManager.h"
#include "components/UiAppHost.h"
#include "components/UiTabBand.h"
#include "components/themes/BaseTheme.h"

// The Library's views and the switch between them. The cover Library draws no band: its header
// title menu picks a shelf, and Files opens from the header's folder button or that menu.
// activate() is how either Library reaches Files (the SD browser) or comes back.
//
// With Library View = List the list draws its own band: Recent, Title, Author, then Files on
// devices with buttons only (touch devices get the header's folder button instead).
namespace LibraryTabs {

enum Tab : int { Books = 0, Shelves = 1, Files = 2 };

// Library View = List: the band is the list's, in every theme.
bool listView();

// 3 in the Cover Grid theme, 2 elsewhere, 4 with Library View = List.
int count();

// The index of the Files tab in the current band.
int filesTab();

// The band's tabs with `active` marked, for UiTabBand; returns how many. `tabs` holds MAX_TABS.
constexpr int MAX_TABS = 4;
int bandItems(freeink::ui::TabItem* tabs, int active);
UiTabBand::Options bandOptions(bool focused, bool hasTouch, freeink::ui::ActionId action = 0);

// The band as a UiTabBand, at the top of the screen's remaining content. Taps dispatch `action`
// with the tab's index.
void buildBand(UiAppHost::UiScreen& screen, const GfxRenderer& renderer, int active, bool focused, bool hasTouch,
               freeink::ui::ActionId action);

// Switch to the activity that owns `tab`. A no-op for the tab already showing.
void activate(int tab);

}  // namespace LibraryTabs
