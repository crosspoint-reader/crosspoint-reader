#include "EpubReaderFootnoteSelectActivity.h"

#include <GfxRenderer.h>
#include <I18n.h>
#include <Logging.h>

#include <algorithm>

#include "CrossPointSettings.h"
#include "EpubReaderUtils.h"
#include "HapticFeedback.h"
#include "MappedInputManager.h"
#include "clippings/SelectionGeometry.h"
#include "components/UITheme.h"

namespace {
constexpr unsigned long WORD_REPEAT_START_MS = 500;
constexpr unsigned long WORD_REPEAT_INTERVAL_MS = 500;
}  // namespace

void EpubReaderFootnoteSelectActivity::onEnter() {
  Activity::onEnter();
  snapshot = makeUniqueNoThrow<uint8_t[]>(SNAPSHOT_CAPACITY);
  if (!snapshot) {
    LOG_ERR("FNS", "OOM: %zu byte highlight snapshot", SNAPSHOT_CAPACITY);
  }
  cursorActive = !mappedInput.hasTouch();
  buildFootnoteLinks();
  requestUpdate();
}

void EpubReaderFootnoteSelectActivity::buildFootnoteLinks() {
  footnoteLinks.clear();
  footnoteLinks.reserve(page->footnotes.size());

  // Match each footnote entry to its PageLink on this page. Footnote links
  // and footnote entries share the same href, so we can cross-reference them.
  for (const auto& footnote : page->footnotes) {
    const auto link = std::find_if(page->links.begin(), page->links.end(), [&footnote](const PageLink& candidate) {
      return strcmp(candidate.href, footnote.href) == 0;
    });
    if (link != page->links.end()) {
      footnoteLinks.push_back({&*link, &footnote});
    }
  }
}

void EpubReaderFootnoteSelectActivity::performJump(const char* href) {
  if (!href || href[0] == '\0') return;
  ActivityResult result;
  result.data = FootnoteResult{href};
  setResult(std::move(result));
  finish();
}

void EpubReaderFootnoteSelectActivity::drawHints() const {
  const auto labels = mappedInput.mapDirectionalLabels(tr(STR_BACK), tr(STR_OPEN), tr(STR_DIR_LEFT), tr(STR_DIR_RIGHT),
                                                       tr(STR_DIR_UP), tr(STR_DIR_DOWN));
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
}

void EpubReaderFootnoteSelectActivity::loop() {
  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    ActivityResult result;
    result.isCancelled = true;
    setResult(std::move(result));
    finish();
    return;
  }

  if (mappedInput.hasTouch() && page && !page->links.empty()) {
    int touchX = 0;
    int touchY = 0;
    if (mappedInput.wasScreenTapped(touchX, touchY)) {
      const auto* link =
          EpubReaderUtils::linkAtPoint(page->links, touchX, touchY, marginLeft + shiftX, marginTop + shiftY);
      if (link) {
        haptic_feedback::touchAction();
        performJump(link->href);
        return;
      }
    }
  }

  if ((mappedInput.wasReleased(MappedInputManager::Button::Confirm) || mappedInput.wasPowerSingleClick()) &&
      !footnoteLinks.empty()) {
    performJump(footnoteLinks[selected].footnote->href);
    return;
  }

  if (footnoteLinks.empty()) return;

  const bool hasNext = selected + 1 < static_cast<int>(footnoteLinks.size());
  const unsigned long now = millis();
  const bool repeat =
      mappedInput.getHeldTime() >= WORD_REPEAT_START_MS && now - lastHorizontalMoveTime >= WORD_REPEAT_INTERVAL_MS;
  const bool moveLeft = mappedInput.wasPressed(MappedInputManager::Button::ScreenLeft) ||
                        (repeat && mappedInput.isPressed(MappedInputManager::Button::ScreenLeft));
  const bool moveRight = mappedInput.wasPressed(MappedInputManager::Button::ScreenRight) ||
                         (repeat && mappedInput.isPressed(MappedInputManager::Button::ScreenRight));
  const bool movePrev = moveLeft || mappedInput.wasPressed(MappedInputManager::Button::ScreenUp);
  const bool moveNext = moveRight || mappedInput.wasPressed(MappedInputManager::Button::ScreenDown);
  if (movePrev || moveNext) {
    bool needsUpdate = false;
    {
      RenderLock lock;
      if (!cursorActive) {
        cursorActive = true;
        if (moveLeft || moveRight) lastHorizontalMoveTime = now;
        needsUpdate = true;
      } else if (movePrev && selected > 0) {
        selected--;
        if (moveLeft) lastHorizontalMoveTime = now;
        needsUpdate = true;
      } else if (moveNext && hasNext) {
        selected++;
        if (moveRight) lastHorizontalMoveTime = now;
        needsUpdate = true;
      }
    }
    if (needsUpdate) requestUpdate();
  }
}

