#include "CatPoseTheme.h"

#include <Bitmap.h>
#include <GfxRenderer.h>
#include <HalStorage.h>
#include <I18n.h>

#include <algorithm>
#include <string>
#include <vector>

#include "RecentBooksStore.h"
#include "components/UITheme.h"
#include "components/icons/blocks.h"
#include "components/icons/book.h"
#include "components/icons/clock.h"
#include "components/icons/cover.h"
#include "components/icons/folder.h"
#include "components/icons/library.h"
#include "components/icons/recent.h"
#include "components/icons/settings2.h"
#include "components/icons/sleepcat.h"
#include "components/icons/transfer.h"
#include "fontIds.h"

namespace {
constexpr int hPaddingInSelection = 6;
constexpr int cornerRadius = 6;
constexpr int kCarouselGap = 8;
constexpr int kVisibleCovers = 3;
constexpr float kCoverAspect = 3.0f / 4.0f;  // wider than 2:3 so titles get more room
constexpr int kMenuIconSize = 32;
constexpr int kMenuCols = 2;
constexpr int kFocusScaleNum = 5;
constexpr int kFocusScaleDen = 4;  // selected = base * 5/4
constexpr int kSleepCatSize = 96;
constexpr int kWelcomeTitleGap = 8;

const uint8_t* catPoseIcon(const UIIcon icon) {
  switch (icon) {
    case UIIcon::Folder:
      return FolderIcon;
    case UIIcon::Book:
      return BookIcon;
    case UIIcon::Transfer:
      return TransferIcon;
    case UIIcon::Settings:
      return Settings2Icon;
    case UIIcon::Library:
      return LibraryIcon;
    case UIIcon::Recent:
      return RecentIcon;
    case UIIcon::Plugins:
    case UIIcon::Blocks:
      return BlocksIcon;
    default:
      return nullptr;
  }
}

struct CarouselGeometry {
  int baseW;
  int baseH;
  int focusW;
  int focusH;
};

CarouselGeometry carouselGeometry(const int innerWidth) {
  CarouselGeometry g{};
  const int slotW = std::max(1, (innerWidth - (kVisibleCovers - 1) * kCarouselGap) / kVisibleCovers);
  g.baseW = slotW;
  g.baseH = std::max(1, static_cast<int>(static_cast<float>(slotW) / kCoverAspect + 0.5f));
  g.focusH = (g.baseH * kFocusScaleNum) / kFocusScaleDen;
  g.focusW = std::min(innerWidth, slotW + slotW / 4);
  if (g.focusH > CatPoseMetrics::kFocusCoverH) {
    g.focusH = CatPoseMetrics::kFocusCoverH;
    g.baseH = (g.focusH * kFocusScaleDen) / kFocusScaleNum;
  }
  return g;
}

void drawCoverCell(GfxRenderer& renderer, const RecentBook& book, const int tileX, const int tileY, const int tileW,
                   const int tileH, const int thumbHeight) {
  const int innerX = tileX + hPaddingInSelection;
  const int innerY = tileY + hPaddingInSelection;
  const int innerW = tileW - 2 * hPaddingInSelection;
  const int innerH = tileH - 2 * hPaddingInSelection;

  // White fill so letterboxing / empty covers are not black.
  renderer.fillRect(innerX, innerY, innerW, innerH, false);

  bool hasCover = false;
  if (!book.coverBmpPath.empty()) {
    const std::string coverBmpPath = UITheme::getCoverThumbPath(book.coverBmpPath, thumbHeight);
    HalFile file;
    if (Storage.openFileForRead("HOME", coverBmpPath, file)) {
      Bitmap bitmap(file);
      if (bitmap.parseHeaders() == BmpReaderError::Ok) {
        // Fit inside the cell and center it (white letterbox, no crop).
        const int bmpW = bitmap.getWidth();
        const int bmpH = bitmap.getHeight();
        const float scale = std::min(static_cast<float>(innerW) / static_cast<float>(bmpW),
                                     static_cast<float>(innerH) / static_cast<float>(bmpH));
        const int drawW = std::max(1, static_cast<int>(static_cast<float>(bmpW) * scale + 0.5f));
        const int drawH = std::max(1, static_cast<int>(static_cast<float>(bmpH) * scale + 0.5f));
        renderer.drawBitmap(bitmap, innerX + (innerW - drawW) / 2, innerY + (innerH - drawH) / 2, drawW, drawH);
        hasCover = true;
      }
      file.close();
    }
  }

  if (!hasCover) {
    constexpr int kIcon = 32;
    renderer.drawIcon(CoverIcon, innerX + (innerW - kIcon) / 2, innerY + (innerH - kIcon) / 2, kIcon);
  }
}

void drawCoverMeta(const GfxRenderer& renderer, const RecentBook& book, const int x, const int y, const int maxW,
                   const bool selected) {
  const auto titleStyle = selected ? EpdFontFamily::BOLD : EpdFontFamily::REGULAR;
  const auto title = renderer.truncatedText(SMALL_FONT_ID, book.title.c_str(), maxW, titleStyle);
  renderer.drawText(SMALL_FONT_ID, x, y, title.c_str(), true, titleStyle);

  if (!book.author.empty()) {
    const auto author = renderer.truncatedText(SMALL_FONT_ID, book.author.c_str(), maxW);
    renderer.drawText(SMALL_FONT_ID, x, y + renderer.getLineHeight(SMALL_FONT_ID), author.c_str(), true);
  }
}
}  // namespace

