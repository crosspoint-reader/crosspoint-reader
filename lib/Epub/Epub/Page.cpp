#include "Page.h"

#include <GfxRenderer.h>
#include <Logging.h>
#include <Memory.h>
#include <Serialization.h>
#include <Utf8.h>

namespace {

template <typename Predicate>
void renderFilteredPageElements(const std::vector<std::unique_ptr<PageElement>>& elements, GfxRenderer& renderer,
                                const int fontId, const int xOffset, const int yOffset, Predicate&& predicate) {
  for (const auto& element : elements) {
    if (predicate(*element)) {
      element->render(renderer, fontId, xOffset, yOffset);
    }
  }
}

bool isBorderBox(const PageElement& element) { return element.getTag() == TAG_PageBorderBox; }

void renderBoxBackgrounds(const std::vector<std::unique_ptr<PageElement>>& elements, GfxRenderer& renderer,
                          const int xOffset, const int yOffset) {
  for (const auto& element : elements) {
    if (isBorderBox(*element)) {
      static_cast<const PageBorderBox&>(*element).renderBackground(renderer, xOffset, yOffset);
    }
  }
}

constexpr int GUIDELINE_MAX_GAP = 8;

// Draws one border edge as a strip along a box side.
void drawBorderEdge(const GfxRenderer& renderer, const int x, const int y, const int length, const CssBorderSide& side,
                    const bool horizontal) {
  const int thickness = side.width;
  const auto strip = [&](const int offset, const int along, const int span, const int depth) {
    if (horizontal) {
      renderer.fillRect(x + along, y + offset, span, depth, true);
    } else {
      renderer.fillRect(x + offset, y + along, depth, span, true);
    }
  };
  switch (side.style) {
    case CssBorderStyle::Double:
      if (thickness >= 3) {
        const int line = std::max(1, thickness / 3);
        strip(0, 0, length, line);
        strip(thickness - line, 0, length, line);
        return;
      }
      break;
    case CssBorderStyle::Dotted:
    case CssBorderStyle::Dashed: {
      const int dash = side.style == CssBorderStyle::Dotted ? thickness : std::max(3, thickness * 3);
      const int gap = side.style == CssBorderStyle::Dotted ? std::max(2, thickness) : std::max(2, thickness * 2);
      for (int along = 0; along < length; along += dash + gap)
        strip(0, along, std::min(dash, length - along), thickness);
      return;
    }
    default:
      break;
  }
  strip(0, 0, length, thickness);
}

}  // namespace

void PageLine::render(GfxRenderer& renderer, const int fontId, const int xOffset, const int yOffset) {
  block->render(renderer, fontId, xPos + xOffset, yPos + yOffset);
}

bool PageLine::serialize(HalFile& file) {
  serialization::writePod(file, xPos);
  serialization::writePod(file, yPos);

  // serialize TextBlock pointed to by PageLine
  return block->serialize(file);
}

std::unique_ptr<PageLine> PageLine::deserialize(HalFile& file) {
  int16_t xPos;
  int16_t yPos;
  serialization::readPod(file, xPos);
  serialization::readPod(file, yPos);

  auto tb = TextBlock::deserialize(file);
  if (!tb) {
    LOG_ERR("PGE", "Deserialization failed: null TextBlock");
    return nullptr;
  }

  auto line = makeUniqueNoThrow<PageLine>(std::move(tb), xPos, yPos);
  if (!line) {
    LOG_ERR("PGE", "Deserialization failed: could not allocate PageLine");
    return nullptr;
  }
  return line;
}

void PageImage::render(GfxRenderer& renderer, const int fontId, const int xOffset, const int yOffset) {
  // Images don't use fontId or text rendering
  imageBlock->render(renderer, xPos + xOffset, yPos + yOffset);
}

void PageImage::renderPlaceholder(GfxRenderer& renderer, const int xOffset, const int yOffset) const {
  imageBlock->renderPlaceholder(renderer, xPos + xOffset, yPos + yOffset);
}

bool PageImage::serialize(HalFile& file) {
  serialization::writePod(file, xPos);
  serialization::writePod(file, yPos);

  // serialize ImageBlock
  return imageBlock->serialize(file);
}

