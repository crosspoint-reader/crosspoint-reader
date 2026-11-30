#include "BaseTheme.h"

#include <BoardConfig.h>
#include <FontCacheManager.h>
#include <FreeInkUIGfxRenderer.h>
#include <FreeInkUIIcon.h>
#include <GfxRenderer.h>
#include <HalClock.h>
#include <HalGPIO.h>
#include <HalPowerManager.h>
#include <HalStorage.h>
#include <Logging.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>

#include "I18n.h"
#include "RecentBooksStore.h"
#include "clippings/SelectionGeometry.h"
#include "components/HeaderBackTapTarget.h"
#include "components/UIScale.h"
#include "components/UITheme.h"
#include "components/UIThemeTokens.h"
#include "components/UiAppHelpers.h"
#include "components/icons/bookmark.h"
#include "components/icons/clipActionIcons.h"
#include "components/icons/cover.h"
#include "components/icons/headerIcons.h"
#include "components/icons/libraryMenuIcons.h"
#include "components/icons/libraryMenuTablerIcons.h"
#include "components/icons/listIcons.h"
#include "components/icons/search32.h"
#include "fontIds.h"

void BaseTheme::setCheckboxRow(freeink::ui::ListItem& item, const bool checked) {
  item.value = nullptr;
  item.toggle = true;
  item.toggleChecked = checked;
}

// Internal constants
namespace {
constexpr int bookmarkStatusIconWidth = 16;
constexpr int bookmarkStatusIconHeight = 14;
constexpr int bookmarkStatusIconGap = 4;
constexpr int bookmarkStatusIconTopCrop = 2;

void drawBookmarkStatusIcon(const GfxRenderer& renderer, const int x, const int y) {
  constexpr int bytesPerRow = bookmarkStatusIconWidth / 8;
  for (int row = 0; row < bookmarkStatusIconHeight; ++row) {
    for (int col = 0; col < bookmarkStatusIconWidth; ++col) {
      const uint8_t byte = BookmarkStatusIcon[(row + bookmarkStatusIconTopCrop) * bytesPerRow + col / 8];
      const uint8_t mask = 1U << (7 - (col % 8));
      renderer.drawPixel(x + col, y + row, (byte & mask) != 0);
    }
  }
}

}  // namespace

void BaseTheme::drawBatteryOutline(const GfxRenderer& renderer, int x, int y, int battWidth, int rectHeight) {
  // Top line
  renderer.drawLine(x + 1, y, x + battWidth - 3, y);
  // Bottom line
  renderer.drawLine(x + 1, y + rectHeight - 1, x + battWidth - 3, y + rectHeight - 1);
  // Left line
  renderer.drawLine(x, y + 1, x, y + rectHeight - 2);
  // Battery end
  renderer.drawLine(x + battWidth - 2, y + 1, x + battWidth - 2, y + rectHeight - 2);
  renderer.drawPixel(x + battWidth - 1, y + 3);
  renderer.drawPixel(x + battWidth - 1, y + rectHeight - 4);
  renderer.drawLine(x + battWidth - 0, y + 4, x + battWidth - 0, y + rectHeight - 5);
}

void BaseTheme::drawBatteryLightningBolt(const GfxRenderer& renderer, int boltX, int boltY) {
  // Draw lightning bolt (white/inverted on black fill for visibility)
  renderer.drawLine(boltX + 4, boltY + 0, boltX + 5, boltY + 0, false);
  renderer.drawLine(boltX + 3, boltY + 1, boltX + 4, boltY + 1, false);
  renderer.drawLine(boltX + 2, boltY + 2, boltX + 5, boltY + 2, false);
  renderer.drawLine(boltX + 3, boltY + 3, boltX + 4, boltY + 3, false);
  renderer.drawLine(boltX + 2, boltY + 4, boltX + 3, boltY + 4, false);
  renderer.drawLine(boltX + 1, boltY + 5, boltX + 4, boltY + 5, false);
  renderer.drawLine(boltX + 2, boltY + 6, boltX + 3, boltY + 6, false);
  renderer.drawLine(boltX + 1, boltY + 7, boltX + 2, boltY + 7, false);
}

void BaseTheme::fillBatteryIcon(const GfxRenderer& renderer, Rect rect, uint16_t percentage) const {
  const bool charging = gpio.isUsbConnected();

  const int maxFillWidth = rect.width - 5;
  const int fillHeight = rect.height - 4;
  if (maxFillWidth <= 0 || fillHeight <= 0) {
    return;
  }
  // +1 to round up so we always fill at least one pixel
  int filledWidth = percentage * maxFillWidth / 100 + 1;
  if (filledWidth > maxFillWidth) {
    filledWidth = maxFillWidth;
  }

  // When charging, ensure minimum fill so lightning bolt is fully visible
  constexpr int minFillForBolt = 8;
  if (charging && filledWidth < minFillForBolt) {
    filledWidth = std::min(minFillForBolt, maxFillWidth);
  }

  renderer.fillRect(rect.x + 2, rect.y + 2, filledWidth, fillHeight);

  if (charging) {
    drawBatteryLightningBolt(renderer, rect.x + 4, rect.y + 2);
  }
}

void BaseTheme::drawBatteryLeft(const GfxRenderer& renderer, Rect rect, const bool showPercentage) const {
  // Left aligned: icon on left, percentage on right (reader mode)
  const uint16_t percentage = powerManager.getBatteryPercentage();
  // Center the icon on the digits' ink, which sits a font-dependent distance
  // below the text line's top (the font scales with uiScale).
  int y = rect.y + 6;
  const auto fontIt = renderer.getFontMap().find(SMALL_FONT_ID);
  if (fontIt != renderer.getFontMap().end()) {
    if (const auto glyph = fontIt->second.getGlyph('0', EpdFontFamily::REGULAR)) {
      const int inkTop = renderer.getFontAscenderSize(SMALL_FONT_ID) - static_cast<int>(glyph->top);
      y = rect.y + inkTop + (static_cast<int>(glyph->height) - rect.height) / 2;
    }
  }

  if (showPercentage) {
    const auto percentageText = std::to_string(percentage) + "%";
    renderer.drawText(SMALL_FONT_ID, rect.x + batteryPercentSpacing + rect.width, rect.y, percentageText.c_str());
  }

  const Rect iconRect{rect.x, y, rect.width, rect.height};
  drawBatteryOutline(renderer, rect.x, y, rect.width, rect.height);
  fillBatteryIcon(renderer, iconRect, percentage);
}

void BaseTheme::drawCoverPlaceholder(const GfxRenderer& renderer, Rect rect) {
  if (rect.width <= 0 || rect.height <= 0) return;
  const int topHeight = rect.height / 3;
  renderer.fillRect(rect.x, rect.y, rect.width, rect.height, false);
  renderer.fillRect(rect.x, rect.y + topHeight, rect.width, rect.height - topHeight, true);
  renderer.drawRect(rect.x, rect.y, rect.width, rect.height, true);
  constexpr int ICON_SIZE = 32;
  if (rect.width >= ICON_SIZE + 4 && topHeight >= ICON_SIZE + 4) {
    const int insetX = std::min(24, (rect.width - ICON_SIZE) / 2);
    const int insetY = std::min(24, (topHeight - ICON_SIZE) / 2);
    renderer.drawIcon(CoverIcon, rect.x + insetX, rect.y + insetY, ICON_SIZE);
  }
}

bool BaseTheme::drawCoverThumbFill(const GfxRenderer& renderer, const Bitmap& bitmap, Rect slot, const int xOffset) {
  if (slot.width <= 0 || slot.height <= 0) return false;
  // xOffset nudges the centered art sideways; the clip stays on the slot.
  const int x = slot.x + (slot.width - bitmap.getWidth()) / 2 + xOffset;
  const int y = slot.y + (slot.height - bitmap.getHeight()) / 2;
  const auto clip = renderer.getClipRect();
  const int left = std::max(slot.x, clip[0]);
  const int top = std::max(slot.y, clip[1]);
  renderer.setClipRect(left, top, std::max(0, std::min(slot.x + slot.width, clip[0] + clip[2]) - left),
                       std::max(0, std::min(slot.y + slot.height, clip[1] + clip[3]) - top));
  const bool drawn = renderer.drawBitmap(bitmap, x, y, bitmap.getWidth(), bitmap.getHeight());
  renderer.setClipRect(clip[0], clip[1], clip[2], clip[3]);
  return drawn;
}

void BaseTheme::drawProgressBar(const GfxRenderer& renderer, Rect rect, const size_t current, const size_t total) {
  if (total == 0) {
    return;
  }

  // Use 64-bit arithmetic to avoid overflow for large files
  const int percent = static_cast<int>((static_cast<uint64_t>(current) * 100) / total);

  LOG_DBG("UI", "Drawing progress bar: current=%u, total=%u, percent=%d", current, total, percent);
  // Draw outline
  renderer.drawRect(rect.x, rect.y, rect.width, rect.height);

  // Draw filled portion
  const int fillWidth = (rect.width - 4) * percent / 100;
  if (fillWidth > 0) {
    renderer.fillRect(rect.x + 2, rect.y + 2, fillWidth, rect.height - 4);
  }

  // Draw percentage text centered below bar
  const std::string percentText = std::to_string(percent) + "%";
  renderer.drawCenteredText(UI_10_FONT_ID, rect.y + rect.height + 15, percentText.c_str());
}

// Centre hint labels by text height, wrapping to at most two lines.
void BaseTheme::drawHintLabel(const GfxRenderer& renderer, const int fontId, const char* label, const int x,
                              const int boxWidth, const int boxTop, const int boxHeight) {
  constexpr int textPadding = 4;  // keeps a wrapped label off the button's border
  const int maxTextWidth = boxWidth - (textPadding * 2);

  const int textHeight = renderer.getTextHeight(fontId);
  const int textWidth = renderer.getTextWidth(fontId, label);
  if (textWidth <= maxTextWidth) {
    const int textY = boxTop + std::max(1, (boxHeight - textHeight) / 2);
    renderer.drawText(fontId, x + (boxWidth - 1 - textWidth) / 2, textY, label);
    return;
  }

  // Spaced by the glyph height, not getLineHeight() — that returns the font's
  // full advanceY (leading included), which stacks two lines taller than the
  // button and clips the second one.
  constexpr int lineGap = 2;
  const int step = textHeight + lineGap;
  const auto lines = renderer.wrappedText(fontId, label, maxTextWidth, 2);
  const int block = static_cast<int>(lines.size()) * step - lineGap;
  int lineY = boxTop + std::max(1, (boxHeight - block) / 2);
  for (const auto& line : lines) {
    const int lineWidth = renderer.getTextWidth(fontId, line.c_str());
    renderer.drawText(fontId, x + (boxWidth - 1 - lineWidth) / 2, lineY, line.c_str());
    lineY += step;
  }
}

