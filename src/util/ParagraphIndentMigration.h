#pragma once

#include <Epub/ReaderRenderSpec.h>

inline constexpr uint8_t PARAGRAPH_INDENT_MAX_SPACES = 5;
inline constexpr uint8_t PARAGRAPH_INDENT_OPTION_COUNT = PARAGRAPH_INDENT_MAX_SPACES + 2;

constexpr uint8_t migrateParagraphIndentSpaces(const bool hasSavedWidth, const int savedWidth,
                                               const bool extraParagraphSpacing) {
  if (!hasSavedWidth) return extraParagraphSpacing ? 0 : 2;
  if (savedWidth == PARAGRAPH_INDENT_OFF) return PARAGRAPH_INDENT_OFF;
  if (savedWidth < 0) return 0;
  return savedWidth > PARAGRAPH_INDENT_MAX_SPACES ? PARAGRAPH_INDENT_MAX_SPACES : static_cast<uint8_t>(savedWidth);
}

// Menu order puts Book's Style (PARAGRAPH_INDENT_OFF) at index 0, followed by 0..5 spaces.
constexpr uint8_t paragraphIndentToMenuIndex(const uint8_t spaces) {
  if (spaces == PARAGRAPH_INDENT_OFF) return 0;
  return static_cast<uint8_t>((spaces > PARAGRAPH_INDENT_MAX_SPACES ? PARAGRAPH_INDENT_MAX_SPACES : spaces) + 1);
}

constexpr uint8_t paragraphIndentFromMenuIndex(const uint8_t index) {
  if (index == 0) return PARAGRAPH_INDENT_OFF;
  return index <= PARAGRAPH_INDENT_MAX_SPACES + 1 ? static_cast<uint8_t>(index - 1) : PARAGRAPH_INDENT_MAX_SPACES;
}
