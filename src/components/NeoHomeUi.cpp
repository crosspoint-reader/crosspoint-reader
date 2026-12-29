#include "NeoHomeUi.h"

#include <BoardConfig.h>
#include <GfxRenderer.h>
#include <I18n.h>

#include <algorithm>
#include <cstdio>

#include "UITheme.h"
#include "UiAppHelpers.h"
#include "icons/homeIcons.h"
#include "util/BookProgress.h"

namespace fui = freeink::ui;
using neo_home::Menu;
using neo_home::Shelf;

namespace {
constexpr fui::ActionId SELECT = 1;
constexpr uint8_t RADIUS = 8;
constexpr int8_t NO_BOOK = -1;
constexpr int8_t SLOT_UNSET = -2;

const fui::Paint INK = fui::Paint::solid(fui::Color::Black);

fui::TextStyle textStyle(const fui::FontId font, const fui::TextAlign align = fui::TextAlign::Center) {
  fui::TextStyle style;
  style.font = font;
  style.align = align;
  return style;
}

void drawIcon(fui::DrawTarget& target, const freeink::Icon& icon, const int x, const int centerY) {
  target.bitmap(fui::makeRect(x, centerY - icon.h / 2, icon.w, icon.h), fui::bitmapFromIcon(icon),
                fui::BitmapMode::Center);
}
}  // namespace

NeoHomeUi::NeoHomeUi(GfxRenderer& renderer)
    : UiAppHost(renderer), renderer(renderer), coverCache(renderer, HomeCoverCache::Style::Plain) {}

void NeoHomeUi::begin(const neo_home::Spec& spec, const std::vector<RecentBook>& recent, const int opened) {
  books = &recent;
  openedCount = opened;
  layoutSpec = spec;
  // Every list and grid shares one empty screen: a single slot to add a book.
  if (recent.empty()) layoutSpec.shelf = Shelf::Hero;
  // Boards driven by touch need no cursor until a button is pressed.
  focusVisible = !BoardConfig::hasTouch();
  slotBooks.fill(SLOT_UNSET);
  for (int i = 0; i < neo_home::MAX_BOOKS; ++i) {
    // A book removed from the recent ones can still have progress.
    progress[i] = i < static_cast<int>(recent.size()) ? static_cast<int8_t>(loadBookProgress(recent[i].path)) : -1;
  }
  // Without PSRAM each repaint reads the covers from the card.
  if (!recent.empty() && UITheme::supportsCoverGrid()) coverCache.begin();
  resetUi();
  app.on(SELECT, &NeoHomeUi::onAction, this);
  app.setScreen(&NeoHomeUi::screenFn, this);
}

int NeoHomeUi::step(const neo_home::Band band, const int selection, const int direction) const {
  return neo_home::step(layoutSpec, band, selection, direction, bookCount(), hasCurrent());
}

int NeoHomeUi::selectedAction(const MappedInputManager& input) {
  pending = -1;
  const auto touch = routeTouch(input);
  return touch.snap.touchReleased ? pending : -1;
}

void NeoHomeUi::onAction(const fui::ActionEvent& event, void* user) {
  auto& self = *static_cast<NeoHomeUi*>(user);
  self.pending = event.value;
  self.app.clearTapFlash();
}

bool NeoHomeUi::update(const int selection, const int centreBook) {
  selected = selection;

  const auto& metrics = UITheme::getInstance().getMetrics();
  const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, true);
  const int statusBottom = metrics.topPadding + metrics.batteryBarHeight;
  neo_home::Bounds bounds;
  bounds.area = fui::makeRect(safe.x, safe.y + statusBottom, safe.width, safe.height - statusBottom);
  bounds.buttonHints = metrics.buttonHintsHeight > 0;
  geometry = neo_home::compute(layoutSpec, bounds, hasCurrent());

  bool changed = false;
  for (int slot = 0; slot < geometry.slots; ++slot) {
    const auto book = static_cast<int8_t>(neo_home::bookInSlot(layoutSpec, slot, centreBook, bookCount()));
    if (slotBooks[slot] == book) continue;
    slotBooks[slot] = book;
    changed = true;
  }
  if (changed) refreshCoverPaths();
  return changed;
}

int NeoHomeUi::thumbHeight(const int slot) const {
  // Seven percent over the slot, so the usual 5:8 cover still fills its 2:3
  // width; the rest is cropped at the top and bottom.
  return geometry.covers[slot].height * 107 / 100;
}

