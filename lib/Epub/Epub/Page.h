#pragma once
#include <BufferedFile.h>

#include <algorithm>
#include <cstring>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "FootnoteEntry.h"
#include "PageLink.h"
#include "blocks/ImageBlock.h"
#include "blocks/TextBlock.h"

enum PageElementTag : uint8_t {
  TAG_PageLine = 1,
  TAG_PageImage = 2,
  TAG_PageHorizontalRule = 3,
  TAG_PageDropCap = 4,
  TAG_PageBorderBox = 5,
};

// represents something that has been added to a page
class PageElement {
 public:
  int16_t xPos;
  int16_t yPos;
  explicit PageElement(const int16_t xPos, const int16_t yPos) : xPos(xPos), yPos(yPos) {}
  virtual ~PageElement() = default;
  virtual void render(GfxRenderer& renderer, int fontId, int xOffset, int yOffset) = 0;
  // Write errors are reported by the writer's flush(), not by the return value.
  virtual bool serialize(serialization::BufferedFileWriter& file) = 0;
  virtual PageElementTag getTag() const = 0;  // Add type identification
};

// a line from a block element
class PageLine final : public PageElement {
  std::unique_ptr<TextBlock> block;

 public:
  PageLine(std::unique_ptr<TextBlock> block, const int16_t xPos, const int16_t yPos)
      : PageElement(xPos, yPos), block(std::move(block)) {}
  const TextBlock* getBlock() const { return block.get(); }
  void render(GfxRenderer& renderer, int fontId, int xOffset, int yOffset) override;
  bool serialize(serialization::BufferedFileWriter& file) override;
  PageElementTag getTag() const override { return TAG_PageLine; }
  static std::unique_ptr<PageLine> deserialize(HalFile& file);
};

// New PageImage class
class PageImage final : public PageElement {
  std::unique_ptr<ImageBlock> imageBlock;

 public:
  PageImage(std::unique_ptr<ImageBlock> block, const int16_t xPos, const int16_t yPos)
      : PageElement(xPos, yPos), imageBlock(std::move(block)) {}
  void render(GfxRenderer& renderer, int fontId, int xOffset, int yOffset) override;
  void renderPlaceholder(GfxRenderer& renderer, int xOffset, int yOffset) const;
  bool serialize(serialization::BufferedFileWriter& file) override;
  PageElementTag getTag() const override { return TAG_PageImage; }
  static std::unique_ptr<PageImage> deserialize(HalFile& file);
  const ImageBlock& getImageBlock() const { return *imageBlock; }
};

class PageHorizontalRule final : public PageElement {
  uint16_t width;
  uint8_t thickness;

 public:
  PageHorizontalRule(uint16_t width, uint8_t thickness, const int16_t xPos, const int16_t yPos)
      : PageElement(xPos, yPos), width(width), thickness(thickness) {}

  void render(GfxRenderer& renderer, int fontId, int xOffset, int yOffset) override;
  bool serialize(serialization::BufferedFileWriter& file) override;
  PageElementTag getTag() const override { return TAG_PageHorizontalRule; }
  static std::unique_ptr<PageHorizontalRule> deserialize(HalFile& file);
};

// An initial letter spanning several lines, drawn scaled up from a font's glyph.
// yPos is the baseline of the last spanned line.
class PageDropCap final : public PageElement {
 public:
  static constexpr size_t MAX_TEXT_BYTES = 12;  // leading punctuation plus the letter

 private:
  int32_t fontId;
  uint16_t scale256;
  EpdFontFamily::Style style;
  char text[MAX_TEXT_BYTES + 1] = {};

 public:
  PageDropCap(int32_t fontId, uint16_t scale256, EpdFontFamily::Style style, const char* utf8, int16_t xPos,
              int16_t yPos);
  const char* getText() const { return text; }
  void render(GfxRenderer& renderer, int fontId, int xOffset, int yOffset) override;
  bool serialize(serialization::BufferedFileWriter& file) override;
  PageElementTag getTag() const override { return TAG_PageDropCap; }
  static std::unique_ptr<PageDropCap> deserialize(HalFile& file);
};