std::unique_ptr<PageImage> PageImage::deserialize(HalFile& file) {
  int16_t xPos;
  int16_t yPos;
  serialization::readPod(file, xPos);
  serialization::readPod(file, yPos);

  auto ib = ImageBlock::deserialize(file);
  if (!ib) {
    LOG_ERR("PGE", "Deserialization failed: null ImageBlock");
    return nullptr;
  }
  auto image = makeUniqueNoThrow<PageImage>(std::move(ib), xPos, yPos);
  if (!image) {
    LOG_ERR("PGE", "Deserialization failed: could not allocate PageImage");
    return nullptr;
  }
  return image;
}

void PageHorizontalRule::render(GfxRenderer& renderer, const int fontId, const int xOffset, const int yOffset) {
  (void)fontId;
  if (width == 0 || thickness == 0) {
    return;
  }

  renderer.drawLine(xPos + xOffset, yPos + yOffset, xPos + xOffset + width - 1, yPos + yOffset, thickness, true);
}

bool PageHorizontalRule::serialize(HalFile& file) {
  serialization::writePod(file, xPos);
  serialization::writePod(file, yPos);
  serialization::writePod(file, width);
  serialization::writePod(file, thickness);
  return true;
}

std::unique_ptr<PageHorizontalRule> PageHorizontalRule::deserialize(HalFile& file) {
  int16_t xPos = 0;
  int16_t yPos = 0;
  uint16_t width = 0;
  uint8_t thickness = 0;
  serialization::readPod(file, xPos);
  serialization::readPod(file, yPos);
  serialization::readPod(file, width);
  serialization::readPod(file, thickness);

  if (width == 0 || thickness == 0) {
    LOG_ERR("PGE", "Deserialization failed: invalid horizontal rule metadata (width=%u thickness=%u)", width,
            thickness);
    return nullptr;
  }

  auto rule = makeUniqueNoThrow<PageHorizontalRule>(width, thickness, xPos, yPos);
  if (!rule) {
    LOG_ERR("PGE", "Deserialization failed: could not allocate PageHorizontalRule");
    return nullptr;
  }
  return rule;
}

PageDropCap::PageDropCap(const int32_t fontId, const uint16_t scale256, const EpdFontFamily::Style style,
                         const char* utf8, const int16_t xPos, const int16_t yPos)
    : PageElement(xPos, yPos), fontId(fontId), scale256(scale256), style(style) {
  strncpy(text, utf8, MAX_TEXT_BYTES);
}

void PageDropCap::inkBounds(const GfxRenderer& renderer, const int sectionFontId, const int yOffset, int& top,
                            int& bottom) const {
  const int drawFontId = renderer.ensureFontLoaded(fontId) ? fontId : sectionFontId;
  const int baseline = yPos + yOffset;
  top = baseline;
  bottom = baseline;
  bool hasUnmeasuredGlyph = false;
  const auto* cursor = reinterpret_cast<const unsigned char*>(text);
  while (const uint32_t cp = utf8NextCodepoint(&cursor)) {
    int32_t advanceFP = 0;
    int glyphTop = 0;
    int glyphHeight = 0;
    int glyphLeft = 0;
    int glyphWidth = 0;
    if (!renderer.getCodepointMetrics(drawFontId, cp, style, advanceFP, glyphTop, glyphHeight, glyphLeft, glyphWidth)) {
      hasUnmeasuredGlyph = true;
      continue;
    }
    const int scaledTop = glyphTop * scale256 / 256;
    const int scaledHeight = (glyphHeight * scale256 + 255) / 256;
    top = std::min(top, baseline - scaledTop - 1);
    bottom = std::max(bottom, baseline - scaledTop + scaledHeight + 1);
  }

  if (hasUnmeasuredGlyph || top == baseline) {
    const int ascent = renderer.getFontAscenderSize(drawFontId);
    const int scaledAscent = (ascent * scale256 + 255) / 256;
    top = std::min(top, baseline - scaledAscent - 1);
    bottom = std::max(bottom, baseline + 1);
  }
}