void BaseTheme::drawButtonHints(GfxRenderer& renderer, const char* btn1, const char* btn2, const char* btn3,
                                const char* btn4) const {
  if (gpio.hasTouch()) {
    return;
  }

  const GfxRenderer::Orientation orig_orientation = renderer.getOrientation();
  renderer.setOrientation(GfxRenderer::Orientation::Portrait);

  const int pageHeight = renderer.getScreenHeight();
  constexpr int buttonWidth = 106;
  constexpr int buttonHeight = BaseMetrics::values.buttonHintsHeight;
  constexpr int buttonY = BaseMetrics::values.buttonHintsHeight;  // Distance from bottom
  // Keyed to the portrait panel width: the 528-wide X3 gets more spacing than
  // the 480-wide boards (X4, X4 Pro, and the other 800x480 panels).
  constexpr int narrowButtonPositions[] = {25, 130, 245, 350};
  constexpr int wideButtonPositions[] = {38, 154, 268, 384};
  const int* buttonPositions = renderer.getScreenWidth() >= 528 ? wideButtonPositions : narrowButtonPositions;
  const char* labels[] = {btn1, btn2, btn3, btn4};
  const bool grayscale = renderer.getRenderMode() != GfxRenderer::BW && !renderer.grayPlanesAreAbsolute();

  for (int i = 0; i < 4; i++) {
    // Only draw if the label is non-empty
    if (labels[i] != nullptr && labels[i][0] != '\0') {
      const int x = buttonPositions[i];
      // Zero gray-plane bits leave the monochrome hint from the base pass intact.
      renderer.fillRect(x, pageHeight - buttonY, buttonWidth, buttonHeight, grayscale);
      if (grayscale) continue;
      renderer.drawRect(x, pageHeight - buttonY, buttonWidth, buttonHeight);
      drawHintLabel(renderer, UI_10_FONT_ID, labels[i], x, buttonWidth, pageHeight - buttonY, buttonHeight);
    }
  }

  renderer.setOrientation(orig_orientation);
}

void BaseTheme::drawSideButtonHints(const GfxRenderer& renderer, const char* topBtn, const char* bottomBtn) const {
  if (gpio.hasTouch()) {
    return;
  }

  const int screenWidth = renderer.getScreenWidth();
  constexpr int buttonWidth = BaseMetrics::values.sideButtonHintsWidth;  // Width on screen (height when rotated)
  constexpr int buttonHeight = 80;                                       // Height on screen (width when rotated)
  constexpr int buttonMargin = 4;

  if (gpio.hasEdgeSideButtons()) {
    // Edge-button layout (X3, X4 Pro): Up on left side, Down on right side, positioned higher
    constexpr int x3ButtonY = 155;

    if (topBtn != nullptr && topBtn[0] != '\0') {
      const int leftX = buttonMargin;
      renderer.drawRect(leftX, x3ButtonY, buttonWidth, buttonHeight);
      const int textWidth = renderer.getTextWidth(SMALL_FONT_ID, topBtn);
      const int textHeight = renderer.getTextHeight(SMALL_FONT_ID);
      const int textX = leftX + (buttonWidth - textHeight) / 2;
      const int textY = x3ButtonY + (buttonHeight + textWidth) / 2;
      renderer.drawTextRotated90CW(SMALL_FONT_ID, textX, textY, topBtn);
    }

    if (bottomBtn != nullptr && bottomBtn[0] != '\0') {
      const int rightX = screenWidth - buttonMargin - buttonWidth;
      renderer.drawRect(rightX, x3ButtonY, buttonWidth, buttonHeight);
      const int textWidth = renderer.getTextWidth(SMALL_FONT_ID, bottomBtn);
      const int textHeight = renderer.getTextHeight(SMALL_FONT_ID);
      const int textX = rightX + (buttonWidth - textHeight) / 2;
      const int textY = x3ButtonY + (buttonHeight + textWidth) / 2;
      renderer.drawTextRotated90CW(SMALL_FONT_ID, textX, textY, bottomBtn);
    }
  } else {
    // X4 layout: Both buttons stacked on right side
    constexpr int topButtonY = 345;
    const char* labels[] = {topBtn, bottomBtn};
    const int x = screenWidth - buttonMargin - buttonWidth;

    if (topBtn != nullptr && topBtn[0] != '\0') {
      renderer.drawLine(x, topButtonY, x + buttonWidth - 1, topButtonY);
      renderer.drawLine(x, topButtonY, x, topButtonY + buttonHeight - 1);
      renderer.drawLine(x + buttonWidth - 1, topButtonY, x + buttonWidth - 1, topButtonY + buttonHeight - 1);
    }

    if ((topBtn != nullptr && topBtn[0] != '\0') || (bottomBtn != nullptr && bottomBtn[0] != '\0')) {
      renderer.drawLine(x, topButtonY + buttonHeight, x + buttonWidth - 1, topButtonY + buttonHeight);
    }

    if (bottomBtn != nullptr && bottomBtn[0] != '\0') {
      renderer.drawLine(x, topButtonY + buttonHeight, x, topButtonY + 2 * buttonHeight - 1);
      renderer.drawLine(x + buttonWidth - 1, topButtonY + buttonHeight, x + buttonWidth - 1,
                        topButtonY + 2 * buttonHeight - 1);
      renderer.drawLine(x, topButtonY + 2 * buttonHeight - 1, x + buttonWidth - 1, topButtonY + 2 * buttonHeight - 1);
    }

    for (int i = 0; i < 2; i++) {
      if (labels[i] != nullptr && labels[i][0] != '\0') {
        const int y = topButtonY + i * buttonHeight;
        const int textWidth = renderer.getTextWidth(SMALL_FONT_ID, labels[i]);
        const int textHeight = renderer.getTextHeight(SMALL_FONT_ID);
        const int textX = x + (buttonWidth - textHeight) / 2;
        const int textY = y + (buttonHeight + textWidth) / 2;
        renderer.drawTextRotated90CW(SMALL_FONT_ID, textX, textY, labels[i]);
      }
    }
  }
}

int BaseTheme::getListRowStep(bool hasSubtitle) const {
  int rowHeight = (hasSubtitle) ? BaseMetrics::values.listWithSubtitleRowHeight : BaseMetrics::values.listRowHeight;
  return rowHeight;
}

int BaseTheme::getListPageItems(int contentHeight, bool hasSubtitle) const {
  const int rowStep = getListRowStep(hasSubtitle);
  if (rowStep <= 0) return 1;
  return std::max(1, contentHeight / rowStep);
}

bool BaseTheme::prewarmRows(const GfxRenderer& renderer, const int fontId, const uint8_t styleMask, const int first,
                            const int end, const std::function<std::string(int index)>& label) {
  if (!renderer.getFontCacheManager()) return false;
  std::string buf;
  buf.reserve(512);
  for (int i = first; i < end; i++) {
    buf += label(i);
    buf += ' ';
  }
  // Pure-ASCII text renders fine from the hot group -- don't spend a group decompression on it
  // (and don't make the caller clear a hot group that ASCII screens keep reusing).
  const bool hasNonAscii =
      std::any_of(buf.begin(), buf.end(), [](const char c) { return static_cast<unsigned char>(c) >= 0x80; });
  if (!hasNonAscii) return false;
  // Through the renderer, so the prewarm lands on the font the rows will actually be DRAWN
  // with: a CJK row string is routed to the SD font registered for this size, and warming the
  // requested id instead leaves every kanji to the per-glyph on-demand loader at render time.
  // This helper backs the row prewarm of every theme, so the resolution has to happen here.
  renderer.prewarmText(fontId, buf.c_str(), styleMask);
  return true;
}

void BaseTheme::releaseRowPrewarm(const GfxRenderer& renderer) {
  if (auto* fcm = renderer.getFontCacheManager()) {
    fcm->clearCache();
  }
}

