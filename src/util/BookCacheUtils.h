#pragma once

#include <string>

// Clears the reading cache for a book file if its extension is recognised
// (EPUB, XTC, or TXT). Does nothing for other file types.
void clearBookCache(const std::string& path);

// Call after the file at `path` is replaced or removed. If it is a custom sleep
// image (/sleep.bmp, or a file in /sleep or /.sleep), removes the converted
// copies in /.crosspoint so the next sleep converts it again.
void sleepImageChanged(const char* path);

// Returns true if the directory name matches a book cache entry.
bool isBookCacheDirectoryName(const char* name);

// Moves or renames a file or folder. A book file takes its saved data with it:
// cache and progress, bookmarks, clippings, ".key"/".rights"/".meta.json" files,
// Recent Books entry, and open book path. Exceptions: a folder takes only the
// clippings of its books, and after an extension change only clippings move.
// Returns false and leaves the source in place if `to` exists, if the book cannot be
// read, if saved data would be overwritten, or if a step fails. With `replace`, a
// different book at `to` is deleted after these checks and before the move; it is
// not restored if a later step fails. A card error during the rename can leave the
// book under both names.
// Call from the main loop task, with the book closed.
bool moveBookWithState(const std::string& from, const std::string& to, bool replace = false);

// Delete a local book and its local clipping state after the file is removed.
bool removeBookFile(const std::string& path);