bool PageDropCap::horizontalInkBounds(const GfxRenderer& renderer, const int sectionFontId, const int xOffset,
                                      int& left, int& right) const {
  const int drawFontId = renderer.ensureFontLoaded(fontId) ? fontId : sectionFontId;
  int penX = xPos + xOffset;
  left = penX;
  right = penX;
  bool hasGlyph = false;
  const auto* cursor = reinterpret_cast<const unsigned char*>(text);
  while (const uint32_t cp = utf8NextCodepoint(&cursor)) {
    int32_t advanceFP = 0;
    int glyphTop = 0;
    int glyphHeight = 0;
    int glyphLeft = 0;
    int glyphWidth = 0;
    if (!renderer.getCodepointMetrics(drawFontId, cp, style, advanceFP, glyphTop, glyphHeight, glyphLeft, glyphWidth)) {
      return false;
    }

    if (glyphWidth > 0 && glyphHeight > 0) {
      const int scaledLeft = penX + glyphLeft * scale256 / 256;
      const int scaledRight = scaledLeft + (glyphWidth * scale256 + 255) / 256;
      if (!hasGlyph) {
        left = scaledLeft;
        right = scaledRight;
        hasGlyph = true;
      } else {
        left = std::min(left, scaledLeft);
        right = std::max(right, scaledRight);
      }
    }
    penX += fp4::toPixel(advanceFP * scale256 / 256);
  }
  return hasGlyph;
}

void PageDropCap::render(GfxRenderer& renderer, const int sectionFontId, const int xOffset, const int yOffset) {
  // A sized variant that can no longer be loaded draws from the section font instead.
  const int drawFontId = renderer.ensureFontLoaded(fontId) ? fontId : sectionFontId;
  int x = xPos + xOffset;
  const auto* cursor = reinterpret_cast<const unsigned char*>(text);
  while (const uint32_t cp = utf8NextCodepoint(&cursor)) {
    x += renderer.drawScaledCodepoint(drawFontId, cp, style, x, yPos + yOffset, scale256);
  }
}

bool PageDropCap::serialize(HalFile& file) {
  serialization::writePod(file, xPos);
  serialization::writePod(file, yPos);
  serialization::writePod(file, fontId);
  serialization::writePod(file, scale256);
  serialization::writePod(file, static_cast<uint8_t>(style));
  const auto length = static_cast<uint8_t>(strnlen(text, MAX_TEXT_BYTES));
  serialization::writePod(file, length);
  return file.write(text, length) == length;
}

std::unique_ptr<PageDropCap> PageDropCap::deserialize(HalFile& file) {
  int16_t xPos = 0;
  int16_t yPos = 0;
  int32_t fontId = 0;
  uint16_t scale256 = 0;
  uint8_t style = 0;
  uint8_t length = 0;
  serialization::readPod(file, xPos);
  serialization::readPod(file, yPos);
  serialization::readPod(file, fontId);
  serialization::readPod(file, scale256);
  serialization::readPod(file, style);
  serialization::readPod(file, length);
  char text[MAX_TEXT_BYTES + 1] = {};
  if (length == 0 || length > MAX_TEXT_BYTES || scale256 == 0 || file.read(text, length) != length) {
    LOG_ERR("PGE", "Deserialization failed: invalid drop cap");
    return nullptr;
  }
  auto dropCap =
      makeUniqueNoThrow<PageDropCap>(fontId, scale256, static_cast<EpdFontFamily::Style>(style), text, xPos, yPos);
  if (!dropCap) LOG_ERR("PGE", "Deserialization failed: could not allocate PageDropCap");
  return dropCap;
}

void PageBorderBox::renderBackground(GfxRenderer& renderer, const int xOffset, const int yOffset) const {
  // The B/W base already contains the fill when grayscale is an overlay.
  if (shaded && (renderer.getRenderMode() == GfxRenderer::BW || renderer.grayPlanesAreAbsolute())) {
    renderer.fillRectDither(xPos + xOffset, yPos + yOffset, width, height, Color::LightGray);
  }
}

void PageBorderBox::render(GfxRenderer& renderer, const int, const int xOffset, const int yOffset) {
  const int x = xPos + xOffset;
  const int y = yPos + yOffset;
  const CssBorderSide& top = sides[0];
  const CssBorderSide& right = sides[1];
  const CssBorderSide& bottom = sides[2];
  const CssBorderSide& left = sides[3];
  if (top.visible()) drawBorderEdge(renderer, x, y, width, top, true);
  if (bottom.visible()) drawBorderEdge(renderer, x, y + height - bottom.width, width, bottom, true);
  if (left.visible()) drawBorderEdge(renderer, x, y, height, left, false);
  if (right.visible()) drawBorderEdge(renderer, x + width - right.width, y, height, right, false);
}

