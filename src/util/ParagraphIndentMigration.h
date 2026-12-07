#pragma once

#include <Epub/ReaderRenderSpec.h>

// The persisted option also indexes the menu in display order.
enum ParagraphIndentOption : uint8_t {
  PARAGRAPH_INDENT_OPTION_OFF,
  PARAGRAPH_INDENT_OPTION_ZERO,
  PARAGRAPH_INDENT_OPTION_ONE,
  PARAGRAPH_INDENT_OPTION_TWO,
  PARAGRAPH_INDENT_OPTION_THREE,
  PARAGRAPH_INDENT_OPTION_FOUR,
  PARAGRAPH_INDENT_OPTION_FIVE,
  PARAGRAPH_INDENT_OPTION_COUNT
};

constexpr uint8_t paragraphIndentWidth(const uint8_t option) {
  return option == PARAGRAPH_INDENT_OPTION_OFF ? PARAGRAPH_INDENT_OFF : option - PARAGRAPH_INDENT_OPTION_ZERO;
}

constexpr uint8_t migrateParagraphIndentOption(const bool hasSavedWidth, const int savedWidth,
                                               const bool extraParagraphSpacing) {
  if (!hasSavedWidth) return extraParagraphSpacing ? PARAGRAPH_INDENT_OPTION_ZERO : PARAGRAPH_INDENT_OPTION_TWO;
  if (savedWidth <= 0) return PARAGRAPH_INDENT_OPTION_OFF;
  if (savedWidth >= 5) return PARAGRAPH_INDENT_OPTION_FIVE;
  return static_cast<uint8_t>(savedWidth + PARAGRAPH_INDENT_OPTION_ZERO);
}
