#include "QrDisplayActivity.h"

#include <GfxRenderer.h>
#include <I18n.h>

#include <cstdio>
#include <string_view>

#include "MappedInputManager.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "util/QrUtils.h"

namespace {

constexpr int TOUCH_BAR_HEIGHT = 40;
constexpr int TOUCH_BAR_GAP = 8;

bool rectContains(const Rect& rect, const int x, const int y) {
  return rect.width > 0 && rect.height > 0 && x >= rect.x && x < rect.x + rect.width && y >= rect.y &&
         y < rect.y + rect.height;
}

void drawBarButton(const GfxRenderer& renderer, const Rect& rect, const char* label, const bool enabled = true) {
  if (!enabled || rect.width <= 0 || rect.height <= 0 || !label || !*label) return;
  const auto& metrics = UITheme::getInstance().getMetrics();
  renderer.fillRoundedRect(rect.x, rect.y, rect.width, rect.height, metrics.controlRadius, Color::White);
  renderer.drawRoundedRect(rect.x, rect.y, rect.width, rect.height, 1, metrics.controlRadius, true);
  UITheme::drawCenteredWrappedText(renderer, rect, UI_10_FONT_ID, label, 1, true, EpdFontFamily::REGULAR,
                                   UITheme::TextVerticalAlignment::CENTER);
}

}  // namespace

QrDisplayActivity::TouchBar QrDisplayActivity::touchBarLayout() const {
  TouchBar bar;
  if (!mappedInput.hasTouch() || chunks.size() <= 1) return bar;

  const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, false, false);
  const int barX = safe.x + 16;
  const int barW = safe.width - 32;
  const int barY = safe.y + safe.height - TOUCH_BAR_HEIGHT - 8;
  if (barW <= 0 || barY <= safe.y) return bar;

  const int thirdW = (barW - 2 * TOUCH_BAR_GAP) / 3;
  const int lastW = barW - 2 * thirdW - 2 * TOUCH_BAR_GAP;
  bar.visible = true;
  bar.prev = Rect{barX, barY, thirdW, TOUCH_BAR_HEIGHT};
  bar.done = Rect{barX + thirdW + TOUCH_BAR_GAP, barY, thirdW, TOUCH_BAR_HEIGHT};
  bar.next = Rect{barX + 2 * (thirdW + TOUCH_BAR_GAP), barY, lastW, TOUCH_BAR_HEIGHT};
  return bar;
}

void QrDisplayActivity::onEnter() {
  Activity::onEnter();
  chunks = QrEncoding::splitChunks(textPayload);
  chunkIndex = 0;
  requestUpdate();
}

void QrDisplayActivity::onExit() {
  chunks.clear();
  chunks.shrink_to_fit();
  Activity::onExit();
}

void QrDisplayActivity::loop() {
  if (mappedInput.wasReleased(MappedInputManager::Button::Back) ||
      mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    finish();
    return;
  }

  const bool nextPressed = mappedInput.wasReleased(MappedInputManager::Button::PageForward) ||
                           mappedInput.wasReleased(MappedInputManager::Button::Down) ||
                           mappedInput.wasReleased(MappedInputManager::Button::Right);
  const bool prevPressed = mappedInput.wasReleased(MappedInputManager::Button::PageBack) ||
                           mappedInput.wasReleased(MappedInputManager::Button::Up) ||
                           mappedInput.wasReleased(MappedInputManager::Button::Left);

  if (nextPressed) {
    if (chunkIndex + 1 < chunks.size()) {
      ++chunkIndex;
      requestUpdate();
    }
    return;
  }
  if (prevPressed) {
    if (chunkIndex > 0) {
      --chunkIndex;
      requestUpdate();
    }
    return;
  }

  int x = 0;
  int y = 0;
  if (!mappedInput.wasScreenTapped(x, y)) return;

  const TouchBar bar = touchBarLayout();
  if (!bar.visible) {
    finish();
    return;
  }

  const Rect header = UITheme::getInstance().getHeaderRect(renderer, false, false);
  if (y < header.y + header.height) {
    finish();
    return;
  }

  if (rectContains(bar.prev, x, y)) {
    if (chunkIndex > 0) {
      --chunkIndex;
      requestUpdate();
    }
    return;
  }
  if (rectContains(bar.done, x, y)) {
    finish();
    return;
  }
  if (rectContains(bar.next, x, y)) {
    if (chunkIndex + 1 < chunks.size()) {
      ++chunkIndex;
      requestUpdate();
    }
    return;
  }

  if (y < bar.prev.y) {
    const int third = renderer.getScreenWidth() / 3;
    if (x < third && chunkIndex > 0) {
      --chunkIndex;
      requestUpdate();
    } else if (x >= third * 2 && chunkIndex + 1 < chunks.size()) {
      ++chunkIndex;
      requestUpdate();
    }
  }
}

void QrDisplayActivity::render(RenderLock&&) {
  renderer.clearScreen();
  const auto& metrics = UITheme::getInstance().getMetrics();
  const TouchBar bar = touchBarLayout();
  const bool showFrontHints = !bar.visible;
  const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, showFrontHints, false);
  const Rect header = UITheme::getInstance().getHeaderRect(renderer, showFrontHints, false);

  char subtitle[24] = "";
  if (chunks.size() > 1) {
    std::snprintf(subtitle, sizeof(subtitle), "%u / %u", static_cast<unsigned>(chunkIndex + 1),
                  static_cast<unsigned>(chunks.size()));
  }
  GUI.drawHeader(renderer, header, tr(STR_DISPLAY_QR), subtitle[0] ? subtitle : nullptr);

  const int topY = header.y + header.height + metrics.verticalSpacing;
  const int bottomY = bar.visible ? (bar.prev.y - metrics.verticalSpacing) : (safe.y + safe.height - 12);
  const int availW = safe.width - 24;
  const int availH = bottomY - topY;

  if (availW > 0 && availH > 0 && chunkIndex < chunks.size()) {
    const auto& span = chunks[chunkIndex];
    const std::string_view activeChunk = std::string_view(textPayload).substr(span.offset, span.length);
    const Rect qrBounds(safe.x + 12, topY, availW, availH);
    QrUtils::drawQrCode(renderer, qrBounds, activeChunk);
  }

  if (bar.visible) {
    drawBarButton(renderer, bar.prev, "<", chunkIndex > 0);
    drawBarButton(renderer, bar.done, tr(STR_DONE));
    drawBarButton(renderer, bar.next, ">", chunkIndex + 1 < chunks.size());
  } else {
    const char* prevHint = (chunks.size() > 1 && chunkIndex > 0) ? "<" : "";
    const char* nextHint = (chunks.size() > 1 && chunkIndex + 1 < chunks.size()) ? ">" : "";
    const auto labels = mappedInput.mapLabels(tr(STR_BACK), "", prevHint, nextHint);
    GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  }

  renderer.displayBuffer(HalDisplay::HALF_REFRESH);
}