bool PageBorderBox::serialize(HalFile& file) {
  serialization::writePod(file, xPos);
  serialization::writePod(file, yPos);
  serialization::writePod(file, width);
  serialization::writePod(file, height);
  for (const CssBorderSide& side : sides) {
    serialization::writePod(file, side.width);
    serialization::writePod(file, static_cast<uint8_t>(side.style));
  }
  serialization::writePod(file, shaded);
  return true;
}

std::unique_ptr<PageBorderBox> PageBorderBox::deserialize(HalFile& file) {
  int16_t xPos = 0;
  int16_t yPos = 0;
  uint16_t width = 0;
  uint16_t height = 0;
  CssBorderSide sides[4];
  bool shaded = false;
  serialization::readPod(file, xPos);
  serialization::readPod(file, yPos);
  serialization::readPod(file, width);
  serialization::readPod(file, height);
  for (CssBorderSide& side : sides) {
    uint8_t style = 0;
    serialization::readPod(file, side.width);
    serialization::readPod(file, style);
    if (style > static_cast<uint8_t>(CssBorderStyle::Dashed)) {
      LOG_ERR("PGE", "Deserialization failed: invalid border style %u", style);
      return nullptr;
    }
    side.style = static_cast<CssBorderStyle>(style);
  }
  serialization::readPod(file, shaded);
  if (width == 0 || height == 0) {
    LOG_ERR("PGE", "Deserialization failed: empty border box");
    return nullptr;
  }
  auto box = makeUniqueNoThrow<PageBorderBox>(width, height, sides, shaded, xPos, yPos);
  if (!box) LOG_ERR("PGE", "Deserialization failed: could not allocate PageBorderBox");
  return box;
}

// Backgrounds precede every border, including borders inside shaded containers.
void Page::render(GfxRenderer& renderer, const int fontId, const int xOffset, const int yOffset) const {
  renderBoxBackgrounds(elements, renderer, xOffset, yOffset);
  renderFilteredPageElements(elements, renderer, fontId, xOffset, yOffset, isBorderBox);
  renderFilteredPageElements(elements, renderer, fontId, xOffset, yOffset,
                             [](const PageElement& element) { return !isBorderBox(element); });
}

