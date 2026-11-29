#pragma once

// Builds the CLX1 index by walking the SD card once.
//
// The walk derives filename fallbacks and can read title and author metadata from
// EPUBs. Fresh metadata is reused from the previous index.
//
// Shape of the build, and why:
//
//   * ONE walk. Records go straight into a staging file in discovery order, so
//     nothing proportional to the library stays resident. Phase-local sort arrays
//     are fallible and released before the next large allocation.
//   * Duplicate directory entries are dropped. A damaged FAT can hand the same
//     file out twice — measured on a real card: 6 of 75 entries were duplicate
//     dirents resolving to one inode — and without this the shelf shows phantom
//     books that cannot be opened.
//   * Unreadable entries are skipped, never fatal. The same card had 7 entries
//     whose names enumerate but whose contents cannot be opened.
//   * Install is write-then-rename, so an interrupted build leaves the previous
//     index untouched rather than a half-written one.

#include <cstdint>
#include <string>
#include <string_view>

#include "LibraryFormat.h"

namespace library {

// Directory levels below the scan root that are walked, by both Library views. The
// cap exists because a corrupted FAT can contain a directory that contains itself
// (measured on a real card), and an uncapped walk would never return.
inline constexpr int LIBRARY_MAX_DEPTH = 10;

// The index stores a book's name and its folder path behind one length byte each, so a longer one
// is left out of both Library views: a cut name would reconstruct a path that cannot open.
inline constexpr size_t LIBRARY_MAX_NAME_BYTES = 255;
inline constexpr size_t LIBRARY_MAX_FOLDER_PATH_BYTES = 255;
inline bool fitsLibraryIndex(const std::string_view folderPath, const std::string_view name) {
  return name.size() <= LIBRARY_MAX_NAME_BYTES && folderPath.size() <= LIBRARY_MAX_FOLDER_PATH_BYTES;
}

// Folder levels of an absolute path below the root: "/a" is 1, "/a/b" is 2.
inline int libraryFolderDepth(const std::string_view path) {
  int depth = 0;
  for (size_t i = 0; i < path.size(); i++) {
    if (path[i] == '/' && i + 1 < path.size()) depth++;
  }
  return depth;
}

// Duplicate identities remembered while one directory is enumerated. The
// fixed, fallible allocation is 8 KiB at this cap; unlike std::vector it cannot
// grow into abort() when a damaged or unusually flat directory is scanned.
inline constexpr uint16_t LIBRARY_MAX_DEDUP_KEYS = 1024;

struct BuildStats {
  uint16_t books = 0;
  uint16_t folders = 0;
  uint16_t duplicatesDropped = 0;
  uint16_t unreadableSkipped = 0;
  uint32_t walkMs = 0;
  // Reconciliation against the previous index. Their sum over a rebuild with no
  // card changes should be: unchanged == books, everything else zero.
  uint16_t unchanged = 0;  // same full path: keeps its place in "Recently added"
  uint16_t added = 0;      // matched nothing, not even by size
  uint16_t renamed = 0;    // matched a leftover entry by size alone
  uint16_t removed = 0;    // previous entry no book claimed
  uint16_t enriched = 0;   // took its title or author from the book rather than the filename
  uint16_t parsed = 0;     // EPUB metadata reads performed by this build
  uint16_t metadataReused = 0;
  bool indexReplaced = false;
  bool ranksDegraded = false;
  bool dedupDegraded = false;
};

// Walk `rootPath`, write `/.crosspoint/library.idx`, and report what happened.
// The previous index, including its monotonic "recently added" counter, is read
// internally so callers cannot accidentally split one rebuild state across two
// file opens.
// `readMetadata` makes the walk prefer the title and author held inside each
// book over its filename. It reads an existing cache when available; otherwise
// it stops the normal EPUB parser at the end of <metadata>, before the manifest,
// without building the reader's spine, TOC, CSS, or section caches.
bool buildLibraryIndex(const char* rootPath, BuildStats& stats, bool readMetadata = false);

// Live index path, shared by the builder and activity.
const char* libraryIndexPath();

// A successful book transfer marks the retained index stale. The next Library
// entry rebuilds it through the normal reconciliation path.
bool markLibraryIndexDirty();
bool isLibraryIndexDirty();

// Whether `path` (a full path or a bare name) passes the walk's name filter: a
// book extension, and no hidden or system folder or file name.
bool isLibraryBookFile(std::string_view path);

// Whether `path` lies in a folder the Library never lists (fonts, dictionaries, plugins, sleep
// images): files there stay reachable from the file browser only.
bool isLibrarySkippedFolder(std::string_view path);

}  // namespace library
