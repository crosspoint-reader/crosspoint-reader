#include "RenameWithState.h"

#include <FsHelpers.h>
#include <HalStorage.h>
#include <Logging.h>
#include <MangaPanel.h>

#include <functional>

#include "ClippingStore.h"
#include "RecentBooksStore.h"
#include "util/BookInsights.h"
#include "util/BookProgress.h"
#include "util/BookWalk.h"
#include "util/BookmarkUtil.h"

namespace renamestate {
namespace {

// Moves one state path, reporting whether it actually moved so the caller can put it back.
// A missing source is success with moved=false: not every book has a cache or a bookmark.
bool moveState(const std::string& from, const std::string& to, bool& moved, const char* tag) {
  moved = false;
  if (from.empty() || to.empty() || from == to || !Storage.exists(from.c_str())) return true;
  if (Storage.exists(to.c_str())) {
    LOG_ERR(tag, "Rename state target already exists: %s", to.c_str());
    return false;
  }
  moved = Storage.rename(from.c_str(), to.c_str());
  if (!moved) LOG_ERR(tag, "Failed to move rename state: %s -> %s", from.c_str(), to.c_str());
  return moved;
}

// Reverse of moveState, used on the rollback pass. Best-effort by construction: it runs when
// something has already gone wrong, and a path that never moved simply is not there.
void moveStateBack(const std::string& from, const std::string& to, const char* tag) {
  if (from.empty() || to.empty() || !Storage.exists(from.c_str())) return;
  if (!Storage.rename(from.c_str(), to.c_str())) {
    LOG_ERR(tag, "Failed to roll back rename state: %s -> %s", from.c_str(), to.c_str());
  }
}

// The path a book under `oldRoot` will have once that root becomes `newRoot`.
std::string rebase(const std::string& bookPath, const std::string& oldRoot, const std::string& newRoot) {
  if (bookPath.size() < oldRoot.size()) return bookPath;
  return newRoot + bookPath.substr(oldRoot.size());
}

}  // namespace

bool renamePathWithState(const std::string& oldPath, const std::string& newPath, const char* logTag) {
  // Pass 1: move every book's cache and bookmarks to the names the new path implies. Stops at the
  // first failure, and pass 1b puts back everything pass 1 moved -- all-or-nothing, so the card is
  // never left with a book's state filed under a name no book has.
  bool allMoved = true;
  bookwalk::forEachBook(oldPath, 0, [&](const std::string& bookPath) {
    const std::string newBookPath = rebase(bookPath, oldPath, newPath);
    bool cacheMoved = false;
    bool marksMoved = false;
    const std::string oldCache = ::bookCachePath(bookPath);
    const std::string newCache = ::bookCachePath(newBookPath);
    if (!moveState(oldCache, newCache, cacheMoved, logTag)) {
      allMoved = false;
      return false;
    }
    const bool isEpub = FsHelpers::hasReflowableBookExtension(bookPath);
    if (!moveState(isEpub ? BookmarkUtil::getBookmarkPath(bookPath) : "",
                   isEpub ? BookmarkUtil::getBookmarkPath(newBookPath) : "", marksMoved, logTag)) {
      moveStateBack(newCache, oldCache, logTag);  // this book's cache, before giving up
      allMoved = false;
      return false;
    }
    return true;
  });

  const auto rollBackState = [&]() {
    bookwalk::forEachBook(oldPath, 0, [&](const std::string& bookPath) {
      const std::string newBookPath = rebase(bookPath, oldPath, newPath);
      moveStateBack(::bookCachePath(newBookPath), ::bookCachePath(bookPath), logTag);
      if (FsHelpers::hasReflowableBookExtension(bookPath)) {
        moveStateBack(BookmarkUtil::getBookmarkPath(newBookPath), BookmarkUtil::getBookmarkPath(bookPath), logTag);
      }
      return true;
    });
  };

  if (!allMoved) {
    rollBackState();
    return false;
  }

  // Pass 2: the rename itself, last -- while it is still undone, the walk above can re-derive
  // every book path from oldPath. Once it succeeds there is nothing left that can fail.
  // ClippingStore::moveBook renames the path and carries every clipping store under it along.
  if (!ClippingStore::moveBook(oldPath, newPath)) {
    LOG_ERR(logTag, "Failed to rename: %s -> %s", oldPath.c_str(), newPath.c_str());
    rollBackState();
    return false;
  }

  // Pass 3: recents. The walk now has to run over the NEW path, and reports the new book paths,
  // so each entry is mapped back to find what it used to be.
  bookwalk::forEachBook(newPath, 0, [&](const std::string& newBookPath) {
    const std::string oldBookPath = rebase(newBookPath, newPath, oldPath);
    RECENT_BOOKS.updatePath(oldBookPath, newBookPath, ::bookCachePath(oldBookPath), ::bookCachePath(newBookPath));
    return true;
  });
  // Pass 4: insights, which are filed under the book path too.
  bookinsights::followMove(oldPath, newPath);
  return true;
}

}  // namespace renamestate