PageGuidelines Page::prepareGuidelines(const GfxRenderer& renderer, const int fontId, const int bodyX, const int bodyY,
                                       const int bodyWidth, const int bodyHeight) const {
  PageGuidelines guides;
  const int screenWidth = renderer.getScreenWidth();
  const int screenHeight = renderer.getScreenHeight();
  if (bodyWidth <= 0 || bodyHeight <= 0 || screenWidth > INT16_MAX || screenHeight > INT16_MAX) return guides;
  const int bodyTop = std::clamp(bodyY, 0, screenHeight);
  const int bodyBottom = std::clamp(bodyY + bodyHeight, bodyTop, screenHeight);
  if (bodyBottom <= bodyTop || bodyX >= screenWidth || bodyX + bodyWidth <= 0) return guides;
  guides.left = std::max(0, bodyX - 1);
  guides.right = std::min(screenWidth, bodyX + bodyWidth + 1);

  size_t lineCapacity = 0;
  size_t obstacleCapacity = 0;
  for (const auto& element : elements) {
    switch (element->getTag()) {
      case TAG_PageLine:
        ++lineCapacity;
        break;
      case TAG_PageImage:
      case TAG_PageHorizontalRule:
      case TAG_PageDropCap:
        ++obstacleCapacity;
        break;
      default:
        break;
    }
  }
  if (lineCapacity == 0 || lineCapacity > static_cast<size_t>(screenHeight) ||
      obstacleCapacity > static_cast<size_t>(screenHeight))
    return guides;
  guides.rows = makeUniqueNoThrow<PageGuidelines::Row[]>(lineCapacity);
  if (!guides.rows) return guides;
  if (obstacleCapacity > 0) {
    guides.obstacles = makeUniqueNoThrow<PageGuidelines::Obstacle[]>(obstacleCapacity);
    if (!guides.obstacles) return {};
  }

  // Grid cells are emitted consecutively, in visual rows. The parser applies
  // the cell's own top padding to the shared row Y and stores its column in marginLeft.
  const PageLine* previousLine = nullptr;
  for (const auto& element : elements) {
    if (element->getTag() == TAG_PageLine) {
      const auto& line = static_cast<const PageLine&>(*element);
      const auto& block = *line.getBlock();
      const auto& style = block.getBlockStyle();
      bool sameRow = false;
      if (previousLine) {
        const auto& previousStyle = previousLine->getBlock()->getBlockStyle();
        sameRow = previousStyle.marginLeft == style.marginLeft
                      ? previousLine->yPos == line.yPos
                      : previousLine->yPos - previousStyle.paddingTop == line.yPos - style.paddingTop;
      }
      previousLine = &line;
      if (!sameRow) guides.rows[guides.rowCount++] = {static_cast<int16_t>(bodyBottom), 0, -1, false};
      if (!block.valid() || !block.hasVisibleText()) continue;

      int top;
      int bottom;
      block.inkBounds(renderer, fontId, line.yPos + bodyY, top, bottom);
      top = std::max(top, bodyTop);
      bottom = std::min(bottom, bodyBottom);
      if (top >= bottom) continue;
      auto& row = guides.rows[guides.rowCount - 1];
      row.top = std::min(row.top, static_cast<int16_t>(top));
      row.bottom = std::max(row.bottom, static_cast<int16_t>(bottom));
      row.eligible |= !block.isHeading();
      continue;
    }
    previousLine = nullptr;

    int left = element->xPos + bodyX;
    int right = left;
    int top = element->yPos + bodyY;
    int bottom = top;
    const bool splitGuide = element->getTag() == TAG_PageDropCap;
    if (splitGuide) {
      const auto& dropCap = static_cast<const PageDropCap&>(*element);
      dropCap.inkBounds(renderer, fontId, bodyY, top, bottom);
      if (dropCap.horizontalInkBounds(renderer, fontId, bodyX, left, right)) {
        --left;
        ++right;
      } else {
        left = guides.left;
        right = guides.right;
      }
    } else if (element->getTag() == TAG_PageImage) {
      const auto& image = static_cast<const PageImage&>(*element).getImageBlock();
      right += image.getWidth();
      bottom += image.getHeight();
      --left;
      ++right;
    } else if (element->getTag() == TAG_PageHorizontalRule) {
      const auto& rule = static_cast<const PageHorizontalRule&>(*element);
      right += rule.getWidth();
      bottom += rule.getThickness();
    } else {
      continue;
    }
    left = std::max(left, guides.left);
    right = std::min(right, guides.right);
    top = std::max(top, bodyTop);
    bottom = std::min(bottom, bodyBottom);
    if (left < right && top < bottom) {
      guides.obstacles[guides.obstacleCount++] = {static_cast<int16_t>(left), static_cast<int16_t>(right),
                                                  static_cast<int16_t>(top), static_cast<int16_t>(bottom), splitGuide};
    }
  }

  for (size_t i = 0; i < guides.rowCount; ++i) {
    auto& row = guides.rows[i];
    if (!row.eligible) continue;
    int gapStart = row.bottom + 1;
    int safeBottom = std::min(bodyBottom, row.bottom + GUIDELINE_MAX_GAP);
    const auto constrainGap = [&](int top, int bottom) {
      if (top >= bottom || bottom <= gapStart) return;
      if (top < gapStart) {
        gapStart = bottom;
      } else {
        safeBottom = std::min(safeBottom, top);
      }
    };
    for (size_t j = 0; j < guides.rowCount && safeBottom > gapStart; ++j) {
      constrainGap(guides.rows[j].top, guides.rows[j].bottom);
    }
    for (size_t j = 0; j < guides.obstacleCount && safeBottom > gapStart; ++j) {
      const auto& obstacle = guides.obstacles[j];
      if (!obstacle.splitGuide) constrainGap(obstacle.top, obstacle.bottom);
    }
    if (safeBottom > gapStart) row.y = static_cast<int16_t>(gapStart + (safeBottom - gapStart - 1) / 2);
  }
  size_t guideCount = 0;
  for (size_t i = 0; i < guides.rowCount; ++i) {
    if (guides.rows[i].y >= 0) guides.rows[guideCount++] = guides.rows[i];
  }
  guides.rowCount = guideCount;
  size_t dropCapCount = 0;
  for (size_t i = 0; i < guides.obstacleCount; ++i) {
    if (guides.obstacles[i].splitGuide) guides.obstacles[dropCapCount++] = guides.obstacles[i];
  }
  guides.obstacleCount = dropCapCount;
  if (dropCapCount == 0) guides.obstacles.reset();
  if (guideCount == 0) return {};
  return guides;
}