bool EpubReaderFootnoteSelectActivity::keepSelectionVisible() {
  int x = 0;
  int y = 0;
  if (cursorActive && !footnoteLinks.empty()) {
    constexpr int FRAME = 2;
    const PageLink& link = *footnoteLinks[selected].link;
    const Rect safe = UITheme::getInstance().getScreenSafeArea(renderer, true, false);
    x = selectionGeometry::keepVisible(link.x + marginLeft - FRAME, link.width + 2 * FRAME, safe.x, safe.width);
    y = selectionGeometry::keepVisible(link.y + marginTop - FRAME, link.height + 2 * FRAME, safe.y, safe.height);
  }
  const bool moved = x != shiftX || y != shiftY;
  shiftX = x;
  shiftY = y;
  return moved;
}

void EpubReaderFootnoteSelectActivity::drawLinkHighlight(const PageLink& link) const {
  const int x = link.x + marginLeft + shiftX;
  const int y = link.y + marginTop + shiftY;
  renderer.fillRectDither(x, y, link.width, link.height, Color::LightGray, GfxRenderer::DitherMode::PreserveInk);
  renderer.drawRect(x - 2, y - 2, link.width + 4, link.height + 4, true);
}

bool EpubReaderFootnoteSelectActivity::drawHighlightWithSnapshot() {
  if (footnoteLinks.empty()) return false;
  const PageLink* link = footnoteLinks[selected].link;

  const int x = link->x + marginLeft + shiftX;
  const int y = link->y + marginTop + shiftY;
  int hx = x - 2;
  int hy = y - 2;
  int hw = link->width + 4;
  int hh = link->height + 4;

  if (hx < 0) {
    hw += hx;
    hx = 0;
  }
  if (hy < 0) {
    hh += hy;
    hy = 0;
  }

  bool saved = false;
  if (snapshot && hw > 0 && hh > 0) {
    saved = renderer.readFramebufferRegion(hx, hy, hw, hh, snapshot.get(), SNAPSHOT_CAPACITY) > 0;
  }
  snapshotX = static_cast<int16_t>(hx);
  snapshotY = static_cast<int16_t>(hy);
  snapshotW = static_cast<int16_t>(hw);
  snapshotH = static_cast<int16_t>(hh);
  snapshotIdx = saved ? selected : -1;

  drawLinkHighlight(*link);
  return saved;
}

void EpubReaderFootnoteSelectActivity::render(RenderLock&&) {
  // Differential fast path: only the highlight moved and the framebuffer still
  // holds a clean page. Not in a gray frame: the snapshot has no gray levels.
  const bool pageMoved = keepSelectionVisible();
  if (!pageMoved && cursorActive && !renderer.grayFrameActive() && snapshotIdx >= 0 && !footnoteLinks.empty() &&
      selected != snapshotIdx) {
    renderer.writeFramebufferRegion(snapshotX, snapshotY, snapshotW, snapshotH, snapshot.get());
    if (drawHighlightWithSnapshot()) {
      drawHints();
      renderer.displayBuffer(HalDisplay::FAST_REFRESH);
      return;
    }
    // Snapshot failed — fall through to a full repaint.
  }

  renderer.clearScreen();

  // Render the page underneath
  if (page) {
    EpubReaderUtils::renderPage(renderer, *page, SETTINGS.getReaderFontId(), marginLeft + shiftX, marginTop + shiftY);
  }

  if (cursorActive) {
    if (!footnoteLinks.empty()) {
      drawHighlightWithSnapshot();
    }
  } else if (page) {
    for (const auto& link : page->links) {
      drawLinkHighlight(link);
    }
  }

  drawHints();

  renderer.displayBuffer(HalDisplay::FAST_REFRESH);
}