void NeoHomeUi::refreshCoverPaths() {
  coverCache.invalidate();
  for (int slot = 0; slot < geometry.slots; ++slot) {
    const int book = slotBooks[slot];
    coverPaths[slot] =
        book >= 0 ? UITheme::getCoverThumbPath((*books)[book].coverBmpPath, thumbHeight(slot)) : std::string();
  }
}

void NeoHomeUi::screenFn(UiScreen& screen, void* user) { static_cast<NeoHomeUi*>(user)->draw(screen); }

void NeoHomeUi::draw(UiScreen& screen) {
  drawStatusBar();
  if (books->empty()) {
    drawEmpty(screen);
  } else {
    drawCovers(screen);
    if (geometry.details.width > 0) drawDetails(screen.target(), (*books)[slotBooks[0]], progress[slotBooks[0]]);
  }
  drawMenu(screen);
}

void NeoHomeUi::drawStatusBar() const {
  const auto& metrics = UITheme::getInstance().getMetrics();
  GUI.drawHeader(renderer, Rect{0, metrics.topPadding, renderer.getScreenWidth(), metrics.batteryBarHeight}, nullptr);
}

void NeoHomeUi::drawCovers(UiScreen& screen) {
  auto& target = screen.target();
  coverCache.prepare();
  // The carousel's outer covers run off both sides of the screen.
  const auto clip = renderer.getClipRect();
  renderer.setClipRect(0, 0, renderer.getScreenWidth(), renderer.getScreenHeight());
  for (int slot = 0; slot < geometry.slots; ++slot) {
    const int book = slotBooks[slot];
    if (book == NO_BOOK) continue;
    const fui::Rect cover = geometry.covers[slot];
    coverCache.paint(cover, slot, coverPaths[slot]);
    const bool inTabBar = layoutSpec.shelf == Shelf::CurrentAndGrid && hasCurrent() && slot == 0;
    fui::Rect touch = cover;
    if (geometry.captions && !inTabBar) {
      drawCaption(target, cover, (*books)[book]);
      touch.height += neo_home::CAPTION_GAP + neo_home::CAPTION_TITLE_HEIGHT;
    }
    // Hero and carousel print the percentage below the cover instead.
    if (geometry.details.width == 0) drawBadge(target, cover, book);
    if (focusVisible && selected == book) drawFocus(target, cover);
    screen.frame().hit(touch, SELECT, static_cast<int16_t>(book), fui::InputTouch);
  }
  renderer.setClipRect(clip[0], clip[1], clip[2], clip[3]);
}

void NeoHomeUi::drawFocus(fui::DrawTarget& target, const fui::Rect rect) const {
  constexpr int GAP = 2;
  constexpr int WIDTH = 3;
  constexpr int OUTSET = GAP + WIDTH;
  target.stroke(fui::makeRect(rect.x - OUTSET, rect.y - OUTSET, rect.width + 2 * OUTSET, rect.height + 2 * OUTSET), INK,
                WIDTH, RADIUS + OUTSET);
}

void NeoHomeUi::drawBadge(fui::DrawTarget& target, const fui::Rect cover, const int book) const {
  char percent[8];
  const char* text = nullptr;
  if (progress[book] >= 0) {
    snprintf(percent, sizeof(percent), "%d%%", progress[book]);
    text = percent;
  } else if (book >= openedCount) {
    text = tr(STR_HOME_NEW_BOOK);
  }
  if (!text) return;
  constexpr int HEIGHT = 20;
  constexpr int PADDING = 5;
  auto style = textStyle(FONT_LIST_DETAIL);
  style.color = fui::Color::White;
  const int width = std::min<int>(target.measureText(style.font, text, style).width + 2 * PADDING, cover.width);
  const fui::Rect badge = fui::makeRect(cover.right() - width, cover.y, width, HEIGHT);
  target.fill(badge, INK, RADIUS, fui::CornerTopRight);
  target.text(badge, text, style);
}

void NeoHomeUi::drawCaption(fui::DrawTarget& target, const fui::Rect cover, const RecentBook& book) const {
  const int x = cover.x + (cover.width - geometry.captionWidth) / 2;
  int y = cover.bottom() + neo_home::CAPTION_GAP;
  target.text(fui::makeRect(x, y, geometry.captionWidth, neo_home::CAPTION_TITLE_HEIGHT), book.title.c_str(),
              textStyle(FONT_LIST_LABEL));
  if (!geometry.authors) return;
  y += neo_home::CAPTION_TITLE_HEIGHT;
  target.text(fui::makeRect(x, y, geometry.captionWidth, neo_home::CAPTION_AUTHOR_HEIGHT), book.author.c_str(),
              textStyle(FONT_LIST_DETAIL));
}