void PageGuidelines::render(const GfxRenderer& renderer) const {
  for (size_t i = 0; i < rowCount; ++i) {
    const int y = rows[i].y;
    if (!renderer.glyphIntersectsStrip(left, y, right - 1, y)) continue;
    int cursor = left;
    while (cursor < right) {
      int coveringEnd = cursor;
      int nextObstacle = right;
      for (size_t j = 0; j < obstacleCount; ++j) {
        const auto& obstacle = obstacles[j];
        if (y < obstacle.top || y >= obstacle.bottom || obstacle.right <= cursor) continue;
        if (obstacle.left <= cursor) {
          coveringEnd = std::max<int>(coveringEnd, obstacle.right);
        } else {
          nextObstacle = std::min<int>(nextObstacle, obstacle.left);
        }
      }
      if (coveringEnd > cursor) {
        cursor = coveringEnd;
      } else {
        renderer.fillRect(cursor, y, nextObstacle - cursor, 1, true);
        cursor = nextObstacle;
      }
    }
  }
}

void Page::renderImages(GfxRenderer& renderer, const int fontId, const int xOffset, const int yOffset) const {
  renderFilteredPageElements(elements, renderer, fontId, xOffset, yOffset,
                             [](const PageElement& element) { return element.getTag() == TAG_PageImage; });
}

void Page::renderWithImagePlaceholders(GfxRenderer& renderer, const int fontId, const int xOffset,
                                       const int yOffset) const {
  renderBoxBackgrounds(elements, renderer, xOffset, yOffset);
  renderFilteredPageElements(elements, renderer, fontId, xOffset, yOffset, isBorderBox);
  for (const auto& element : elements) {
    if (isBorderBox(*element)) continue;
    if (element->getTag() == TAG_PageImage) {
      static_cast<const PageImage&>(*element).renderPlaceholder(renderer, xOffset, yOffset);
    } else {
      element->render(renderer, fontId, xOffset, yOffset);
    }
  }
}

bool Page::serialize(HalFile& file) const {
  const uint16_t count = elements.size();
  serialization::writePod(file, count);

  for (const auto& el : elements) {
    // Use getTag() method to determine type
    serialization::writePod(file, static_cast<uint8_t>(el->getTag()));

    if (!el->serialize(file)) {
      return false;
    }
  }

  // Serialize footnotes (clamp to MAX_FOOTNOTES_PER_PAGE to match addFootnote/deserialize limits)
  const uint16_t fnCount = std::min<uint16_t>(footnotes.size(), MAX_FOOTNOTES_PER_PAGE);
  serialization::writePod(file, fnCount);
  for (uint16_t i = 0; i < fnCount; i++) {
    const auto& fn = footnotes[i];
    if (file.write(fn.number, sizeof(fn.number)) != sizeof(fn.number) ||
        file.write(fn.href, sizeof(fn.href)) != sizeof(fn.href)) {
      LOG_ERR("PGE", "Failed to write footnote");
      return false;
    }
  }

  const uint16_t linkCount = std::min<uint16_t>(links.size(), MAX_LINKS_PER_PAGE);
  serialization::writePod(file, linkCount);
  for (uint16_t i = 0; i < linkCount; i++) {
    const auto& link = links[i];
    if (file.write(link.href, sizeof(link.href)) != sizeof(link.href)) {
      LOG_ERR("PGE", "Failed to write link %u", i);
      return false;
    }
    serialization::writePod(file, link.x);
    serialization::writePod(file, link.y);
    serialization::writePod(file, link.width);
    serialization::writePod(file, link.height);
  }

  return true;
}

