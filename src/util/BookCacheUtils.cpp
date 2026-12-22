#include "BookCacheUtils.h"

#include <Epub.h>
#include <FsHelpers.h>
#include <HalStorage.h>
#include <LibraryBuilder.h>
#include <Logging.h>
#include <Xtc.h>
#include <strings.h>

#include <array>
#include <cstring>

#include "BookmarkUtil.h"
#include "ClippingStore.h"
#include "CrossPointState.h"
#include "RecentBooksStore.h"

namespace {
constexpr char CACHE_DIR[] = "/.crosspoint";

std::string getBookCachePath(const std::string& path) {
  if (FsHelpers::hasReflowableBookExtension(path)) {
    return Epub::findCachePath(path, CACHE_DIR);
  }
  if (FsHelpers::hasXtcExtension(path)) {
    return Xtc(path, CACHE_DIR).getCachePath();
  }
  return "";
}

struct StateMove {
  std::string from;
  std::string to;
};

// FAT opens one file under several names: other letter case, trailing dots, 8.3 names.
bool mayBeSameFile(const std::string& a, const std::string& b) {
  HalFile first = Storage.open(a.c_str());
  HalFile second = Storage.open(b.c_str());
  return !first || !second || first.firstSector() == second.firstSector();
}
}  // namespace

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

bool moveBookWithState(const std::string& from, const std::string& to, const bool replace) {
  if (replace ? mayBeSameFile(from, to) : Storage.exists(to.c_str())) return false;
  // SdFat would move a folder into itself, and the folder would be lost.
  for (size_t slash = to.rfind('/'); slash != 0 && slash != std::string::npos; slash = to.rfind('/', slash - 1)) {
    if (mayBeSameFile(from, to.substr(0, slash))) return false;
  }

  const bool reflowable = FsHelpers::hasReflowableBookExtension(from);
  const bool keepsState = (reflowable || FsHelpers::hasXtcExtension(from)) &&
                          FsHelpers::checkFileExtension(to, from.c_str() + from.rfind('.'));
  const std::string oldCachePath = keepsState ? getBookCachePath(from) : "";
  if (keepsState && reflowable) {
    // If the book cannot be read, its key is wrong and its progress would stay behind.
    bool readable = false;
    const std::string key = Epub::makeCachePath(from, CACHE_DIR, from, &readable);
    if (!readable || (oldCachePath != key && Storage.exists(key.c_str()))) return false;
  }

  std::array<StateMove, 5> state;
  StateMove& cache = state[4];
  if (keepsState) {
    state[0] = {from + ".key", to + ".key"};
    state[1] = {from + ".rights", to + ".rights"};
    state[2] = {from + ".meta.json", to + ".meta.json"};
    if (reflowable) state[3] = {BookmarkUtil::getBookmarkPath(from), BookmarkUtil::getBookmarkPath(to)};
    // An exFAT rename changes the file date, so the full key is known only after
    // the move. findCachePath() then takes the cache from the path-only key.
    cache = {oldCachePath, reflowable ? Epub::pathOnlyCachePath(to, CACHE_DIR) : getBookCachePath(to)};
  }

  for (StateMove& item : state) {
    if (item.from == item.to || !Storage.exists(item.from.c_str())) {
      item.from.clear();  // nothing to move
      continue;
    }
    if (replace && &item == &cache) continue;  // deleted below with the book at `to`
    if (Storage.exists(item.to.c_str()) ||
        (&item == &cache && reflowable && Storage.exists(Epub::makeCachePath(to, CACHE_DIR, from).c_str()))) {
      LOG_ERR("BookCache", "Move would overwrite saved data: %s", item.to.c_str());
      return false;
    }
  }
  if (replace) {
    if (!removeBookFile(to)) return false;
    clearBookCache(to);  // an older path-only cache, ignored while the full key existed
  }

  const auto undo = [&state](size_t count) {
    while (count-- > 0) {
      const StateMove& item = state[count];
      if (!item.from.empty() && !Storage.rename(item.to.c_str(), item.from.c_str())) {
        LOG_ERR("BookCache", "Failed to restore %s", item.from.c_str());
      }
    }
  };
  for (size_t i = 0; i < state.size(); ++i) {
    if (state[i].from.empty() || Storage.rename(state[i].from.c_str(), state[i].to.c_str())) continue;
    LOG_ERR("BookCache", "Failed to move %s", state[i].from.c_str());
    undo(i);
    return false;
  }
  if (!ClippingStore::moveBook(from, to)) {
    LOG_ERR("BookCache", "Failed to move %s -> %s", from.c_str(), to.c_str());
    undo(state.size());
    return false;
  }

  if (reflowable && !cache.from.empty()) {
    // The new file date of an exFAT rename can match a cache left by a deleted book.
    const std::string leftover = Epub::makeCachePath(to, CACHE_DIR, to);
    if (Storage.exists(leftover.c_str()) && !Storage.removeDir(leftover.c_str())) {
      LOG_ERR("BookCache", "Failed to clear leftover cache: %s", leftover.c_str());
    }
  }
  sleepImageChanged(to.c_str());
  if (library::isLibraryBookFile(from) || library::isLibraryBookFile(to)) library::markLibraryIndexDirty();
  if (!keepsState) return true;
  const std::string newCachePath = getBookCachePath(to);  // moves the cache to its full key
  RECENT_BOOKS.updatePath(from, to, oldCachePath, newCachePath);
  if (APP_STATE.openEpubPath == from) {
    APP_STATE.openEpubPath = to;
    if (!APP_STATE.saveToFile()) LOG_ERR("BookCache", "Failed to save moved open-book path");
  }
  return true;
}

bool removeBookFile(const std::string& path) {
  const std::string cachePath = getBookCachePath(path);
  if (!Storage.remove(path.c_str())) return false;
  sleepImageChanged(path.c_str());
  if (!cachePath.empty() && Storage.exists(cachePath.c_str()) && !Storage.removeDir(cachePath.c_str())) {
    LOG_ERR("BookCache", "Failed to clear cache after deleting book: %s", cachePath.c_str());
  }
  return ClippingStore::deleteForFilePath(path, "epub");
}