void BaseTheme::drawList(const GfxRenderer& renderer, Rect rect, int itemCount, int selectedIndex,
                         const std::function<std::string(int index)>& rowTitle,
                         const std::function<std::string(int index)>& rowSubtitle,
                         const std::function<UIIcon(int index)>& rowIcon,
                         const std::function<std::string(int index)>& rowValue, bool highlightValue,
                         const std::function<bool(int index)>& rowDimmed, const bool showScrollbar) const {
  int rowHeight =
      (rowSubtitle != nullptr) ? BaseMetrics::values.listWithSubtitleRowHeight : BaseMetrics::values.listRowHeight;
  int pageItems = rowHeight > 0 ? std::max(1, rect.height / rowHeight) : 1;

  const int totalPages = (itemCount + pageItems - 1) / pageItems;
  if (showScrollbar && totalPages > 1) {
    constexpr int indicatorWidth = 20;
    constexpr int arrowSize = 6;
    constexpr int margin = 15;  // Offset from right edge

    const int centerX = rect.x + rect.width - indicatorWidth / 2 - margin;
    const int indicatorTop = rect.y;  // Offset to avoid overlapping side button hints
    const int indicatorBottom = rect.y + rect.height - arrowSize;

    // Draw up arrow at top (^) - narrow point at top, wide base at bottom
    for (int i = 0; i < arrowSize; ++i) {
      const int lineWidth = 1 + i * 2;
      const int startX = centerX - i;
      renderer.drawLine(startX, indicatorTop + i, startX + lineWidth - 1, indicatorTop + i);
    }

    // Draw down arrow at bottom (v) - wide base at top, narrow point at bottom
    for (int i = 0; i < arrowSize; ++i) {
      const int lineWidth = 1 + (arrowSize - 1 - i) * 2;
      const int startX = centerX - (arrowSize - 1 - i);
      renderer.drawLine(startX, indicatorBottom - arrowSize + 1 + i, startX + lineWidth - 1,
                        indicatorBottom - arrowSize + 1 + i);
    }
  }

  // Draw selection
  int contentWidth = rect.width - 5;
  if (selectedIndex >= 0) {
    renderer.fillRect(rect.x, rect.y + selectedIndex % pageItems * rowHeight - 2, rect.width, rowHeight);
  }
  constexpr int minValueGap = 10;

  // Draw all items
  const auto pageStartIndex = selectedIndex / pageItems * pageItems;
  const int pageEndIndex = std::min(itemCount, pageStartIndex + pageItems);
  bool prewarmed =
      prewarmRows(renderer, UI_10_FONT_ID, 1 << EpdFontFamily::REGULAR, pageStartIndex, pageEndIndex, [&](int i) {
        std::string s = rowTitle(i);
        if (rowValue != nullptr) s += rowValue(i);
        return s;
      });
  if (rowSubtitle != nullptr) {
    prewarmed |=
        prewarmRows(renderer, SMALL_FONT_ID, 1 << EpdFontFamily::REGULAR, pageStartIndex, pageEndIndex, rowSubtitle);
  }
  for (int i = pageStartIndex; i < itemCount && i < pageStartIndex + pageItems; i++) {
    const int itemY = rect.y + (i % pageItems) * rowHeight;

    int rowTextWidth = contentWidth - BaseMetrics::values.contentSidePadding * 2;
    std::string valueText;
    if (rowValue != nullptr) {
      valueText = rowValue(i);
      if (!valueText.empty()) {
        int maxValW = std::max(0, rowTextWidth - 40 - minValueGap);
        valueText = renderer.truncatedText(UI_10_FONT_ID, valueText.c_str(), maxValW);
        int valueWidth = renderer.getTextWidth(UI_10_FONT_ID, valueText.c_str()) + minValueGap;
        rowTextWidth -= valueWidth;
      }
    }

    auto itemName = rowTitle(i);
    auto font = UI_10_FONT_ID;
    auto item = renderer.truncatedText(font, itemName.c_str(), rowTextWidth);
    renderer.drawText(font, rect.x + BaseMetrics::values.contentSidePadding, itemY, item.c_str(), i != selectedIndex);

    // Apply checkerboard dither to create gray text effect for dimmed items
    if (rowDimmed && rowDimmed(i) && i != selectedIndex) {
      const int titleWidth = renderer.getTextWidth(font, item.c_str());
      const int lineH = renderer.getLineHeight(font);
      const int tx = rect.x + BaseMetrics::values.contentSidePadding;
      for (int py = itemY; py < itemY + lineH; py++)
        for (int px = tx; px < tx + titleWidth; px++)
          if ((px + py) % 2 == 0) renderer.drawPixel(px, py, false);
    }

    if (rowSubtitle != nullptr) {
      std::string subtitleText = rowSubtitle(i);
      if (!subtitleText.empty()) {
        auto subtitle = renderer.truncatedText(SMALL_FONT_ID, subtitleText.c_str(), rowTextWidth);
        renderer.drawText(SMALL_FONT_ID, rect.x + BaseMetrics::values.contentSidePadding, itemY + 22, subtitle.c_str(),
                          i != selectedIndex);
      }
    }

    if (!valueText.empty()) {
      const auto valueTextWidth = renderer.getTextWidth(UI_10_FONT_ID, valueText.c_str());
      int valueY = itemY;
      if (rowSubtitle != nullptr) {
        valueY = itemY + 10;
      }
      renderer.drawText(UI_10_FONT_ID, rect.x + contentWidth - BaseMetrics::values.contentSidePadding - valueTextWidth,
                        valueY, valueText.c_str(), i != selectedIndex);
    }
  }

  if (prewarmed) releaseRowPrewarm(renderer);
}

namespace {
// headerBand moves the band's top edge by this amount so the status row starts
// at HEADER_STATUS_TOP on every theme. Bezel clearance stays in headerOffsetY.
int headerBandTopShift() { return BaseTheme::HEADER_STATUS_TOP - UITheme::getInstance().getMetrics().topPadding; }
}  // namespace

int BaseTheme::headerStatusInset() { return HEADER_STATUS_EDGE_INSET; }

void BaseTheme::applyHeaderStatus(const GfxRenderer& renderer, freeink::ui::HeaderProps& props) {
  const ThemeMetrics& metrics = UITheme::getInstance().getMetrics();
  auto& status = props.status;

  // Status text stays at the fixed small font on every screen: FONT_LABEL is
  // bound to SMALL_FONT_ID by makeUiTarget() (FUI screens) and drawHeader()
  // (passive frames), while the uiScale FONT_SMALL is for list subtitles.
  status.battery.text.font = freeink::ui::GfxRendererTarget::FONT_LABEL;

  status.showBattery = true;
  const uint16_t percentage = powerManager.getBatteryPercentage();
  status.battery.percent = static_cast<uint8_t>(percentage > 100 ? 100 : percentage);
  status.battery.charging = gpio.isUsbConnected();
  // Static label buffers: headers draw on the single render task, and the
  // strings only need to outlive the fui::header() call that consumes them.
  static char percentText[8];
  if (SETTINGS.hideBatteryPercentage != CrossPointSettings::HIDE_BATTERY_PERCENTAGE::HIDE_ALWAYS) {
    snprintf(percentText, sizeof(percentText), "%u%%", static_cast<unsigned>(percentage));
    status.battery.label = percentText;
  }
  status.battery.glyphWidth = 16;
  status.battery.glyphHeight = 12;
  status.battery.gap = batteryPercentSpacing;
  status.batteryLeft = false;
  status.edgeInset = static_cast<int16_t>(headerStatusInset());

  // Header chrome geometry uses Lyra's fixed status strip: battery top-right,
  // clock top-left. Themes cannot reposition either indicator.
  // The content row (title, back arrow, trailing action buttons) centers on
  // the region between the strip and the band bottom, so its padding reads
  // as balanced under the status line rather than against the full band.
  // Text hangs low in its line cell; the icon buttons drop to the centre of
  // the title font's capitals to align with the glyphs the user sees.
  // Buttons keep a standard square (a band-8 button dwarfs its 24px icon);
  // the boxes are invisible and minTouchSize pads the tap target.
  constexpr int16_t headerButtonSize = 48;
  const int16_t bandHeight = static_cast<int16_t>(metrics.headerHeight);
  const int16_t strip = HEADER_STATUS_HEIGHT;
  const int titleFontId = uiScaleSpec().titleFontId;
  int16_t opticalDrop = 0;
  const auto titleFont = renderer.getFontMap().find(titleFontId);
  if (titleFont != renderer.getFontMap().end()) {
    const EpdFontData* face = titleFont->second.getData(EpdFontFamily::REGULAR);
    const auto capital = titleFont->second.getGlyph('H', EpdFontFamily::REGULAR);
    if (capital && face->advanceY > 0) {
      // Twice the distance from the line cell's centre to the capital's, in
      // the font's own pixels, then rounded into the renderer's line height.
      const int drop2 = 2 * (face->ascender - capital->top) + capital->height - face->advanceY;
      opticalDrop =
          static_cast<int16_t>((drop2 * renderer.getLineHeight(titleFontId) + face->advanceY) / (2 * face->advanceY));
    }
  }
  props.leadingSize = headerButtonSize;
  props.trailingSize = headerButtonSize;
  props.leadingStyles = freeink::ui::plainStyles(freeink::ui::Paint::solid(freeink::ui::Color::Black));
  // Only the status row moves to the shared slot. The title and buttons keep
  // the theme's own layout: they center below the theme's strip height, and
  // the band-top shift is taken back out (in full for the top-relative
  // buttons, half for the band-centered title).
  const int16_t contentStrip = static_cast<int16_t>(metrics.batteryBarHeight);
  const int shift = headerBandTopShift();
  props.actionOffsetY =
      static_cast<int16_t>(contentStrip + (bandHeight - contentStrip - headerButtonSize) / 2 - 4 + opticalDrop - shift);
  // headerBand lowers only the band's top edge by headerOffsetY, which moves a
  // centered title half as far as the buttons; the second half goes here.
  props.titleOffsetY = static_cast<int16_t>(contentStrip / 2 + (BoardConfig::ACTIVE.headerOffsetY - shift) / 2);
  status.stripHeight = strip;
  status.clockCentered = false;

  // The user's setting alone controls the clock; themes cannot hide or center it. Boards without
  // a clock chip (X4) show the system clock too, even when it is only the time restored at boot: a
  // visibly wrong time is what tells the reader to sync it.
  static char clockText[10];
  if (SETTINGS.clockShowInHeader && halClock.hasTime() &&
      halClock.formatTime(clockText, sizeof(clockText), SETTINGS.clockFormat == 1)) {
    status.clockText = clockText;
  }
}

freeink::ui::Rect BaseTheme::headerBand(const GfxRenderer& renderer, const freeink::ui::Rect rect,
                                        freeink::ui::HeaderProps& props) {
  int top, right, bottom, left;
  renderer.getOrientedViewableTRBL(&top, &right, &bottom, &left);
  const auto l = static_cast<int16_t>(left);
  const auto r = static_cast<int16_t>(right);
  // Move the top edge to the shared status slot without moving the header's
  // bottom edge or changing the available content area below it.
  const int16_t shift = static_cast<int16_t>(headerBandTopShift());
  const int16_t offset = static_cast<int16_t>(BoardConfig::ACTIVE.headerOffsetY + shift);
  props.bleed = freeink::ui::Insets{0, r, 0, l};
  const int corner = BoardConfig::ACTIVE.cornerRadius;
  props.status.edgeInset = static_cast<int16_t>(props.status.edgeInset + std::max(0, corner - std::min(left, right)));
  return freeink::ui::Rect{static_cast<int16_t>(rect.x + l), static_cast<int16_t>(rect.y + offset),
                           static_cast<int16_t>(rect.width - l - r), static_cast<int16_t>(rect.height - offset)};
}

void BaseTheme::drawHeader(const GfxRenderer& renderer, Rect rect, const char* title, const char* subtitle,
                           const bool backButton, const int underline) const {
  drawHeaderBand(renderer, rect, title, subtitle, backButton, underline, false, nullptr);
}

void BaseTheme::drawMenuHeader(const GfxRenderer& renderer, const Rect rect, const char* title, const bool backButton,
                               const bool titleFocused, MenuHeaderHits* hits, const bool filesFocused) {
  MenuHeaderHits local;
  drawHeaderBand(renderer, rect, title, nullptr, backButton, -1, titleFocused, hits ? hits : &local, filesFocused);
}

