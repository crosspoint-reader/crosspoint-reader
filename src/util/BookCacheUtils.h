#pragma once

#include <string>
#include <string_view>

// Moving a shared book would orphan the other profiles' path-based caches.
bool isSharedBook(std::string_view path);

// Clears the reading cache for a book file if its extension is recognised
// (EPUB, XTC, or TXT). Does nothing for other file types.
void clearBookCache(const std::string& path);

// Call after the file at `path` is replaced or removed. If it is a custom sleep
// image (/sleep.bmp, or a file in /sleep or /.sleep), removes the converted
// copies in /.crosspoint so the next sleep converts it again.
void sleepImageChanged(const char* path);

// Returns true if the directory name matches a book cache entry.
bool isBookCacheDirectoryName(const char* name);

// Keep single-reader membership when a file moves over HTTP or WebDAV.
bool moveTransferredFile(std::string from, std::string to, bool directory = false);

// A physical deletion removes the path from every reader's library.
bool removeBookFile(std::string path);
