#pragma once

#include <cstdint>
#include <string>

// This device's saved reading percentage, or -1 when there is none or it cannot be read. Never
// builds reading caches.
int loadOwnBookProgress(const std::string& path);

// loadOwnBookProgress(), or the progress from elsewhere (remoteProgress) when that is further.
int loadBookProgress(const std::string& path);

// The percent a cover badge shows: a book with no known progress is 0 ("New"), a path that is not
// a book stays -1 (no badge). Home and the Library both badge through this.
int badgePercent(const std::string& path, int percent);
int loadBadgeProgress(const std::string& path);

// Cache directory a book's progress and layout files live in, whatever its type, or empty for a
// path that is not a book. Same paths the readers use, derived without loading the book.
std::string bookCachePath(const std::string& path);

// Mark a book finished / not started. "Read" writes a progress record every reader and both
// grids agree is 100%, or, when the book's cache cannot place its end (never opened, or laid out by
// an older firmware), puts it in the progress index (remoteProgress). "Unread" removes the record and the index entry,
// which is what a book that was never opened looks like.
bool markBookRead(const std::string& path);

// Sets the saved page of an XTC/XTCH or manga book without opening it, in the record its reader
// loads (progress sync). False for other books or on a write error.
bool writePageProgress(const std::string& path, uint32_t page);
// The saved page of an XTC/XTCH or manga book, from that same record. False when none is saved.
bool readPageProgress(const std::string& path, uint32_t& page);
bool markBookUnread(const std::string& path);

// Manga progress from the two small cache reads it takes (current page, page count), with no
// MangaBook load. Shared so the Home grid and the Library grid read a manga book the same way.
// -1 when the path is not a manga folder or no progress can be read.
int mangaProgressPercent(const std::string& path);
// The same for an XTC/XTCH book, counted as its reader counts: the page on screen is read.
// -1 when the path is not an XTC book or no progress can be read.
int xtcProgressPercent(const std::string& path);