// The Cover Grid theme draws Tabler outlines, like its tab bar; the others Lucide, like their headers.
const freeink::Icon& BaseTheme::menuFolderIcon() {
  return UITheme::hasCoverGridHome() ? icon_tabler_menu_folder_32 : icon_menu_folder_32;
}

const freeink::Icon& BaseTheme::menuSearchIcon() {
  return UITheme::hasCoverGridHome() ? icon_tabler_menu_search_32 : icon_search_32;
}

const freeink::Icon& BaseTheme::menuRefreshIcon() {
  return UITheme::hasCoverGridHome() ? icon_tabler_menu_refresh_32 : icon_refresh_cw_32;
}

freeink::ui::Rect BaseTheme::drawTitleMenu(freeink::ui::DrawTarget& target, const freeink::ui::Rect band,
                                           const freeink::ui::HeaderProps& props, const bool draw) {
  namespace fui = freeink::ui;
  // Same geometry as the header's left-aligned title, after the leading button when there is one.
  int titleX = band.x + props.sidePadding;
  const int btn = props.leadingSize > 0 ? props.leadingSize : band.height - 8;
  if (props.leadingIcon && props.leadingAction != fui::NO_ACTION) {
    titleX = std::max(titleX, band.x + 4 + (btn + props.leadingIcon.width) / 2 + 6);
  }
  const int titleW = target.measureText(props.titleText.font, props.title, props.titleText).width;
  const int lineH = target.lineHeight(props.titleText.font);
  const int titleY = band.y + props.titleOffsetY + (band.height - lineH) / 2;
  const freeink::Icon& chevron = UITheme::hasCoverGridHome() ? icon_tabler_menu_chevron_24 : icon_menu_chevron_24;
  const int chevronX = titleX + titleW + 6;
  // Centred on the lowercase letters: centring on the line box sat it above them.
  const fui::Rect xInk = target.inkBounds(props.titleText.font, "x", props.titleText);
  const int chevronY = titleY + xInk.y + xInk.height / 2 - chevron.h / 2;
  if (draw) {
    fui::drawBitmap(target,
                    fui::Rect{static_cast<int16_t>(chevronX), static_cast<int16_t>(chevronY),
                              static_cast<int16_t>(chevron.w), static_cast<int16_t>(chevron.h)},
                    fui::bitmapFromIcon(chevron), fui::BitmapMode::Center);
  }
  constexpr int pad = 8;
  return fui::Rect{static_cast<int16_t>(titleX - pad), static_cast<int16_t>(band.y + 4 + props.actionOffsetY),
                   static_cast<int16_t>(chevronX + chevron.w + 2 * pad - titleX), static_cast<int16_t>(btn)};
}

freeink::ui::Rect BaseTheme::headerTrailingRect(const freeink::ui::Rect band, const freeink::ui::HeaderProps& props) {
  // Same geometry as fui::header's trailing slot.
  const int btn = props.trailingSize > 0 ? props.trailingSize : band.height - 8;
  return freeink::ui::Rect{static_cast<int16_t>(band.right() - 12 - btn),
                           static_cast<int16_t>(band.y + 4 + props.actionOffsetY), static_cast<int16_t>(btn),
                           static_cast<int16_t>(btn)};
}

void BaseTheme::drawHeaderFocus(const GfxRenderer& renderer, const Rect box) {
  renderer.fillRoundedRect(box.x, box.y, box.width, box.height, UITheme::FOCUS_RING_RADIUS, Color::LightGray);
}

void BaseTheme::drawHeaderBand(const GfxRenderer& renderer, Rect rect, const char* title, const char* subtitle,
                               const bool backButton, const int underline, const bool titleFocused,
                               MenuHeaderHits* menu, const bool filesFocused) {
  // Every activity header renders through the FreeInkUI header + battery
  // indicator components, styled by the active theme's tokens (padding,
  // centering, underline). Non-interactive frame: no hit rects registered.
  namespace fui = freeink::ui;
  const auto spec = uiScaleSpec();
  fui::GfxRendererFrame<1> ui(renderer, spec.smallFontId, spec.bodyFontId, spec.titleFontId);
  // Refresh the app-wide shared tokens instead of copying ~1.5KB of
  // ThemeTokens onto this render-path stack frame; the values derived here
  // are identical to what every FreeInkApp screen derives. Goes through the
  // same publish-a-fresh-slot path applySharedUiTheme() uses (see
  // UiAppHelpers.h) rather than overwriting the previously-published
  // instance in place, since some other FreeInkApp could be mid-read of it.
  const fui::ThemeTokens& tokens = refreshSharedUiThemeTokens(ui.target);
  // Header status text (battery percent, right label) stays at the fixed
  // small font like the legacy headers; the uiScale small font is for list
  // subtitles.
  ui.target.setFont(fui::GfxRendererTarget::FONT_SMALL, SMALL_FONT_ID);
  ui.target.setFont(fui::GfxRendererTarget::FONT_LABEL, SMALL_FONT_ID);

  fui::HeaderProps props;
  props.title = title;
  props.rightLabel = subtitle;  // firmware headers right-align the secondary text
  // Battery + clock chrome and their title reserves live in the FreeInkUI
  // header component; this only fills the values from settings and metrics.
  applyHeaderStatus(renderer, props);
  // Callers pass a full-width header rect; headerBand fits it to the board's bezel.
  const fui::Rect band = headerBand(renderer,
                                    fui::Rect{static_cast<int16_t>(rect.x), static_cast<int16_t>(rect.y),
                                              static_cast<int16_t>(rect.width), static_cast<int16_t>(rect.height)},
                                    props);
  if (rect.height < UITheme::getInstance().getMetrics().headerHeight) {
    // Short bands (home) are not split into strip + content row: the title
    // centers on the band, clear of the band's bottom edge.
    props.titleOffsetY = 0;
  }
  // Tappable back button leading the band on touch boards, so every pushed
  // screen offers a visible way out beside the edge-swipe gesture. This frame
  // registers no hit rects, so the rect is recorded in HeaderBackTapTarget and
  // MappedInputManager folds taps on it into Button::Back. Same geometry as
  // the FUI header's leading slot (applyHeaderStatus set the size/offset) so
  // the recorded rect matches the drawn button.
  const int16_t backBtnSize = props.leadingSize;
  const bool showBackButton = backButton && title != nullptr && gpio.hasTouch();
  if (showBackButton) {
    props.leadingIcon = fui::bitmapFromIcon(icon_header_back_32);
    props.leadingAction = 1;  // any non-NO_ACTION id: paints the button, routing is via HeaderBackTapTarget
    HeaderBackTapTarget::set(band.x + 4, band.y + 4 + props.actionOffsetY, backBtnSize, backBtnSize);
  } else {
    HeaderBackTapTarget::clear();
  }
  // Cover Grid drops the rule under every header: its screens carry their own band (tabs, a
  // grid) right below the title, and the two lines stacked read as a drawing fault.
  const bool showRule = underline < 0 ? !UITheme::hasCoverGridHome() : underline != 0;
  props.titleText = tokens.titleText;
  props.titleText.align = tokens.headerTitleAlign;
  // A centred title is kept clear of the right label on both sides, so a long one (the version in
  // Settings) cut it to a few letters in Classic. Beside a right label the title leads instead.
  if (subtitle != nullptr && subtitle[0] != '\0' && props.titleText.align == fui::TextAlign::Center) {
    props.titleText.align = fui::TextAlign::Left;
  }
  // Compact Home titles use a 12px visible gap below the clock. Centering
  // font line boxes in the short band does not achieve this because the clock
  // and title have different ink metrics, especially on inset panels.
  // Adjust only the title, never the clock, band bottom, cover, or menu.
  if (title && props.status.clockText && rect.height < UITheme::getInstance().getMetrics().headerHeight &&
      props.titleText.align == fui::TextAlign::Left) {
    const fui::Rect clockInk =
        ui.target.inkBounds(props.status.battery.text.font, props.status.clockText, props.status.battery.text);
    const fui::Rect titleInk = ui.target.inkBounds(props.titleText.font, title, props.titleText);
    const int clockTop = band.y + (props.status.stripHeight - clockInk.height) / 2;
    const int titleTop = band.y + (band.height - ui.target.lineHeight(props.titleText.font)) / 2 + titleInk.y;
    // Reserve six pixels under the visible title before the cover tile starts.
    constexpr int clockTitleGap = 12;
    const int targetTop = std::min(clockTop + clockInk.height + clockTitleGap, band.bottom() - titleInk.height - 6);
    props.titleOffsetY = static_cast<int16_t>(std::max(0, targetTop - titleTop));
  }
  props.subtitleText = tokens.smallText;
  props.styles = tokens.popup;
  props.sidePadding = tokens.headerSidePadding;
  // Align compact Home book titles with the clock's actual left inset.
  // Keep other headers and centered titles on their existing theme padding.
  if (title && rect.height < UITheme::getInstance().getMetrics().headerHeight &&
      props.titleText.align == fui::TextAlign::Left) {
    props.sidePadding = props.status.edgeInset;
  }
  // Underline only under a titled header: an untitled band (Lyra home screen)
  // historically drew no rule, and the old themes keyed the line on the title.
  if (!showRule) {
    // The theme's own popup style may already carry the rule, so clearing borderEdges is not
    // enough on every theme.
    props.styles.normal.border = fui::Paint::none();
    props.styles.normal.borderWidth = 0;
  }
  // The rule runs the full width, like the tab band's: only the header's content is inset from the
  // bezel. So the band draws none, and the rule is filled across the whole header rect after it.
  const int rule = !showRule || title == nullptr                             ? 0
                   : props.styles.normal.border.kind != fui::PaintKind::None ? props.styles.normal.borderWidth
                                                                             : tokens.headerUnderline;
  props.styles.normal.border = fui::Paint::none();
  props.styles.normal.borderWidth = 0;
  props.borderEdges = fui::EdgesNone;
  if (menu) {
    props.titleText.align = fui::TextAlign::Left;
    props.trailingIcon = fui::bitmapFromIcon(menuFolderIcon());
    props.trailingAction = 1;  // any non-NO_ACTION id: paints the button, routing is via `menu`
    props.trailingSize = props.leadingSize;
    // No button background, so the focus fill under it stays visible.
    props.trailingStyles = fui::plainStyles(fui::Paint::solid(fui::Color::Black));
  }
  if (menu && title) {
    const fui::Rect files = headerTrailingRect(band, props);
    menu->files = Rect{files.x, files.y, files.width, files.height};
    const fui::Rect hit = drawTitleMenu(ui.target, band, props, /*draw=*/false);
    menu->title = Rect{hit.x, hit.y, hit.width, hit.height};
    // The focus fill goes under the header, so the band must not paint over it.
    props.styles.normal.background = fui::Paint::none();
    if (titleFocused) drawHeaderFocus(renderer, menu->title);
    if (filesFocused) drawHeaderFocus(renderer, menu->files);
  }
  fui::header(ui.frame, band, props);
  if (menu && title) drawTitleMenu(ui.target, band, props);
  if (rule > 0) {
    ui.target.fill(fui::Rect{static_cast<int16_t>(rect.x), static_cast<int16_t>(rect.y + rect.height - rule),
                             static_cast<int16_t>(rect.width), static_cast<int16_t>(rule)},
                   fui::Paint::solid(fui::Color::Black));
  }
}

