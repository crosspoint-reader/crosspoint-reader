#pragma once

#include <string>
#include <string_view>

// Detects a book file replaced at the same path. The per-book cache directory
// is keyed by path alone, so without this an edited book keeps its old title,
// author, chapters and pages.
namespace SourceStamp {

// Compares the book's size and modification time with the stamp saved in its
// cache directory. On a difference, removes everything derived from the book
// (metadata, sections, extracted HTML and images, covers, thumbnails) and keeps
// reading state such as progress.bin. The new stamp is written only after every
// derived entry is gone, so a failed removal is retried on the next call.
// A cache with no stamp yet is adopted as current; a stamp that exists but
// cannot be read is treated as a change. With no cache directory, creates it
// and stamps it when `create` is set (opening the book is about to build the
// cache), else does nothing.
//
// Returns false only when the book changed (or the stamp was unreadable) and
// stale derived files could not all be removed: the cache must not be used.
bool refresh(const std::string& bookPath, const std::string& cachePath, bool create);

// True for a cache directory entry that is rebuilt from the book.
bool isDerived(std::string_view name, bool isDirectory);

}  // namespace SourceStamp
