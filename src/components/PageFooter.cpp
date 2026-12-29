#include "PageFooter.h"

#include <algorithm>
#include <cstdio>

#include "UiAppHelpers.h"
#include "icons/navIcons.h"

namespace fui = freeink::ui;

namespace {
constexpr int16_t SIDE_PADDING = 18;

fui::TextStyle barText(const fui::TextAlign align) {
  fui::TextStyle style;
  style.font = FONT_LIST_LABEL;
  style.align = align;
  return style;
}

// A one-pixel checkerboard dither is a dotted line.
void drawTopRule(fui::DrawTarget& target, const fui::Rect rect) {
  target.fill(fui::Rect{rect.x, rect.y, rect.width, 1}, fui::Paint::dither(fui::Color::DarkGray));
}

void drawChevron(fui::DrawTarget& target, const freeink::Icon& icon, const int x, const fui::Rect rect) {
  target.bitmap(fui::makeRect(x, rect.y + (rect.height - icon.h) / 2, icon.w, icon.h), fui::bitmapFromIcon(icon),
                fui::BitmapMode::Center);
}
}  // namespace

void drawPageFooter(fui::DrawTarget& target, const fui::Rect rect, const int page, const int pages) {
  drawTopRule(target, rect);
  if (page > 1) drawChevron(target, icon_chevron_up_32, rect.x + SIDE_PADDING, rect);
  if (page < pages) {
    drawChevron(target, icon_chevron_down_32, rect.right() - SIDE_PADDING - icon_chevron_down_32.w, rect);
  }
  char text[16];
  snprintf(text, sizeof(text), "%d/%d", page, pages);
  target.text(rect, text, barText(fui::TextAlign::Center));
}

void drawInfoBar(fui::DrawTarget& target, const fui::Rect rect, const char* label, const char* value) {
  drawTopRule(target, rect);
  fui::Rect content = rect.inset(fui::Insets{0, SIDE_PADDING, 0, SIDE_PADDING});
  const fui::TextStyle valueStyle = barText(fui::TextAlign::Right);
  target.text(content, value, valueStyle);
  constexpr int GAP = 12;
  content.width = fui::clampI16(content.width - target.measureText(valueStyle.font, value, valueStyle).width - GAP);
  target.text(content, label, barText(fui::TextAlign::Left));
}