void BaseTheme::drawSubHeader(const GfxRenderer& renderer, Rect rect, const char* label, const char* rightLabel) const {
  constexpr int labelGap = 10;
  const int contentWidth = std::max(0, rect.width - BaseMetrics::values.contentSidePadding * 2);

  int labelWidth = contentWidth;
  if (rightLabel) {
    auto truncatedRightLabel = renderer.truncatedText(SMALL_FONT_ID, rightLabel, contentWidth, EpdFontFamily::REGULAR);
    const int rightLabelWidth = renderer.getTextWidth(SMALL_FONT_ID, truncatedRightLabel.c_str());
    renderer.drawText(SMALL_FONT_ID, rect.x + rect.width - BaseMetrics::values.contentSidePadding - rightLabelWidth,
                      rect.y + 7, truncatedRightLabel.c_str());
    labelWidth = std::max(0, contentWidth - rightLabelWidth - labelGap);
  }

  if (labelWidth > 0) {
    auto truncatedLabel = renderer.truncatedText(UI_12_FONT_ID, label, labelWidth, EpdFontFamily::REGULAR);
    renderer.drawText(UI_12_FONT_ID, rect.x + BaseMetrics::values.contentSidePadding, rect.y, truncatedLabel.c_str(),
                      true, EpdFontFamily::REGULAR);
  }
}

int BaseTheme::tabScrollOffset(const GfxRenderer& renderer, const Rect rect, const std::vector<TabInfo>& tabs,
                               const int fontId, const int extraPerTab, const int spacing, const int sidePad,
                               const bool boldSelected) {
  int total = 0, selLeft = 0, selRight = 0;
  bool found = false;
  for (const auto& tab : tabs) {
    const int w = renderer.getTextWidth(fontId, tab.label,
                                        (boldSelected && tab.selected) ? EpdFontFamily::BOLD : EpdFontFamily::REGULAR) +
                  extraPerTab;
    if (tab.selected) {
      selLeft = total;
      selRight = total + w;
      found = true;
    }
    total += w + spacing;
  }
  total -= spacing;  // no trailing gap

  const int avail = rect.width - 2 * sidePad;
  if (!found || total <= avail) return 0;

  // Prefer revealing what follows the selected tab.
  int offset = 0;
  if (selRight > avail) offset = selRight - avail;
  if (selLeft < offset) offset = selLeft;
  return std::clamp(offset, 0, total - avail);
}

void BaseTheme::drawTabBar(const GfxRenderer& renderer, const Rect rect, const std::vector<TabInfo>& tabs,
                           bool selected) const {
  constexpr int underlineHeight = 2;  // Height of selection underline
  constexpr int underlineGap = 4;     // Gap between text and underline

  const int lineHeight = renderer.getLineHeight(UI_12_FONT_ID);
  const int sidePad = BaseMetrics::values.contentSidePadding;

  // See LyraTheme::drawTabBar.
  const int scrollX =
      tabScrollOffset(renderer, rect, tabs, UI_12_FONT_ID, 0, BaseMetrics::values.tabSpacing, sidePad, true);
  int currentX = rect.x + sidePad - scrollX;

  for (const auto& tab : tabs) {
    const int textWidth =
        renderer.getTextWidth(UI_12_FONT_ID, tab.label, tab.selected ? EpdFontFamily::BOLD : EpdFontFamily::REGULAR);
    if (currentX < rect.x || currentX + textWidth > rect.x + rect.width) {
      currentX += textWidth + BaseMetrics::values.tabSpacing;
      continue;
    }

    // Draw underline for selected tab
    if (tab.selected) {
      if (selected) {
        renderer.fillRect(currentX - 3, rect.y, textWidth + 6, lineHeight + underlineGap);
      } else {
        renderer.fillRect(currentX, rect.y + lineHeight + underlineGap, textWidth, underlineHeight);
      }
    }

    // Draw tab label
    renderer.drawText(UI_12_FONT_ID, currentX, rect.y, tab.label, !(tab.selected && selected),
                      tab.selected ? EpdFontFamily::BOLD : EpdFontFamily::REGULAR);

    currentX += textWidth + BaseMetrics::values.tabSpacing;
  }
}

bool BaseTheme::tabIndexFromPoint(const GfxRenderer& renderer, const Rect rect, const std::vector<TabInfo>& tabs,
                                  const int x, const int y, int& index) const {
  if (tabs.empty() || y < rect.y || y >= rect.y + rect.height) {
    return false;
  }

  // Same offset and skip rule as drawTabBar, so off-screen tabs are not touchable.
  const int sidePad = BaseMetrics::values.contentSidePadding;
  const int scrollX =
      tabScrollOffset(renderer, rect, tabs, UI_12_FONT_ID, 0, BaseMetrics::values.tabSpacing, sidePad, true);
  int currentX = rect.x + sidePad - scrollX;
  for (size_t i = 0; i < tabs.size(); i++) {
    const auto& tab = tabs[i];
    const int textWidth =
        renderer.getTextWidth(UI_12_FONT_ID, tab.label, tab.selected ? EpdFontFamily::BOLD : EpdFontFamily::REGULAR);
    if (currentX < rect.x || currentX + textWidth > rect.x + rect.width) {
      currentX += textWidth + BaseMetrics::values.tabSpacing;
      continue;  // not drawn, so not touchable
    }
    const int left = (i == 0) ? rect.x : currentX - BaseMetrics::values.tabSpacing / 2;
    const int right = currentX + textWidth + BaseMetrics::values.tabSpacing / 2;
    if (x >= left && x < right) {
      index = static_cast<int>(i);
      return true;
    }
    currentX += textWidth + BaseMetrics::values.tabSpacing;
  }

  return false;
}