// A CSS border and/or background shade around a block element's slice on this page.
// Sides split off by a page break have zero width.
class PageBorderBox final : public PageElement {
  uint16_t width;
  uint16_t height;
  CssBorderSide sides[4];  // top, right, bottom, left
  bool shaded;

 public:
  PageBorderBox(uint16_t width, uint16_t height, const CssBorderSide (&sides)[4], bool shaded, int16_t xPos,
                int16_t yPos)
      : PageElement(xPos, yPos),
        width(width),
        height(height),
        sides{sides[0], sides[1], sides[2], sides[3]},
        shaded(shaded) {}
  void render(GfxRenderer& renderer, int fontId, int xOffset, int yOffset) override;
  bool serialize(serialization::BufferedFileWriter& file) override;
  PageElementTag getTag() const override { return TAG_PageBorderBox; }
  static std::unique_ptr<PageBorderBox> deserialize(HalFile& file);
  void renderBackground(GfxRenderer& renderer, int xOffset, int yOffset) const;
};

class Page {
 public:
  // the list of block index and line numbers on this page
  std::vector<std::unique_ptr<PageElement>> elements;
  std::vector<FootnoteEntry> footnotes;
  static constexpr uint16_t MAX_FOOTNOTES_PER_PAGE = 16;
  std::vector<PageLink> links;
  static constexpr uint16_t MAX_LINKS_PER_PAGE = 32;

  // Zero-based visible-codepoint offset where this page starts. Not part of the serialized page
  // body (it lives in the section's visible-offset LUT); Section::loadPage* fills it in from the
  // build LUT or the on-disk LUT while the page file is already open, so the reader can persist
  // progress without a second section-file open per page turn.
  uint32_t visibleTextOffset = 0;

  void addFootnote(const char* number, const char* href, const int16_t y = 0, const uint16_t reference = 0) {
    if (footnotes.size() >= MAX_FOOTNOTES_PER_PAGE) return;  // Cap per-page footnotes
    FootnoteEntry entry;
    strncpy(entry.number, number, sizeof(entry.number) - 1);
    entry.number[sizeof(entry.number) - 1] = '\0';
    strncpy(entry.href, href, sizeof(entry.href) - 1);
    entry.href[sizeof(entry.href) - 1] = '\0';
    entry.y = y;
    entry.reference = reference;
    footnotes.push_back(entry);
  }

  bool addLink(const char* href, int16_t x, int16_t y, int16_t width, int16_t height) {
    if (!href || width <= 0 || height <= 0 || links.size() >= MAX_LINKS_PER_PAGE) {
      return false;
    }
    const size_t hrefLen = strnlen(href, sizeof(PageLink::href));
    if (hrefLen == 0 || hrefLen == sizeof(PageLink::href)) {
      return false;
    }
    links.emplace_back();
    auto& link = links.back();
    memcpy(link.href, href, hrefLen + 1);
    link.x = x;
    link.y = y;
    link.width = width;
    link.height = height;
    return true;
  }

  void render(GfxRenderer& renderer, int fontId, int xOffset, int yOffset) const;
  // Draws a thin line under each line of body text, across the width of its block.
  void renderGuidelines(const GfxRenderer& renderer, int fontId, int xOffset, int yOffset, int bodyWidth) const;
  void renderImages(GfxRenderer& renderer, int fontId, int xOffset, int yOffset) const;
  void renderWithImagePlaceholders(GfxRenderer& renderer, int fontId, int xOffset, int yOffset) const;
  bool serialize(HalFile& sectionFile) const;
  static std::unique_ptr<Page> deserialize(HalFile& file);
  // Reads only what drawing needs, without the footnotes and links that serialize() writes last.
  static std::unique_ptr<Page> deserializeContent(HalFile& file);

  // Check if page contains any images (used to force full refresh)
  bool hasImages() const {
    return std::any_of(elements.begin(), elements.end(),
                       [](const std::unique_ptr<PageElement>& el) { return el->getTag() == TAG_PageImage; });
  }

  bool hasImagesNeedingDecode() const {
    return std::any_of(elements.begin(), elements.end(), [](const std::unique_ptr<PageElement>& element) {
      return element->getTag() == TAG_PageImage &&
             static_cast<const PageImage&>(*element).getImageBlock().needsDecode();
    });
  }

 private:
  bool readFootnotesAndLinks(HalFile& file);
};