void CatPoseTheme::drawHomeHeader(const GfxRenderer& renderer, const Rect rect, const char* title) const {
  // Status line (battery / clock) as on every Lyra screen, then the cat and the welcome below it.
  const int statusH = CatPoseMetrics::values.batteryBarHeight + CatPoseMetrics::values.topPadding;
  LyraTheme::drawHeader(renderer, Rect{rect.x, rect.y, rect.width, statusH}, nullptr, nullptr, false);

  const int pad = CatPoseMetrics::values.contentSidePadding;
  const int catX = rect.x + pad;
  const int catY = rect.y + statusH;
  renderer.drawIcon(SleepCatIcon, catX, catY, kSleepCatSize);

  const int titleFont = NOTOSANS_18_FONT_ID;
  const int titleX = catX + kSleepCatSize + kWelcomeTitleGap;
  const int titleY = catY + (kSleepCatSize - renderer.getTextHeight(titleFont)) / 2;
  const char* text = (title && *title) ? title : tr(STR_WELCOME_BACK);
  const auto fitted = renderer.truncatedText(titleFont, text, rect.x + rect.width - pad - titleX, EpdFontFamily::BOLD);
  renderer.drawText(titleFont, titleX, titleY, fitted.c_str(), true, EpdFontFamily::BOLD);
}

int CatPoseTheme::homeCoverThumbHeight(const GfxRenderer& renderer) const {
  // Thumbs are generated at the focused height so the selected cover stays sharp.
  const Rect content = UITheme::getInstance().getContentArea(renderer);
  return carouselGeometry(content.width - 2 * CatPoseMetrics::values.contentSidePadding).focusH;
}

void CatPoseTheme::drawRecentBookCover(GfxRenderer& renderer, const Rect rect,
                                       const std::vector<RecentBook>& recentBooks, const int selectorIndex,
                                       bool& coverRendered, bool& coverBufferStored, bool& bufferRestored,
                                       std::function<bool()> storeCoverBuffer) const {
  const int pad = CatPoseMetrics::values.contentSidePadding;
  const int innerLeft = rect.x + pad;
  const int innerWidth = rect.width - 2 * pad;
  const int n = std::min(static_cast<int>(recentBooks.size()), CatPoseMetrics::values.homeRecentBooksCount);
  const int sectionHeaderH = CatPoseMetrics::kSectionHeaderH;

  // Section header: clock icon + "Recent Books".
  const int headerY = rect.y + CatPoseMetrics::kSectionTopPad;
  constexpr int kRecentIconSize = 32;
  renderer.drawIcon(ClockIcon, innerLeft, headerY + (sectionHeaderH - kRecentIconSize) / 2, kRecentIconSize);
  const int headerTextY = headerY + (sectionHeaderH - renderer.getLineHeight(UI_12_FONT_ID)) / 2;
  renderer.drawText(UI_12_FONT_ID, innerLeft + kRecentIconSize + 4, headerTextY, tr(STR_MENU_RECENT_BOOKS), true);

  const int tileYBase = headerY + sectionHeaderH;
  if (n == 0) {
    renderer.drawText(UI_12_FONT_ID, innerLeft, tileYBase + 20, tr(STR_NO_OPEN_BOOK), true);
    coverRendered = false;
    coverBufferStored = false;
    return;
  }

  const auto g = carouselGeometry(innerWidth);

  // The carousel keeps its last focus while the selection is in the menu below.
  int layoutFocus = lastLayoutFocus >= 0 ? std::min(lastLayoutFocus, n - 1) : 0;
  if (selectorIndex >= 0 && selectorIndex < n) layoutFocus = selectorIndex;

  std::vector<int> widths(n), heights(n), leftEdge(n);
  int stripW = 0;
  for (int i = 0; i < n; i++) {
    const bool isFocus = i == layoutFocus;
    widths[i] = isFocus ? g.focusW : g.baseW;
    heights[i] = isFocus ? g.focusH : g.baseH;
    leftEdge[i] = stripW;
    stripW += widths[i] + (i + 1 < n ? kCarouselGap : 0);
  }
  const int focusCenter = leftEdge[layoutFocus] + widths[layoutFocus] / 2;
  const int scroll = std::clamp(focusCenter - innerWidth / 2, 0, std::max(0, stripW - innerWidth));

  const auto visible = [&](const int lx, const int w) { return lx + w > innerLeft && lx < innerLeft + innerWidth; };

  // Decode the BMPs only when the cache is missing or was drawn for another focus; selection and meta are
  // overlaid on every frame.
  const bool focusChanged = layoutFocus != lastLayoutFocus;
  if (!coverRendered || !bufferRestored || focusChanged) {
    renderer.fillRect(rect.x, tileYBase, rect.width, g.focusH + 4, false);
    for (int i = 0; i < n; i++) {
      const int lx = innerLeft + leftEdge[i] - scroll;
      if (!visible(lx, widths[i])) continue;
      drawCoverCell(renderer, recentBooks[i], lx, tileYBase + g.focusH - heights[i], widths[i], heights[i], g.focusH);
    }
    lastLayoutFocus = layoutFocus;
    coverBufferStored = storeCoverBuffer && storeCoverBuffer();
    coverRendered = coverBufferStored;
  }

  for (int i = 0; i < n; i++) {
    const int w = widths[i];
    const int h = heights[i];
    const int lx = innerLeft + leftEdge[i] - scroll;
    const int ly = tileYBase + g.focusH - h;
    if (!visible(lx, w)) continue;

    const bool selected = selectorIndex == i;
    if (selected) {
      // Paint only the padding ring so the cached cover pixels stay intact.
      const int p = hPaddingInSelection;
      const int midH = h - 2 * p;
      renderer.fillRectDither(lx, ly, w, p, Color::LightGray);
      renderer.fillRectDither(lx, ly + h - p, w, p + 4, Color::LightGray);
      if (midH > 0) {
        renderer.fillRectDither(lx, ly + p, p, midH, Color::LightGray);
        renderer.fillRectDither(lx + w - p, ly + p, p, midH, Color::LightGray);
      }
    }
    drawCoverMeta(renderer, recentBooks[i], lx + 2, tileYBase + g.focusH + 4, std::max(1, w - 2), selected);
  }
}