std::unique_ptr<Page> Page::deserialize(HalFile& file) {
  auto page = makeUniqueNoThrow<Page>();
  if (!page) {
    LOG_ERR("PGE", "Deserialization failed: could not allocate Page");
    return nullptr;
  }

  uint16_t count;
  serialization::readPod(file, count);

  // Reserve up front so a page load costs one allocation for the element vector
  // instead of a grow-copy-free cycle every doubling. `count` is untrusted (it
  // comes straight off the SD cache), so clamp it: a real page holds a few dozen
  // elements, while a corrupt header could ask for 65535 * sizeof(unique_ptr) and
  // abort() on the failed allocation (vector's operator new is throwing, and this
  // firmware builds with -fno-exceptions). Under-reserving is harmless -- the
  // push_back path below still grows normally.
  static constexpr uint16_t RESERVE_CAP = 256;
  page->elements.reserve(std::min(count, RESERVE_CAP));

  for (uint16_t i = 0; i < count; i++) {
    uint8_t tag;
    serialization::readPod(file, tag);

    if (tag == TAG_PageLine) {
      auto pl = PageLine::deserialize(file);
      if (!pl) {
        return nullptr;
      }
      page->elements.push_back(std::move(pl));
    } else if (tag == TAG_PageImage) {
      auto pi = PageImage::deserialize(file);
      if (!pi) {
        return nullptr;
      }
      page->elements.push_back(std::move(pi));
    } else if (tag == TAG_PageHorizontalRule) {
      auto rule = PageHorizontalRule::deserialize(file);
      if (!rule) {
        return nullptr;
      }
      page->elements.push_back(std::move(rule));
    } else if (tag == TAG_PageDropCap) {
      auto dropCap = PageDropCap::deserialize(file);
      if (!dropCap) {
        return nullptr;
      }
      page->elements.push_back(std::move(dropCap));
    } else if (tag == TAG_PageBorderBox) {
      auto box = PageBorderBox::deserialize(file);
      if (!box) {
        return nullptr;
      }
      page->elements.push_back(std::move(box));
    } else {
      LOG_ERR("PGE", "Deserialization failed: Unknown tag %u", tag);
      return nullptr;
    }
  }

  // Deserialize footnotes
  uint16_t fnCount;
  serialization::readPod(file, fnCount);
  if (fnCount > MAX_FOOTNOTES_PER_PAGE) {
    LOG_ERR("PGE", "Invalid footnote count %u", fnCount);
    return nullptr;
  }
  page->footnotes.resize(fnCount);
  for (uint16_t i = 0; i < fnCount; i++) {
    auto& entry = page->footnotes[i];
    if (file.read(entry.number, sizeof(entry.number)) != sizeof(entry.number) ||
        file.read(entry.href, sizeof(entry.href)) != sizeof(entry.href)) {
      LOG_ERR("PGE", "Failed to read footnote %u", i);
      return nullptr;
    }
    entry.number[sizeof(entry.number) - 1] = '\0';
    entry.href[sizeof(entry.href) - 1] = '\0';
  }

  uint16_t linkCount;
  serialization::readPod(file, linkCount);
  if (linkCount > MAX_LINKS_PER_PAGE) {
    LOG_ERR("PGE", "Invalid link count %u", linkCount);
    return nullptr;
  }
  page->links.resize(linkCount);
  for (uint16_t i = 0; i < linkCount; i++) {
    auto& link = page->links[i];
    if (file.read(link.href, sizeof(link.href)) != sizeof(link.href)) {
      LOG_ERR("PGE", "Failed to read link %u", i);
      return nullptr;
    }
    link.href[sizeof(link.href) - 1] = '\0';
    serialization::readPod(file, link.x);
    serialization::readPod(file, link.y);
    serialization::readPod(file, link.width);
    serialization::readPod(file, link.height);
    if (link.href[0] == '\0' || link.width <= 0 || link.height <= 0) {
      LOG_ERR("PGE", "Invalid link geometry %u", i);
      return nullptr;
    }
  }

  return page;
}
