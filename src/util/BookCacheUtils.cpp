#include "BookCacheUtils.h"

#include <Epub.h>
#include <FsHelpers.h>
#include <HalStorage.h>
#include <LibraryBuilder.h>
#include <LibraryShelf.h>
#include <Logging.h>
#include <PersistableStore.h>
#include <Xtc.h>
#include <strings.h>

#include <cstring>

#include "ClippingStore.h"
#include "ReaderProfile.h"
#include "TaskWatchdog.h"
#include "network/ProtectedPaths.h"

namespace {
std::string getBookCachePath(const std::string& path) {
  if (FsHelpers::hasReflowableBookExtension(path)) {
    return Epub::findCachePath(path, ReaderProfile::root());
  }
  if (FsHelpers::hasXtcExtension(path)) {
    return Xtc(path, ReaderProfile::root()).getCachePath();
  }
  return "";
}
}  // namespace

bool isSharedBook(std::string_view path) {
  path = protectedpaths::openedName(path);
  return ReaderProfile::sharedDevice() &&
         (FsHelpers::hasReflowableBookExtension(path) || FsHelpers::hasXtcExtension(path));
}

bool isBookCacheDirectoryName(const char* name) {
  if (!name) {
    return false;
  }

  constexpr char EPUB_PREFIX[] = "epub_";
  constexpr char TXT_PREFIX[] = "txt_";
  constexpr char XTC_PREFIX[] = "xtc_";

  return strncmp(name, EPUB_PREFIX, std::size(EPUB_PREFIX) - 1) == 0 ||
         strncmp(name, TXT_PREFIX, std::size(TXT_PREFIX) - 1) == 0 ||
         strncmp(name, XTC_PREFIX, std::size(XTC_PREFIX) - 1) == 0;
}

void clearBookCache(const std::string& path) {
  const std::string cachePath = getBookCachePath(path);
  if (cachePath.empty()) return;
  if (Storage.exists(cachePath.c_str()) && !Storage.removeDir(cachePath.c_str())) {
    LOG_ERR("BookCache", "Failed to clear cache: %s", cachePath.c_str());
  }
  LOG_DBG("BookCache", "Done checking metadata cache for: %s", path.c_str());
}

void sleepImageChanged(const char* path) {
  while (path[0] == '/' && path[1] == '/') ++path;
  // FAT names are case-insensitive.
  if (strcasecmp(path, "/sleep.bmp") != 0 && strncasecmp(path, "/sleep/", 7) != 0 &&
      strncasecmp(path, "/.sleep/", 8) != 0) {
    return;
  }
  auto dir = Storage.open("/.crosspoint");
  if (!dir || !dir.isDirectory()) return;
  char cachePath[64] = "/.crosspoint/";
  constexpr size_t DIR_LEN = 13;
  char* const name = cachePath + DIR_LEN;
  for (auto entry = dir.openNextFile(); entry; entry = dir.openNextFile()) {
    name[0] = '\0';
    entry.getName(name, sizeof(cachePath) - DIR_LEN);
    entry.close();
    // Only sleep_<key>.bmp: sleep_frame.bin must stay.
    const size_t len = strlen(name);
    if (len > 4 && strncmp(name, "sleep_", 6) == 0 && strcmp(name + len - 4, ".bmp") == 0) Storage.remove(cachePath);
  }
}

bool moveTransferredFile(std::string from, std::string to, bool directory) {
  if (!directory) {
    from.resize(protectedpaths::openedName(from).size());
    to.resize(protectedpaths::openedName(to).size());
  }
  const bool listedType = !directory && library::fitsLibraryIndex(from);
  if (listedType && !library::resolveDownloadPath(from)) return false;
  const bool keep = listedType && library::fitsLibraryIndex(to);
  if (keep && !library::resolveDownloadPath(to)) return false;
  clearBookCache(from);
  if (!ClippingStore::moveBook(from, to)) return false;
  if (directory) return library::markLibraryIndexDirty();
  if (!listedType) return true;
  const bool updated =
      keep ? library::LibraryShelf().renameBook(ReaderProfile::root(), from, to) : library::setBookOnShelf(from, false);
  if (!updated && !ClippingStore::moveBook(to, from)) {
    LOG_ERR("BookCache", "Cannot undo transfer of %s", from.c_str());
    library::markLibraryIndexDirty();
  }
  return updated;
}

bool removeBookFile(std::string path) {
  path.resize(protectedpaths::openedName(path).size());
  const bool book = library::fitsLibraryIndex(path);
  if (book && !library::resolveDownloadPath(path)) return false;
  const std::string cachePath = getBookCachePath(path);
  if (!Storage.remove(path.c_str())) return false;
  bool updated = true;
  if (book) {
    // Forget the path before a different title can reuse it. Load one shelf at a time.
    for (uint32_t id = 0; id < ReaderProfile::idLimit(); ++id) {
      resetTaskWatchdogIfSubscribed();
      if (!ReaderProfile::contains(id)) continue;
      char root[ReaderProfile::ROOT_BYTES];
      snprintf(root, sizeof(root), "/.crosspoint/profiles/%lu", static_cast<unsigned long>(id));
      if (!library::LibraryShelf().update(root, path, false)) {
        // An inactive legacy profile may never have opened its library.
        if (id != ReaderProfile::active()) {
          char shelf[ReaderProfile::ROOT_BYTES + sizeof("/library.books")];
          snprintf(shelf, sizeof(shelf), "%s/library.books", root);
          if (PersistableStoreBase::confirmMissing(shelf)) continue;
        }
        library::markLibraryIndexDirty(root);
        LOG_ERR("BookCache", "Cannot remove deleted book from %s", root);
        updated = false;
      }
    }
  }
  sleepImageChanged(path.c_str());
  if (!cachePath.empty() && Storage.exists(cachePath.c_str()) && !Storage.removeDir(cachePath.c_str())) {
    LOG_ERR("BookCache", "Failed to clear cache after deleting book: %s", cachePath.c_str());
  }
  return ClippingStore::deleteForFilePath(path, "epub") && updated;
}
