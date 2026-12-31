#include "OriginalDocumentId.h"

#include <Epub.h>
#include <FsHelpers.h>

std::string storedOriginalDocumentId(const std::string& bookPath) {
  if (!FsHelpers::hasEpubExtension(bookPath)) return {};

  // makeCachePath only reads the book's size and date. findCachePath may move or clear a cache, which
  // must not happen while syncing or going to sleep. If a move failed, the reader keeps using the old
  // folder, so fall back to it.
  return BookMetadataCache::readOriginalDocumentId(Epub::makeCachePath(bookPath, "/.crosspoint", bookPath),
                                                   Epub::legacyCachePath(bookPath, "/.crosspoint"));
}
