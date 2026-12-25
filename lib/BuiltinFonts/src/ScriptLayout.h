#pragma once

#include <string>

namespace scriptLayout {
// Rewrites text of a complex script as positioned glyph tokens (ShapingTokens.h).
// Returns false to draw the text as it is.
bool shape(unsigned pixels, const char* text, std::string& out);
}  // namespace scriptLayout
