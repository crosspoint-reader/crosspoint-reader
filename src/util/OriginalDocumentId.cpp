#include "OriginalDocumentId.h"

#include <Epub.h>
#include <FsHelpers.h>

std::string storedOriginalDocumentId(const std::string& bookPath) {
  if (!FsHelpers::hasEpubExtension(bookPath)) return {};

  // makeCachePath only reads the book's size and date. findCachePath may move or clear a cache, which
  // must not happen while syncing or going to sleep.
  return BookMetadataCache::readOriginalDocumentId(Epub::makeCachePath(bookPath, "/.crosspoint", bookPath));
}
