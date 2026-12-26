#pragma once

#include <cstdint>
#include <optional>
#include <string>

// Offset of the first non-whitespace character at or after the element with this id, counted like
// ChapterHtmlSlimParser::visibleTextOffset. Returns nullopt when the id or text after it is missing.
std::optional<uint32_t> findAnchorTextOffset(const std::string& htmlPath, const std::string& anchor);