void NeoHomeUi::drawDetails(fui::DrawTarget& target, const RecentBook& book, const int bookProgress) const {
  const fui::Rect& details = geometry.details;
  const bool beside = geometry.detailsBeside;
  const auto align = beside ? fui::TextAlign::Left : fui::TextAlign::Center;
  // Under a cover the text may run wider than the cover; the bar may not.
  constexpr int SIDE = 24;
  const int left = beside ? details.x : SIDE;
  const int width = beside ? details.width : renderer.getScreenWidth() - 2 * SIDE;
  int y = details.y;
  target.text(fui::makeRect(left, y, width, neo_home::TITLE_HEIGHT), book.title.c_str(),
              textStyle(fui::GfxRendererTarget::FONT_TITLE, align));
  y += neo_home::TITLE_HEIGHT + 6;
  target.text(fui::makeRect(left, y, width, neo_home::AUTHOR_HEIGHT), book.author.c_str(),
              textStyle(FONT_LIST_DETAIL, align));
  y += neo_home::AUTHOR_HEIGHT + (beside ? 12 : 4);

  char percent[8];
  const char* text = "";
  if (bookProgress >= 0) {
    snprintf(percent, sizeof(percent), "%d%%", bookProgress);
    text = percent;
  } else if (openedCount <= slotBooks[0]) {
    text = tr(STR_HOME_NEW_BOOK);
  }
  target.text(fui::makeRect(left, y, width, neo_home::PERCENT_HEIGHT), text,
              textStyle(fui::GfxRendererTarget::FONT_TITLE, align));
  y += neo_home::PERCENT_HEIGHT + 10;
  if (bookProgress >= 0) {
    drawProgress(target, fui::makeRect(details.x, y, details.width, neo_home::BAR_HEIGHT), bookProgress);
  }
}

// Two dotted lines, solid between them up to a round thumb.
void NeoHomeUi::drawProgress(fui::DrawTarget& target, const fui::Rect rect, const int percent) const {
  constexpr int LINE_Y = 4;
  constexpr int LINE_HEIGHT = 3;
  const fui::Paint dots = fui::Paint::dither(fui::Color::DarkGray);
  target.fill(fui::makeRect(rect.x, rect.y + LINE_Y, rect.width, 1), dots);
  target.fill(fui::makeRect(rect.x, rect.y + LINE_Y + LINE_HEIGHT - 1, rect.width, 1), dots);
  const int filled = rect.width * std::clamp(percent, 0, 100) / 100;
  if (filled > 0) target.fill(fui::makeRect(rect.x, rect.y + LINE_Y, filled, LINE_HEIGHT), INK);
  const int thumb = rect.height;
  target.fill(fui::makeRect(rect.x + std::clamp(filled - thumb / 2, 0, rect.width - thumb), rect.y, thumb, thumb), INK,
              static_cast<uint8_t>(thumb / 2));
}

void NeoHomeUi::drawEmpty(UiScreen& screen) {
  auto& target = screen.target();
  const fui::Rect cover = geometry.covers[0];
  target.stroke(cover, INK, 2, RADIUS);
  drawIcon(target, icon_home_add_38, cover.x + (cover.width - icon_home_add_38.w) / 2, cover.y + cover.height / 2);
  // Adding a book means sending one to the reader.
  screen.frame().hit(cover, SELECT, neo_home::MENU_TRANSFER, fui::InputTouch);

  const fui::Rect& details = geometry.details;
  const bool beside = geometry.detailsBeside;
  const auto align = beside ? fui::TextAlign::Left : fui::TextAlign::Center;
  constexpr int SIDE = 24;
  constexpr int HINT_HEIGHT = 48;
  const int left = beside ? details.x : SIDE;
  const int width = beside ? details.width : renderer.getScreenWidth() - 2 * SIDE;
  const int y = beside ? cover.y + (cover.height - neo_home::TITLE_HEIGHT - 8 - HINT_HEIGHT) / 2 : details.y + 4;
  target.text(fui::makeRect(left, y, width, neo_home::TITLE_HEIGHT), tr(STR_NO_RECENT_BOOKS),
              textStyle(fui::GfxRendererTarget::FONT_TITLE, align));
  auto hint = textStyle(FONT_LIST_DETAIL, align);
  hint.maxLines = 2;
  target.text(fui::makeRect(left, y + neo_home::TITLE_HEIGHT + 8, width, HINT_HEIGHT), tr(STR_PROGRESS_SAVED_HINT),
              hint);
}