void CatPoseTheme::drawButtonMenu(GfxRenderer& renderer, const Rect rect, const int buttonCount,
                                  const int selectedIndex, const std::function<std::string(int index)>& buttonLabel,
                                  const std::function<UIIcon(int index)>& rowIcon) const {
  const int pad = CatPoseMetrics::values.contentSidePadding;
  const int gap = CatPoseMetrics::values.menuSpacing;
  const int rows = (buttonCount + kMenuCols - 1) / kMenuCols;
  const int available = std::max(1, rect.height - 8);
  const int maxRowH = rows > 0 ? (available - (rows - 1) * gap) / rows : CatPoseMetrics::values.menuRowHeight;
  const int rowH = std::min(CatPoseMetrics::values.menuRowHeight, std::max(56, maxRowH));
  const int innerW = rect.width - 2 * pad;
  const int tileW = (innerW - gap) / kMenuCols;

  renderer.drawLine(rect.x + pad, rect.y, rect.x + rect.width - pad - 1, rect.y, 1, true);

  for (int i = 0; i < buttonCount; ++i) {
    const int tileX = rect.x + pad + (i % kMenuCols) * (tileW + gap);
    const int tileY = rect.y + 8 + (i / kMenuCols) * (rowH + gap);

    if (selectedIndex == i) {
      renderer.fillRoundedRect(tileX, tileY, tileW, rowH, cornerRadius, Color::LightGray);
    }
    renderer.drawRoundedRect(tileX, tileY, tileW, rowH, 1, cornerRadius, true);

    int textX = tileX + 12;
    if (rowIcon) {
      if (const uint8_t* bmp = catPoseIcon(rowIcon(i))) {
        renderer.drawIcon(bmp, textX, tileY + (rowH - kMenuIconSize) / 2, kMenuIconSize);
        textX += kMenuIconSize + 10;
      }
    }

    const char* chevron = ">";
    const int chevW = renderer.getTextWidth(UI_12_FONT_ID, chevron);
    const int lineH = renderer.getLineHeight(UI_12_FONT_ID);
    const int labelMaxW = tileX + tileW - chevW - 20 - textX;
    const auto label = renderer.truncatedText(UI_12_FONT_ID, buttonLabel(i).c_str(), labelMaxW, EpdFontFamily::BOLD);
    renderer.drawText(UI_12_FONT_ID, textX, tileY + (rowH - lineH) / 2, label.c_str(), true, EpdFontFamily::BOLD);
    renderer.drawText(UI_12_FONT_ID, tileX + tileW - chevW - 12, tileY + (rowH - lineH) / 2, chevron, true);
  }
}
