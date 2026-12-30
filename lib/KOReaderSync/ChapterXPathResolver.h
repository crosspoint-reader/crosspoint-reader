#pragma once

#include <Epub.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>

// A KOReader XPath resolved to CrossPoint's position data within one spine item.
struct XPathTextPosition {
  uint32_t visibleTextOffset = 0;
  uint16_t paragraphIndex = 0;  // <p> count at the target; 0 when unknown
  uint16_t listItemIndex = 0;   // <li> count, set only when the target is an <li>
  std::string anchorId;         // id of the target element, or of the first <a id> inside it
};

class ChapterXPathResolver {
 public:
  /**
   * Resolve the Nth <p> in a spine item (1-based) to its real XHTML ancestry path.
   *
   * Returns a KOReader-compatible path like:
   * /body/DocFragment[8]/body/div[2]/section[1]/p[4].0
   *
   * An empty string means parsing failed or the paragraph index was not found.
   */
  static std::string findXPathForParagraph(const std::shared_ptr<Epub>& epub, int spineIndex, uint16_t paragraphIndex);

  /**
   * Resolve a zero-based visible-codepoint offset in a spine item to its real
   * XHTML ancestry path plus text-node offset.
   *
   * Offsets count every body codepoint the way ChapterHtmlSlimParser does, so the
   * text may live in any element (<p>, <div>, <span>, <li>, headings, ...).
   * Whitespace-only runs are never used as anchors; a target inside one resolves
   * at the start of the next text run.
   *
   * Returns a KOReader-compatible path like:
   * /body/DocFragment[8]/body/div[2]/section[1]/p[4]/text()[1].0
   *
   * An empty string means parsing failed or no text exists at or after the offset.
   */
  static std::string findXPathForVisibleTextOffset(const std::shared_ptr<Epub>& epub, int spineIndex,
                                                   uint32_t visibleTextOffset);

  /**
   * Resolve intra-spine progress to a real XHTML ancestry path plus text offset.
   * Progress is measured over all visible body text (see findXPathForVisibleTextOffset).
   *
   * Returns a KOReader-compatible path like:
   * /body/DocFragment[8]/body/div[2]/section[1]/p[4]/text()[1].96
   * A chapter without visible text is estimated by paragraph and returns .../p[4].0
   *
   * An empty string means the chapter could not be read or the location could not be resolved.
   */
  static std::string findXPathForProgress(const std::shared_ptr<Epub>& epub, int spineIndex, float intraSpineProgress);

  /**
   * Resolve a KOReader XPath, such as /body/DocFragment[8]/body/div[2]/p[4]/text()[1].12,
   * to the visible-text offset it names in this spine item. The inverse of
   * findXPathForVisibleTextOffset. Returns nullopt when the target is not in the chapter.
   */
  static std::optional<XPathTextPosition> findVisibleTextOffsetForXPath(const std::shared_ptr<Epub>& epub,
                                                                        int spineIndex, const std::string& xpath);

  // Zero-based spine index from the XPath's DocFragment[N], or -1.
  static int spineIndexForXPath(const std::string& xpath);
  // True when the XPath names the start of its chapter.
  static bool isChapterStart(const std::string& xpath);
  // True when the XPath's last step is an <img> or <image>.
  static bool targetsImage(const std::string& xpath);
};
