#pragma once

#include <Epub/ReaderRenderSpec.h>

constexpr uint8_t migrateParagraphIndentSpaces(const bool hasSavedWidth, const int savedWidth,
                                               const bool extraParagraphSpacing) {
  if (!hasSavedWidth) return extraParagraphSpacing ? 0 : 2;
  if (savedWidth == PARAGRAPH_INDENT_BOOK_STYLE) return PARAGRAPH_INDENT_BOOK_STYLE;
  if (savedWidth < 0) return 0;
  return savedWidth > 5 ? 5 : static_cast<uint8_t>(savedWidth);
}

// Menu order puts Book's Style (PARAGRAPH_INDENT_BOOK_STYLE) at index 0, followed by 0..5 spaces.
constexpr uint8_t paragraphIndentToMenuIndex(const uint8_t spaces) {
  if (spaces == PARAGRAPH_INDENT_BOOK_STYLE) return 0;
  return static_cast<uint8_t>((spaces > 5 ? 5 : spaces) + 1);
}

constexpr uint8_t paragraphIndentFromMenuIndex(const uint8_t index) {
  if (index == 0) return PARAGRAPH_INDENT_BOOK_STYLE;
  return index <= 6 ? static_cast<uint8_t>(index - 1) : 5;
}