// Draw the "Recent Book" cover card on the home screen
// TODO: Refactor method to make it cleaner, split into smaller methods
void BaseTheme::drawRecentBookCover(GfxRenderer& renderer, Rect rect, const std::vector<RecentBook>& recentBooks,
                                    const int selectorIndex, bool& coverRendered, bool& coverBufferStored,
                                    bool& bufferRestored, std::function<bool()> storeCoverBuffer,
                                    int progressPercent) const {
  const bool hasContinueReading = !recentBooks.empty();
  const bool bookSelected = hasContinueReading && selectorIndex == 0;

  // --- Top "book" card for the current title (selectorIndex == 0) ---
  // When there's no cover image, use fixed size (half screen)
  // When there's cover image, adapt width to image aspect ratio, keep height fixed at 400px
  const int baseHeight = rect.height;  // Fixed height (400px)

  int bookWidth, bookX;
  bool hasCoverImage = false;

  if (hasContinueReading && !recentBooks[0].coverBmpPath.empty()) {
    // Try to get actual image dimensions from BMP header
    const std::string coverBmpPath =
        UITheme::getCoverThumbPath(recentBooks[0].coverBmpPath, BaseMetrics::values.homeCoverHeight);

    // Shared helper: manga carry a JPG/PNG cover, EPUB/XTC a generated BMP thumbnail -- this
    // theme only read the BMP form and fell back to the placeholder card for every manga.
    int imgWidth = 0, imgHeight = 0;
    if (UITheme::getCoverThumbSize(coverBmpPath, &imgWidth, &imgHeight)) {
      hasCoverImage = true;
      // Calculate width based on aspect ratio, maintaining baseHeight
      const float aspectRatio = static_cast<float>(imgWidth) / static_cast<float>(imgHeight);
      bookWidth = static_cast<int>(baseHeight * aspectRatio);

      // Ensure width doesn't exceed reasonable limits (max 90% of screen width)
      const int maxWidth = static_cast<int>(rect.width * 0.9f);
      if (bookWidth > maxWidth) {
        bookWidth = maxWidth;
      }
    }
  }

  if (!hasCoverImage) {
    // No cover: use half screen size
    bookWidth = rect.width / 2;
  }

  bookX = rect.x + (rect.width - bookWidth) / 2;
  const int bookY = rect.y;
  const int bookHeight = baseHeight;

  // Bookmark dimensions (used in multiple places)
  const int bookmarkWidth = bookWidth / 8;
  const int bookmarkHeight = bookHeight / 5;
  const int bookmarkX = bookX + bookWidth - bookmarkWidth - 10;
  const int bookmarkY = bookY + 5;

  // Draw book card regardless, fill with message based on `hasContinueReading`
  {
    // Draw cover image as background if available (inside the box)
    // Only load from SD on first render, then use stored buffer

    if (hasContinueReading && !recentBooks[0].coverBmpPath.empty() && !coverRendered) {
      const std::string coverBmpPath =
          UITheme::getCoverThumbPath(recentBooks[0].coverBmpPath, BaseMetrics::values.homeCoverHeight);

      // First time: load cover from SD and render (same shared helper as the measure above;
      // bookWidth and bookHeight already match the image's aspect ratio).
      if (UITheme::drawCoverThumb(renderer, coverBmpPath, bookX, bookY, bookHeight, bookWidth) > 0) {
        // Draw border around the card
        renderer.drawRect(bookX, bookY, bookWidth, bookHeight);

        // No bookmark ribbon when cover is shown - it would just cover the art

        // Store the buffer with cover image for fast navigation
        coverBufferStored = storeCoverBuffer();
        coverRendered = coverBufferStored;  // Only consider it rendered if we successfully stored the buffer

        // First render: if selected, draw selection indicators now
        if (bookSelected) {
          LOG_DBG("THEME", "Drawing selection");
          renderer.drawRect(bookX + 1, bookY + 1, bookWidth - 2, bookHeight - 2);
          renderer.drawRect(bookX + 2, bookY + 2, bookWidth - 4, bookHeight - 4);
        }
      }
    }

    if (!bufferRestored && !coverRendered) {
      // No cover image: draw border or fill, plus bookmark as visual flair
      if (bookSelected) {
        renderer.fillRect(bookX, bookY, bookWidth, bookHeight);
      } else {
        renderer.drawRect(bookX, bookY, bookWidth, bookHeight);
      }

      // Draw bookmark ribbon when no cover image (visual decoration)
      if (hasContinueReading) {
        const int notchDepth = bookmarkHeight / 3;
        const int centerX = bookmarkX + bookmarkWidth / 2;

        const int xPoints[5] = {
            bookmarkX,                  // top-left
            bookmarkX + bookmarkWidth,  // top-right
            bookmarkX + bookmarkWidth,  // bottom-right
            centerX,                    // center notch point
            bookmarkX                   // bottom-left
        };
        const int yPoints[5] = {
            bookmarkY,                                // top-left
            bookmarkY,                                // top-right
            bookmarkY + bookmarkHeight,               // bottom-right
            bookmarkY + bookmarkHeight - notchDepth,  // center notch point
            bookmarkY + bookmarkHeight                // bottom-left
        };

        // Draw bookmark ribbon (inverted if selected)
        renderer.fillPolygon(xPoints, yPoints, 5, !bookSelected);
      }
    }

    // If buffer was restored, draw selection indicators if needed
    if (bufferRestored && bookSelected && coverRendered) {
      // Draw selection border (no bookmark inversion needed since cover has no bookmark)
      renderer.drawRect(bookX + 1, bookY + 1, bookWidth - 2, bookHeight - 2);
      renderer.drawRect(bookX + 2, bookY + 2, bookWidth - 4, bookHeight - 4);
    }
  }

  if (hasContinueReading) {
    const std::string& lastBookTitle = recentBooks[0].title;
    const std::string& lastBookAuthor = recentBooks[0].author;

    // Invert text colors based on selection state:
    // - With cover: selected = white text on black box, unselected = black text on white box
    // - Without cover: selected = white text on black card, unselected = black text on white card

    auto lines = renderer.wrappedText(UI_12_FONT_ID, lastBookTitle.c_str(), bookWidth - 40, 3);

    // Book title text
    int totalTextHeight = renderer.getLineHeight(UI_12_FONT_ID) * static_cast<int>(lines.size());
    if (!lastBookAuthor.empty()) {
      totalTextHeight += renderer.getLineHeight(UI_10_FONT_ID) * 3 / 2;
    }

    // Vertically center the title block within the card
    int titleYStart = bookY + (bookHeight - totalTextHeight) / 2;

    const auto truncatedAuthor = lastBookAuthor.empty()
                                     ? std::string{}
                                     : renderer.truncatedText(UI_12_FONT_ID, lastBookAuthor.c_str(), bookWidth - 40);

    // If cover image was rendered, draw box behind title and author
    if (coverRendered) {
      constexpr int boxPadding = 8;
      // Calculate the max text width for the box
      int maxTextWidth = 0;
      for (const auto& line : lines) {
        const int lineWidth = renderer.getTextWidth(UI_12_FONT_ID, line.c_str());
        if (lineWidth > maxTextWidth) {
          maxTextWidth = lineWidth;
        }
      }
      if (!truncatedAuthor.empty()) {
        const int authorWidth = renderer.getTextWidth(UI_10_FONT_ID, truncatedAuthor.c_str());
        if (authorWidth > maxTextWidth) {
          maxTextWidth = authorWidth;
        }
      }

      const int boxWidth = maxTextWidth + boxPadding * 2;
      const int boxHeight = totalTextHeight + boxPadding * 2;
      const int boxX = rect.x + (rect.width - boxWidth) / 2;
      const int boxY = titleYStart - boxPadding;

      // Draw box (inverted when selected: black box instead of white)
      renderer.fillRect(boxX, boxY, boxWidth, boxHeight, bookSelected);
      // Draw border around the box (inverted when selected: white border instead of black)
      renderer.drawRect(boxX, boxY, boxWidth, boxHeight, !bookSelected);
    }

    for (const auto& line : lines) {
      renderer.drawCenteredText(UI_12_FONT_ID, titleYStart, line.c_str(), !bookSelected);
      titleYStart += renderer.getLineHeight(UI_12_FONT_ID);
    }

    if (!truncatedAuthor.empty()) {
      titleYStart += renderer.getLineHeight(UI_12_FONT_ID) / 2;
      renderer.drawCenteredText(UI_12_FONT_ID, titleYStart, truncatedAuthor.c_str(), !bookSelected);
    }

    // "Continue Reading" label at the bottom
    const int continueY = bookY + bookHeight - renderer.getLineHeight(UI_10_FONT_ID) * 3 / 2;
    if (coverRendered) {
      // Draw box behind "Continue Reading" text (inverted when selected: black box instead of white)
      const char* continueText = tr(STR_CONTINUE_READING);
      const int continueTextWidth = renderer.getTextWidth(UI_10_FONT_ID, continueText);
      constexpr int continuePadding = 6;
      const int continueBoxWidth = continueTextWidth + continuePadding * 2;
      const int continueBoxHeight = renderer.getLineHeight(UI_10_FONT_ID) + continuePadding;
      const int continueBoxX = rect.x + (rect.width - continueBoxWidth) / 2;
      const int continueBoxY = continueY - continuePadding / 2;
      renderer.fillRect(continueBoxX, continueBoxY, continueBoxWidth, continueBoxHeight, bookSelected);
      renderer.drawRect(continueBoxX, continueBoxY, continueBoxWidth, continueBoxHeight, !bookSelected);
      renderer.drawCenteredText(UI_10_FONT_ID, continueY, continueText, !bookSelected);
    } else {
      renderer.drawCenteredText(UI_10_FONT_ID, continueY, tr(STR_CONTINUE_READING), !bookSelected);
    }
  } else {
    // No book to continue reading. Keep each line inside the empty cover frame: a longer translation
    // (e.g. Russian "Нет открытой книги") steps down one font size; wrapping is only the last resort.
    const int textWidth = std::max(1, bookWidth - 16);
    const auto fitFont = [&](const char* text, const int preferred, const int smaller) {
      return renderer.getTextWidth(preferred, text) <= textWidth ? preferred : smaller;
    };
    const int titleFont = fitFont(tr(STR_NO_OPEN_BOOK), UI_12_FONT_ID, UI_10_FONT_ID);
    const int hintFont = fitFont(tr(STR_START_READING), UI_10_FONT_ID, SMALL_FONT_ID);
    const auto title = renderer.wrappedText(titleFont, tr(STR_NO_OPEN_BOOK), textWidth, 3);
    const auto hint = renderer.wrappedText(hintFont, tr(STR_START_READING), textWidth, 3);
    const int titleLine = renderer.getLineHeight(titleFont);
    const int hintLine = renderer.getLineHeight(hintFont);
    int y = bookY +
            (bookHeight - static_cast<int>(title.size()) * titleLine - static_cast<int>(hint.size()) * hintLine) / 2;
    for (const auto& line : title) {
      renderer.drawCenteredText(titleFont, y, line.c_str());
      y += titleLine;
    }
    for (const auto& line : hint) {
      renderer.drawCenteredText(hintFont, y, line.c_str());
      y += hintLine;
    }
  }
}

int BaseTheme::getMenuRowHeight(const GfxRenderer&) const { return UITheme::getInstance().getMetrics().menuRowHeight; }

void BaseTheme::drawButtonMenu(GfxRenderer& renderer, Rect rect, int buttonCount, int selectedIndex,
                               const std::function<std::string(int index)>& buttonLabel,
                               const std::function<UIIcon(int index)>& rowIcon) const {
  const bool prewarmed = prewarmRows(renderer, UI_10_FONT_ID, 1 << EpdFontFamily::REGULAR, 0, buttonCount, buttonLabel);
  for (int i = 0; i < buttonCount; ++i) {
    const int tileY = BaseMetrics::values.verticalSpacing + rect.y +
                      static_cast<int>(i) * (BaseMetrics::values.menuRowHeight + BaseMetrics::values.menuSpacing);

    const bool selected = selectedIndex == i;

    if (selected) {
      renderer.fillRect(rect.x + BaseMetrics::values.contentSidePadding, tileY,
                        rect.width - BaseMetrics::values.contentSidePadding * 2, BaseMetrics::values.menuRowHeight);
    } else {
      renderer.drawRect(rect.x + BaseMetrics::values.contentSidePadding, tileY,
                        rect.width - BaseMetrics::values.contentSidePadding * 2, BaseMetrics::values.menuRowHeight);
    }

    std::string labelStr = buttonLabel(i);
    const char* label = labelStr.c_str();
    const int textWidth = renderer.getTextWidth(UI_10_FONT_ID, label);
    const int textX = rect.x + (rect.width - textWidth) / 2;
    const int lineHeight = renderer.getLineHeight(UI_10_FONT_ID);
    const int textY =
        tileY + (BaseMetrics::values.menuRowHeight - lineHeight) / 2;  // vertically centered assuming y is top of text
    // Invert text when the tile is selected, to contrast with the filled background
    renderer.drawText(UI_10_FONT_ID, textX, textY, label, selectedIndex != i);
  }
  if (prewarmed) releaseRowPrewarm(renderer);
}

Rect BaseTheme::drawPopup(const GfxRenderer& renderer, const char* message) const {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int marginX = metrics.popupMarginX;
  const int marginY = metrics.popupMarginY;
  const int frameThickness = metrics.popupFrameThickness;
  const EpdFontFamily::Style popupFontFamily = metrics.popupTextBold ? EpdFontFamily::BOLD : EpdFontFamily::REGULAR;
  // Scale y position proportionally to screen height
  const int y = static_cast<int>(renderer.getScreenHeight() * metrics.popupTopOffsetRatio);
  const int textWidth = renderer.getTextWidth(UI_12_FONT_ID, message, popupFontFamily);
  const int textHeight = renderer.getLineHeight(UI_12_FONT_ID);
  const int w = textWidth + marginX * 2;
  const int h = textHeight + marginY * 2;
  const int x = (renderer.getScreenWidth() - w) / 2;

  const bool useRoundedPopup = metrics.popupCornerRadius > 0;
  if (useRoundedPopup) {
    renderer.fillRoundedRect(x - frameThickness, y - frameThickness, w + frameThickness * 2, h + frameThickness * 2,
                             metrics.popupCornerRadius + frameThickness, Color::White);
    renderer.fillRoundedRect(x, y, w, h, metrics.popupCornerRadius, Color::Black);
  } else {
    renderer.fillRect(x - frameThickness, y - frameThickness, w + frameThickness * 2, h + frameThickness * 2, true);
    renderer.fillRect(x, y, w, h, false);
  }

  const int textX = x + (w - textWidth) / 2;
  const int textY = y + marginY + metrics.popupTextBaselineOffsetY;
  renderer.drawText(UI_12_FONT_ID, textX, textY, message, metrics.popupTextInverted, popupFontFamily);
  renderer.displayBuffer();
  return Rect{x, y, w, h};
}

