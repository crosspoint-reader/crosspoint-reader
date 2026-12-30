#pragma once
#include <cstdint>
#include <string>

// On-disk filename format for books downloaded from an OPDS server. Stored as a
// uint8_t in CrossPointSettings; cast to this enum at the call sites. `Count` is
// the number of selectable formats (used to cycle the setting in the UI).
enum class OpdsFilenameFormat : uint8_t {
  AuthorTitle = 0,  // "Author - Title.epub" (default; matches legacy behaviour)
  TitleAuthor = 1,  // "Title - Author.epub"
  TitleOnly = 2,    // "Title.epub"
  // The server's own file name (Content-Disposition, else an ".epub" URL
  // segment); known only once the response arrives. See opdsServerFilename().
  ServerFilename = 3,
  Count = 4,
};

// Composes and sanitizes the on-disk filename (including the ".epub" extension)
// for a downloaded OPDS book, according to `format`. When the author is empty,
// every format collapses to just the sanitized title. ServerFilename yields the
// Author - Title name, which is the fallback when the server names nothing.
// Pure: no I/O, no globals.
std::string opdsBookFilename(const std::string& author, const std::string& title, OpdsFilenameFormat format);

// Sanitized on-disk name (always ending ".epub") taken from a download
// response: the Content-Disposition filename* (RFC 5987) or filename
// parameter, else the URL's last path segment when it ends in ".epub".
// Returns "" when neither gives a usable name. Pure: no I/O, no globals.
std::string opdsServerFilename(const std::string& contentDisposition, const std::string& url);
