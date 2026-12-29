#pragma once
#include <FreeInkUI.h>

// Bars along the bottom of a screen on themes with ThemeMetrics::pageFooterHeight.

// Up and down chevrons with "page/pages" between them. A chevron shows only
// when there is a page that way.
void drawPageFooter(freeink::ui::DrawTarget& target, freeink::ui::Rect rect, int page, int pages);

// One fact about the screen: its name on the left, its value on the right.
void drawInfoBar(freeink::ui::DrawTarget& target, freeink::ui::Rect rect, const char* label, const char* value);