void BaseTheme::fillPopupProgress(const GfxRenderer& renderer, const Rect& layout, const int progress) const {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int barHeight = metrics.popupProgressBarHeight;
  const int barWidth =
      std::max(0, layout.width - metrics.popupMarginX * 2);  // twice the margin in drawPopup to match text width
  const int barX = layout.x + (layout.width - barWidth) / 2;
  const int barY = layout.y + layout.height - metrics.popupMarginY / 2 - barHeight / 2 - 1;
  if (barWidth <= 0 || barHeight <= 0) {
    renderer.displayBuffer(HalDisplay::FAST_REFRESH);
    return;
  }

  const int scaledProgress = metrics.popupProgressClampPercent ? std::clamp(progress, 0, 100) : progress;
  const int fillWidth = barWidth * scaledProgress / 100;

  if (metrics.popupProgressDrawOutline) {
    renderer.drawRect(barX, barY, barWidth, barHeight, 1, metrics.popupProgressOutlineInverted);
  }
  if (fillWidth > 0) {
    renderer.fillRect(barX, barY, fillWidth, barHeight, metrics.popupProgressFillInverted);
  }

  renderer.displayBuffer(HalDisplay::FAST_REFRESH);
}

void BaseTheme::drawStatusBar(GfxRenderer& renderer, const float bookProgress, const int currentPage,
                              const int pageCount, std::string title, const int paddingBottom, const int textYOffset,
                              const bool fillMargin, const bool isPageBookmarked, const bool pageCountEstimated,
                              const int timeLeftSeconds, const CharCount chars) {
  auto metrics = UITheme::getInstance().getMetrics();
  int orientedMarginTop, orientedMarginRight, orientedMarginBottom, orientedMarginLeft;
  renderer.getOrientedViewableTRBL(&orientedMarginTop, &orientedMarginRight, &orientedMarginBottom,
                                   &orientedMarginLeft);
  const auto sb = SETTINGS.statusBarSpec();
  const bool showStatusBarTextLane = sb.textLaneVisible(halClock.hasTime());

  // Draw Progress Text
  const auto screenHeight = renderer.getScreenHeight();
  const int statusBarHeight =
      fillMargin ? UITheme::getReaderStatusBarHeight() : UITheme::getInstance().getStatusBarHeight();
  auto textY =
      screenHeight - statusBarHeight - orientedMarginBottom - paddingBottom - 4 + BoardConfig::ACTIVE.statusBarOffsetY;

  // The side clusters sit in the bottom corners: clear the panel's rounded corners too.
  const int corner = BoardConfig::ACTIVE.bottomCornerRadius != 0 ? BoardConfig::ACTIVE.bottomCornerRadius
                                                                 : BoardConfig::ACTIVE.cornerRadius;
  const int leftClusterX = metrics.statusBarHorizontalMargin + std::max(orientedMarginLeft, corner) + 1;
  const int rightClusterX =
      renderer.getScreenWidth() - metrics.statusBarHorizontalMargin - std::max(orientedMarginRight, corner);
  int leftClusterWidth = 0;
  int rightClusterWidth = 0;

  if (sb.showBookProgressPercent || sb.showChapterPageCount) {
    // Right aligned text for progress counter
    char progressStr[32];

    // Draw the estimate marker separately so it can use the next UI font size.
    const bool showEstimate = pageCountEstimated && sb.showChapterPageCount;

    if (sb.showBookProgressPercent && sb.showChapterPageCount) {
      snprintf(progressStr, sizeof(progressStr), "%d/%d  %.0f%%", currentPage, pageCount, bookProgress);
    } else if (sb.showBookProgressPercent) {
      snprintf(progressStr, sizeof(progressStr), "%.0f%%", bookProgress);
    } else {
      snprintf(progressStr, sizeof(progressStr), "%d/%d", currentPage, pageCount);
    }

    int progressTextWidth = renderer.getTextWidth(SMALL_FONT_ID, progressStr);
    const int estimateWidth = showEstimate ? renderer.getTextWidth(UI_10_FONT_ID, "~") : 0;
    constexpr int estimateGap = 2;
    const int estimateSpacing = showEstimate ? estimateGap : 0;
    const int progressX = rightClusterX - estimateWidth - estimateSpacing - progressTextWidth;
    if (showEstimate) {
      const int estimateY = textY + (renderer.getLineHeight(SMALL_FONT_ID) - renderer.getLineHeight(UI_10_FONT_ID)) / 2;
      renderer.drawText(UI_10_FONT_ID, progressX, estimateY, "~");
    }
    renderer.drawText(SMALL_FONT_ID, progressX + estimateWidth + estimateSpacing, textY, progressStr);

    rightClusterWidth += estimateWidth + estimateSpacing + progressTextWidth;
  }

  // Time left, ahead of the page count and percent: whole minutes, so it does not change on every
  // page; -1 (not enough reading measured yet) leaves the slot empty.
  if (sb.timeLeftMode != CrossPointSettings::TIME_LEFT_HIDE && timeLeftSeconds >= 0) {
    char timeStr[32];
    const int minutes = (timeLeftSeconds + 30) / 60;
    if (minutes < 1) {
      snprintf(timeStr, sizeof(timeStr), "%s", tr(STR_TIME_LEFT_UNDER_MIN));
    } else if (minutes < 60) {
      snprintf(timeStr, sizeof(timeStr), tr(STR_TIME_LEFT_MIN), minutes);
    } else {
      snprintf(timeStr, sizeof(timeStr), tr(STR_TIME_LEFT_H_MIN), minutes / 60, minutes % 60);
    }
    // The same gap the page count and percent keep between them.
    const int gap = rightClusterWidth > 0 ? renderer.getTextWidth(SMALL_FONT_ID, "  ") : 0;
    const int timeWidth = renderer.getTextWidth(SMALL_FONT_ID, timeStr);
    renderer.drawText(SMALL_FONT_ID, rightClusterX - rightClusterWidth - gap - timeWidth, textY, timeStr);
    rightClusterWidth += gap + timeWidth;
  }

  // Character count, ahead of the time left.
  if (sb.charCountMode != CrossPointSettings::CHAR_COUNT_HIDE && chars.visible()) {
    char charStr[32];
    chars.format(charStr, sizeof(charStr));
    const int gap = rightClusterWidth > 0 ? renderer.getTextWidth(SMALL_FONT_ID, "  ") : 0;
    const int charWidth = renderer.getTextWidth(SMALL_FONT_ID, charStr);
    renderer.drawText(SMALL_FONT_ID, rightClusterX - rightClusterWidth - gap - charWidth, textY, charStr);
    rightClusterWidth += gap + charWidth;
  }

  // Draw Progress Bar
  if (sb.showsProgressBar()) {
    size_t progress;
    if (sb.progressBarMode == CrossPointSettings::STATUS_BAR_PROGRESS_BAR::BOOK_PROGRESS) {
      progress = static_cast<size_t>(bookProgress);
    } else {
      // Chapter progress
      progress = (pageCount > 0) ? (static_cast<float>(currentPage) / pageCount) * 100 : 0;
    }
    if (BoardConfig::isEegoA4() && fillMargin) {
      // EEGO A4: a slim line hugging the bottom bezel instead of a slab filling
      // the bottom inset. Its top row sits edgeGap px above the panel edge and
      // it fills down to the edge, so no gap shows under it at any viewing
      // angle. Both ends stop where the rounded corners start to cut in.
      constexpr int edgeGap = 7;
      const int barY = screenHeight - edgeGap - sb.progressBarHeightPx - paddingBottom;
      const int radius = corner;
      const int d = std::max(0, radius - edgeGap);
      const int intrusion =
          radius > 0 ? static_cast<int>(std::ceil(radius - std::sqrt(static_cast<float>(radius * radius - d * d)))) : 0;
      const int barLeft = std::max(orientedMarginLeft, intrusion + 1);
      const int barRight = renderer.getScreenWidth() - std::max(orientedMarginRight, intrusion + 1);
      const int barWidth = std::max(0, barRight - barLeft) * static_cast<int>(std::min<size_t>(progress, 100)) / 100;
      renderer.fillRect(barLeft, barY, barWidth, sb.progressBarHeightPx + edgeGap, true);
    } else {
      const int barMarginLeft = fillMargin ? 0 : orientedMarginLeft;
      const int barMarginRight = fillMargin ? 0 : orientedMarginRight;
      const int progressBarMaxWidth = renderer.getScreenWidth() - barMarginLeft - barMarginRight;
      const int progressBarY = renderer.getScreenHeight() - orientedMarginBottom - sb.progressBarHeightPx -
                               paddingBottom + (fillMargin ? 1 : 0);
      const int barWidth = progressBarMaxWidth * progress / 100;
      const int barHeight = sb.progressBarHeightPx + (fillMargin ? orientedMarginBottom - 1 : 0);
      renderer.fillRect(barMarginLeft, progressBarY, barWidth, barHeight, true);
    }
  }

  // Draw Battery
  const bool showBatteryPercentage = sb.showBatteryPercent;

  if (sb.showBattery) {
    GUI.drawBatteryLeft(renderer,
                        Rect{leftClusterX + leftClusterWidth, textY, metrics.batteryWidth, metrics.batteryHeight},
                        showBatteryPercentage);
    int batteryWidth = metrics.batteryWidth;

    if (showBatteryPercentage) {
      const uint16_t percentage = powerManager.getBatteryPercentage();
      // width of icon + spacing + text for layout purposes
      batteryWidth +=
          batteryPercentSpacing + renderer.getTextWidth(SMALL_FONT_ID, (std::to_string(percentage) + "%").c_str());
    }

    leftClusterWidth += batteryWidth;
  }

  // Draw Clock (any board whose RTC probe succeeded)
  if (sb.showsClock() && halClock.hasTime()) {
    char timeBuf[9];
    if (halClock.formatTime(timeBuf, sizeof(timeBuf), sb.clock12h)) {
      int clockTextWidth = renderer.getTextWidth(SMALL_FONT_ID, timeBuf);
      int clockX = 0;
      // Position to the left or right of the progress text (with a small gap)
      if (sb.clockMode == CrossPointSettings::STATUS_BAR_CLOCK_LEFT) {
        clockX = leftClusterX + leftClusterWidth + (leftClusterWidth > 0 ? 10 : 0);
        leftClusterWidth += clockTextWidth + 10;
      } else if (sb.clockMode == CrossPointSettings::STATUS_BAR_CLOCK_RIGHT) {
        clockX = rightClusterX - rightClusterWidth - (rightClusterWidth > 0 ? 10 : 0) - clockTextWidth;
        rightClusterWidth += clockTextWidth + 10;
      }
      renderer.drawText(SMALL_FONT_ID, clockX, textY, timeBuf);
    }
  }

  // Draw Bookmark
  if (showStatusBarTextLane && isPageBookmarked) {
    const int bookmarkGap = leftClusterWidth > 0 ? bookmarkStatusIconGap : 0;
    const int bookmarkX = leftClusterX + leftClusterWidth + bookmarkGap;
    const int bookmarkY = textY + 5;
    drawBookmarkStatusIcon(renderer, bookmarkX, bookmarkY);
    leftClusterWidth += bookmarkStatusIconWidth + bookmarkGap;
  }

  // Draw Title
  if (!title.empty()) {
    textY -= textYOffset;
    // Centered chapter title text
    // Page width minus existing content with 30px padding on each side
    const int rendererableScreenWidth =
        renderer.getScreenWidth() - (metrics.statusBarHorizontalMargin * 2) - orientedMarginLeft - orientedMarginRight;

    const int titleMarginLeft = leftClusterWidth + 30;
    const int titleMarginRight = rightClusterWidth + 30;

    // Attempt to center title on the screen, but if title is too wide then later we will center it within the
    // available space.
    int titleMarginLeftAdjusted = std::max(titleMarginLeft, titleMarginRight);
    int availableTitleSpace = rendererableScreenWidth - 2 * titleMarginLeftAdjusted;

    int titleWidth;
    titleWidth = renderer.getTextWidth(SMALL_FONT_ID, title.c_str());
    if (titleWidth > availableTitleSpace) {
      // Not enough space to center on the screen, center it within the remaining space instead
      availableTitleSpace = rendererableScreenWidth - titleMarginLeft - titleMarginRight;
      titleMarginLeftAdjusted = titleMarginLeft;
    }
    if (titleWidth > availableTitleSpace) {
      title = renderer.truncatedText(SMALL_FONT_ID, title.c_str(), availableTitleSpace);
      titleWidth = renderer.getTextWidth(SMALL_FONT_ID, title.c_str());
    }

    renderer.drawText(SMALL_FONT_ID,
                      titleMarginLeftAdjusted + metrics.statusBarHorizontalMargin + orientedMarginLeft +
                          (availableTitleSpace - titleWidth) / 2,
                      textY, title.c_str());
  }
}

