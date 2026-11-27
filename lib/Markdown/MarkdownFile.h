#pragma once

#include <Print.h>

#include <cstdint>
#include <string>

// Card-side glue between a .md file and MarkdownToHtml. The TXT/MD reader path
// (lib/Txt) calls these; everything Markdown-specific stays in this library.
namespace MarkdownFile {

enum class StreamResult {
  Formatted,  // a document was written (see streamHtml)
  TooLarge,   // nothing written: the file is over this board's size limit
  LowMemory,  // nothing written: not enough free memory now
  Failed,     // writing to `out` failed; the section build should fail
};

// Streams the formatted document. On TooLarge or LowMemory the caller shows the
// file as plain text instead. After a LowMemory plain-text document the caller
// writes appendRetryMarker(out, *retryWhenFree). If md4c runs out of memory
// part way, the document so far is closed with "[...]" and its own retry marker
// and reported as Formatted, so the book still opens.
StreamResult streamHtml(const std::string& path, Print& out, size_t* retryWhenFree);

// A cached document carrying a retry marker is formatted again once free memory
// reaches the amount the marker records. The caller also limits how many times
// (Txt::validateCache allows three per version of the file), because free
// memory at the check and at the attempt can differ. The count resets only
// when the file changes: after three failures the fallback is final.
bool appendRetryMarker(Print& out, size_t retryWhenFree);
bool shouldRetry(const std::string& htmlPath);

// Called once per heading that has text and an anchor, in document order.
// `level` starts at 1 for the document's highest heading level; `anchor` is
// the id streamHtml writes.
using TocFn = void (*)(void* ctx, const std::string& title, const std::string& anchor, uint8_t level);

// Reports the headings for the table of contents. Reports nothing when the file
// cannot be formatted now. The TOC is built with the book's cache and the HTML
// when its section is first built, so if free memory differs between the two,
// the TOC can list headings of a document shown as plain text; those entries
// then lead to its start.
void forEachTocHeading(const std::string& path, TocFn fn, void* ctx);

}  // namespace MarkdownFile