void NeoHomeUi::drawMenu(UiScreen& screen) {
  struct Item {
    StrId label;
    const freeink::Icon& small;
    const freeink::Icon& large;
  };
  // Indexed by neo_home::MenuItem.
  static constexpr Item ITEMS[neo_home::MENU_ITEMS] = {
      {StrId::STR_LIBRARY, icon_home_library_32, icon_home_library_38},
      {StrId::STR_HOME_TRANSFER, icon_home_transfer_32, icon_home_transfer_38},
      {StrId::STR_APPS, icon_home_apps_32, icon_home_apps_38},
      {StrId::STR_SETTINGS_TITLE, icon_home_settings_32, icon_home_settings_38},
  };
  constexpr int ICON_GAP = 18;
  auto& target = screen.target();
  if (layoutSpec.menu == Menu::Tabs) {
    fui::Rect rule = geometry.divider;
    // The line stops on each side of the current book's cover.
    if (layoutSpec.shelf == Shelf::CurrentAndGrid && hasCurrent()) {
      const fui::Rect& cover = geometry.covers[0];
      constexpr int GAP = 8;
      const int end = rule.right();
      rule.width = fui::clampI16(cover.x - GAP - rule.x);
      target.fill(rule, INK);
      rule = fui::makeRect(cover.right() + GAP, rule.y, end - cover.right() - GAP, rule.height);
    }
    target.fill(rule, INK);
  }
  // Some languages need the whole grid cell and a smaller font.
  bool compact = false;
  if (layoutSpec.menu == Menu::Grid) {
    const auto style = textStyle(fui::GfxRendererTarget::FONT_BODY);
    const int room = geometry.menu[0].width - 40 - ITEMS[0].large.w - ICON_GAP - 28;
    for (const Item& item : ITEMS) compact |= target.measureText(style.font, I18N.get(item.label), style).width > room;
  }
  for (int i = 0; i < neo_home::MENU_ITEMS; ++i) {
    const Item& item = ITEMS[i];
    const fui::Rect rect = geometry.menu[i];
    const char* label = I18N.get(item.label);
    fui::Rect focus = rect;
    if (layoutSpec.menu == Menu::Tabs) {
      constexpr int LABEL_HEIGHT = 20;
      constexpr int GAP = 6;
      focus = rect.inset(fui::Insets{6, 4, 6, 4});
      const int top = rect.y + (rect.height - item.small.h - GAP - LABEL_HEIGHT) / 2;
      drawIcon(target, item.small, rect.x + (rect.width - item.small.w) / 2, top + item.small.h / 2);
      // A long label may run past its tab, but not off the screen.
      constexpr int OVERHANG = 24;
      constexpr int EDGE = 8;
      const auto style = textStyle(FONT_LIST_DETAIL);
      const int textWidth = target.measureText(style.font, label, style).width;
      int x = rect.x;
      int width = rect.width;
      if (textWidth > width) {
        width = std::min(textWidth, rect.width + OVERHANG);
        x = std::clamp(rect.x + (rect.width - width) / 2, EDGE,
                       std::max(EDGE, renderer.getScreenWidth() - EDGE - width));
        focus = fui::makeRect(x - 4, focus.y, width + 8, focus.height);
      }
      target.text(fui::makeRect(x, top + item.small.h + GAP, width, LABEL_HEIGHT), label, style);
    } else {
      const bool grid = layoutSpec.menu == Menu::Grid;
      if (grid) focus = rect.inset(fui::Insets{8, 16, 8, 24});
      const freeink::Icon& icon = grid ? item.large : item.small;
      const auto style = textStyle(compact ? FONT_LIST_LABEL : fui::GfxRendererTarget::FONT_BODY, fui::TextAlign::Left);
      const int iconX = compact ? focus.x + 8 : rect.x + (grid ? 40 : 20);
      const int textX = iconX + icon.w + (compact ? ICON_GAP / 2 : ICON_GAP);
      const int textRight = focus.right() - 4;
      drawIcon(target, icon, iconX, rect.y + rect.height / 2);
      target.text(fui::makeRect(textX, rect.y, textRight - textX, rect.height), label, style);
    }
    const int value = bookCount() + i;
    if (focusVisible && selected == value) target.stroke(focus, INK, 2, RADIUS);
    screen.frame().hit(rect, SELECT, static_cast<int16_t>(value), fui::InputTouch);
  }
}