void BaseTheme::drawHelpText(const GfxRenderer& renderer, Rect rect, const char* label) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  auto truncatedLabel =
      renderer.truncatedText(SMALL_FONT_ID, label, rect.width - metrics.contentSidePadding * 2, EpdFontFamily::REGULAR);
  renderer.drawCenteredText(SMALL_FONT_ID, rect.y, truncatedLabel.c_str());
}

void BaseTheme::drawTextField(const GfxRenderer& renderer, Rect rect, const int textWidth, bool cursorMode,
                              int contentStartX, int contentWidth) const {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int lineHeight = renderer.getLineHeight(UI_12_FONT_ID);
  const int lineY = rect.y + rect.height + lineHeight + metrics.verticalSpacing;
  const int thickness = cursorMode ? metrics.textFieldCursorThickness : metrics.textFieldNormalThickness;
  if (contentWidth > 0) {
    renderer.drawLine(rect.x + contentStartX, lineY,
                      rect.x + contentStartX + contentWidth + metrics.textFieldLineEndOffset, lineY, thickness, true);
  } else {
    const int lineW = textWidth + metrics.textFieldHorizontalPadding * 2;
    const int lineStart = rect.x + (rect.width - lineW) / 2;
    renderer.drawLine(lineStart, lineY, lineStart + lineW + metrics.textFieldLineEndOffset, lineY, thickness, true);
  }
}

int BaseTheme::selectionHandleSize() { return std::max(24, UITheme::getInstance().getMetrics().verticalSpacing * 2); }

void BaseTheme::drawSelectionHandle(const GfxRenderer& renderer, const Rect rect, const HandleCorner corner) {
  constexpr int border = 2;
  const int radius = rect.width / 2;
  const bool right = corner == HandleCorner::TopRight || corner == HandleCorner::BottomRight;
  const bool bottom = corner == HandleCorner::BottomLeft || corner == HandleCorner::BottomRight;
  // Outline: the disc plus the square corner, in black; then the same shape inset by the border
  // in white, so the point stays outlined too.
  renderer.fillRoundedRect(rect.x, rect.y, rect.width, rect.height, radius, Color::Black);
  renderer.fillRect(right ? rect.x + radius : rect.x, bottom ? rect.y + radius : rect.y, radius, radius, true);
  renderer.fillRoundedRect(rect.x + border, rect.y + border, rect.width - 2 * border, rect.height - 2 * border,
                           radius - border, Color::White);
  renderer.fillRect(right ? rect.x + radius : rect.x + border, bottom ? rect.y + radius : rect.y + border,
                    radius - border, radius - border, false);
}

namespace {
const char* selectionActionLabel(const int kind) {
  constexpr StrId ids[BaseTheme::SELECTION_ACTION_COUNT] = {StrId::STR_SELECTION_DEFINE, StrId::STR_TRANSLATE,
                                                            StrId::STR_CLIP, StrId::STR_SELECTION_SAVE};
  return I18n::getInstance().get(ids[kind]);
}
}  // namespace

BaseTheme::SelectionActions BaseTheme::selectionActions(const bool translate) {
  SelectionActions actions;
  for (uint8_t kind = 0; kind < SELECTION_ACTION_COUNT; ++kind) {
    if (kind == SELECTION_ACTION_TRANSLATE && !translate) continue;
    actions.kinds[actions.count++] = kind;
  }
  return actions;
}

BaseTheme::SelectionActionWidths BaseTheme::selectionActionWidths(const GfxRenderer& renderer,
                                                                  const SelectionActions& actions) {
  SelectionActionWidths widths{};
  for (int i = 0; i < actions.count; ++i) {
    widths[i] = std::max(renderer.getTextWidth(SELECTION_ACTION_FONT_ID, selectionActionLabel(actions.kinds[i])),
                         SELECTION_ACTION_ICON_PX);
  }
  return widths;
}

// One card, up to four actions, each an outline icon over its label (the stock reader's selection
// bar). Hit areas are selectionGeometry::button() over the same widths.
void BaseTheme::drawSelectionActions(const GfxRenderer& renderer, const Rect rect, const SelectionActions& actions,
                                     const int anchorX, const bool pointUp) {
  const int font = SELECTION_ACTION_FONT_ID;
  const freeink::Icon* icons[SELECTION_ACTION_COUNT] = {&icon_clip_lookup_32, &icon_clip_translate_32,
                                                        &icon_clip_clip_32, &icon_clip_bookmark_32};
  renderer.fillRoundedRect(rect.x, rect.y, rect.width, rect.height, SELECTION_ACTION_RADIUS_PX, Color::White);
  renderer.drawRoundedRect(rect.x, rect.y, rect.width, rect.height, SELECTION_ACTION_LINE_PX,
                           SELECTION_ACTION_RADIUS_PX, true);
  // Generated icons are not pre-rotated (drawIcon expects the old blit layout); the FreeInkUI
  // target draws them orientation-correct.
  freeink::ui::GfxRendererTarget target = makeUiTarget(renderer);
  const SelectionActionWidths widths = selectionActionWidths(renderer, actions);
  for (int i = 0; i < actions.count; ++i) {
    const Rect slot = selectionGeometry::slot(rect, widths, actions.count, SELECTION_ACTION_SLOT_GAP_PX, i);
    const int iconX = slot.x + (slot.width - SELECTION_ACTION_ICON_PX) / 2;
    const int iconY = rect.y + SELECTION_ACTION_VPAD_PX;
    target.bitmap(freeink::ui::Rect{static_cast<int16_t>(iconX), static_cast<int16_t>(iconY),
                                    static_cast<int16_t>(SELECTION_ACTION_ICON_PX),
                                    static_cast<int16_t>(SELECTION_ACTION_ICON_PX)},
                  freeink::ui::bitmapFromIcon(*icons[actions.kinds[i]]), freeink::ui::BitmapMode::Center);
    const char* label = selectionActionLabel(actions.kinds[i]);
    const int labelWidth = renderer.getTextWidth(font, label);
    renderer.drawText(font, slot.x + (slot.width - labelWidth) / 2,
                      iconY + SELECTION_ACTION_ICON_PX + SELECTION_ACTION_GAP_PX, label);
  }
  if (anchorX < 0) return;
  // Pointer: a white triangle on the bottom edge (top edge when the bar sits below the text),
  // outlined like the card, its base opening the border so bubble and tail read as one shape.
  constexpr int tail = SELECTION_ACTION_TAIL_PX;
  const int cx = std::clamp(anchorX, rect.x + SELECTION_ACTION_RADIUS_PX + tail,
                            rect.x + rect.width - SELECTION_ACTION_RADIUS_PX - tail - 1);
  const int baseY = pointUp ? rect.y + SELECTION_ACTION_LINE_PX - 1 : rect.y + rect.height - SELECTION_ACTION_LINE_PX;
  const int dir = pointUp ? -1 : 1;
  for (int dy = 0; dy <= tail; ++dy) {
    const int half = tail - dy;
    renderer.drawLine(cx - half, baseY + dir * dy, cx + half, baseY + dir * dy, false);
  }
  renderer.drawLine(cx - tail, baseY, cx, baseY + dir * tail, SELECTION_ACTION_LINE_PX, true);
  renderer.drawLine(cx + tail, baseY, cx, baseY + dir * tail, SELECTION_ACTION_LINE_PX, true);
}
