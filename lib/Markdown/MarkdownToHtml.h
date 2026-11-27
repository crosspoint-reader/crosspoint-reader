#pragma once

#include <Print.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

// GitHub-flavored Markdown to the XHTML subset that ChapterHtmlSlimParser renders.
//
// The whole document must be in memory: md4c needs random access for link
// reference definitions and tables. The output is streamed and always
// well-formed, including for raw HTML in the source, which is reduced to a
// small set of tags (see MarkdownToHtml.cpp).
namespace MarkdownToHtml {

// Comment written near the top of every rendered document. Bump the number when
// the output for the same source changes, so cached HTML is rebuilt.
constexpr const char* CACHE_VERSION_TAG = "<!-- MD_CACHE_VERSION: 3 -->";

struct Heading {
  uint8_t level;            // 1..6, as written in the source
  std::string_view text;    // plain UTF-8 text, entities decoded
  std::string_view anchor;  // id written on the heading: GitHub's slug, made unique; empty past the 512th heading
};

using HeadingFn = void (*)(void* ctx, const Heading& heading);

struct RenderResult {
  bool started;  // false: md4c ran out of memory before anything was written
  bool written;  // every byte reached `out`
  bool parsed;   // md4c finished; false means it ran out of memory part way
};

// Writes a complete XHTML document. `folder` is the card folder that holds the
// Markdown file (for example "/notes"); relative image paths resolve against it.
// Parses twice: once for the heading anchors, then to write. If md4c stops part
// way, the document is still closed and well-formed, but incomplete.
RenderResult render(std::string_view source, std::string_view title, std::string_view folder, Print& out);

// Reports every heading in document order, with the same anchors render() writes.
bool forEachHeading(std::string_view source, HeadingFn fn, void* ctx);

}  // namespace MarkdownToHtml
