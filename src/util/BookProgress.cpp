#include "BookProgress.h"

#include <Epub.h>
#include <FsHelpers.h>
#include <HalStorage.h>
#include <Logging.h>
#include <MangaPanel.h>
#include <Memory.h>
#include <Xtc.h>

#include <algorithm>
#include <cstring>

#include "RemoteProgress.h"
#include "SyncedPosition.h"
#include "activities/home/EpubProgressUtil.h"
#include "activities/reader/ProgressFile.h"

namespace {
uint32_t readLe32(const uint8_t* p) {
  return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}

void writeLe32(uint8_t* p, const uint32_t value) {
  p[0] = value & 0xFF;
  p[1] = (value >> 8) & 0xFF;
  p[2] = (value >> 16) & 0xFF;
  p[3] = (value >> 24) & 0xFF;
}

// The reader's saved link back-stack (EpubReaderActivity::saveLinkStack()). After a reset, Back
// must not return to a page from before it.
void removeLinkStack(const std::string& cachePath) {
  const std::string linksPath = cachePath + "/links.bin";
  if (Storage.exists(linksPath.c_str())) Storage.remove(linksPath.c_str());
}
}  // namespace

int mangaProgressPercent(const std::string& path) {
  if (!manga::MangaBook::isMangaFolder(path)) return -1;
  const std::string cachePath = manga::MangaBook::cachePathFor(path);
  HalFile progressFile;
  uint8_t data[4];
  if (!ProgressFile::openForRead("PROG", cachePath, progressFile) || progressFile.read(data, 4) != 4) {
    return -1;
  }
  const uint32_t currentPage = readLe32(data);
  HalFile idxFile;
  uint8_t header[8];
  if (!Storage.openFileForRead("PROG", path + "/panels.idx", idxFile) || idxFile.read(header, 8) != 8) return -1;
  const uint32_t totalPages = readLe32(header + 4);
  if (totalPages == 0) return -1;
  const int percent =
      static_cast<int>(static_cast<float>(currentPage) / static_cast<float>(totalPages) * 100.0f + 0.5f);
  return std::clamp(percent, 0, 100);
}

std::string bookCachePath(const std::string& path) {
  const std::string hash = std::to_string(std::hash<std::string>{}(path));
  // TXT and Markdown are read through the EPUB pipeline, so their cache is an epub_ one too.
  if (FsHelpers::hasReflowableBookExtension(path)) return "/.crosspoint/epub_" + hash;
  if (FsHelpers::hasXtcExtension(path)) return "/.crosspoint/xtc_" + hash;
  if (manga::MangaBook::isMangaFolder(path)) return manga::MangaBook::cachePathFor(path);
  return {};
}

bool writePageProgress(const std::string& path, const uint32_t page) {
  const std::string cachePath = bookCachePath(path);
  if (cachePath.empty()) return false;
  if (FsHelpers::hasXtcExtension(path)) {
    uint8_t data[4];
    writeLe32(data, page);
    return ProgressFile::writeAtomic(cachePath, data, sizeof(data));
  }
  if (!manga::MangaBook::isMangaFolder(path)) return false;
  // MangaReaderActivity's record: page, panel (-1, the full page), panels-only flag (kept).
  uint8_t data[7] = {};
  {
    HalFile f;
    if (ProgressFile::openForRead("PROG", cachePath, f)) f.read(data, sizeof(data));
  }
  writeLe32(data, page);
  const int16_t fullPage = -1;
  memcpy(data + 4, &fullPage, sizeof(fullPage));
  if (!Storage.exists(cachePath.c_str()) && !Storage.mkdir(cachePath.c_str())) return false;
  return ProgressFile::writeAtomic(cachePath, data, sizeof(data));
}

bool readPageProgress(const std::string& path, uint32_t& page) {
  const std::string cachePath = bookCachePath(path);
  if (cachePath.empty() || (!FsHelpers::hasXtcExtension(path) && !manga::MangaBook::isMangaFolder(path))) return false;
  HalFile f;
  uint8_t data[4];
  if (!ProgressFile::openForRead("PROG", cachePath, f) || f.read(data, sizeof(data)) != sizeof(data)) {
    return false;
  }
  page = static_cast<uint32_t>(data[0]) | (static_cast<uint32_t>(data[1]) << 8) |
         (static_cast<uint32_t>(data[2]) << 16) | (static_cast<uint32_t>(data[3]) << 24);
  return true;
}

namespace {
// The progress record every reader and both grids read as 100%. False when the book's cache cannot say
// where its end is: never opened, or laid out by an older firmware.
bool writeFinishedProgress(const std::string& path, const std::string& cachePath) {
  if (!Storage.exists(cachePath.c_str())) return false;

  if (manga::MangaBook::isMangaFolder(path)) {
    // Manga progress is the current page; the last page is the finished state.
    HalFile idxFile;
    uint8_t header[8];
    if (!Storage.openFileForRead("PROG", path + "/panels.idx", idxFile) || idxFile.read(header, 8) != 8) return false;
    const uint32_t totalPages = readLe32(header + 4);
    if (totalPages == 0) return false;
    // One past the last page: the grids read it as 100%, and the reader opens on the last page.
    return writePageProgress(path, totalPages);
  }

  if (FsHelpers::hasReflowableBookExtension(path)) {
    // Byte 8 is the book percent every reader of this record honours; spine and page are set
    // past the last section so the legacy computation lands on 100 as well.
    auto epub = makeUniqueNoThrow<Epub>(path, "/.crosspoint");
    if (!epub || !epub->load(false, true) || epub->getSpineItemsCount() <= 0) return false;
    const uint16_t spine = static_cast<uint16_t>(epub->getSpineItemsCount());
    uint8_t data[9] = {static_cast<uint8_t>(spine & 0xFF),
                       static_cast<uint8_t>(spine >> 8),
                       0,
                       0,
                       0,
                       0,
                       0xFF,  // vertical override: unset
                       0xFF,  // furigana override: unset
                       100};
    return ProgressFile::writeAtomic(cachePath, data, sizeof(data));
  }

  // XTC and TXT both store a single page counter; their last page is the finished state.
  uint32_t lastPage = 0;
  if (FsHelpers::hasXtcExtension(path)) {
    auto xtc = makeUniqueNoThrow<Xtc>(path, "/.crosspoint");
    if (!xtc || !xtc->load() || xtc->getPageCount() == 0) return false;
    lastPage = xtc->getPageCount();
  } else {
    HalFile index;
    uint8_t header[30];
    if (!Storage.openFileForRead("PROG", cachePath + "/index.bin", index) ||
        index.read(header, sizeof(header)) != sizeof(header))
      return false;
    const uint32_t pages = readLe32(header + 26);
    if (pages == 0) return false;
    lastPage = pages - 1;
  }
  uint8_t data[4];
  writeLe32(data, lastPage);
  return ProgressFile::writeAtomic(cachePath, data, sizeof(data));
}
}  // namespace

bool markBookRead(const std::string& path) {
  const std::string cachePath = bookCachePath(path);
  if (cachePath.empty()) return false;
  removeLinkStack(cachePath);
  syncedPosition::dismiss(path);  // a position from elsewhere must not undo the choice on the next open
  // Without a record to write, the progress index holds it.
  return writeFinishedProgress(path, cachePath) || remoteProgress::markRead(path);
}

bool markBookUnread(const std::string& path) {
  const std::string cachePath = bookCachePath(path);
  if (cachePath.empty()) return false;
  remoteProgress::forget(path);
  syncedPosition::dismiss(path);
  removeLinkStack(cachePath);
  const std::string progressPath = cachePath + "/progress.bin";
  // The copy a power cut can leave mid-save goes too, or reading the book would put it back.
  const std::string backupPath = progressPath + ".bak";
  if (Storage.exists(backupPath.c_str()) && !Storage.remove(backupPath.c_str())) return false;
  // Absent already counts as unread, so a book that was never opened is not an error.
  if (!Storage.exists(progressPath.c_str())) return true;
  return Storage.remove(progressPath.c_str());
}

int xtcProgressPercent(const std::string& path) {
  if (!FsHelpers::hasXtcExtension(path)) return -1;
  HalFile progressFile;
  uint8_t data[4];
  if (!ProgressFile::openForRead("PROG", bookCachePath(path), progressFile) ||
      progressFile.read(data, sizeof(data)) != sizeof(data)) {
    return -1;
  }
  const uint32_t page = readLe32(data);
  HalFile xtcFile;
  uint8_t header[8];
  if (!Storage.openFileForRead("PROG", path, xtcFile) || xtcFile.read(header, sizeof(header)) != sizeof(header)) {
    return -1;
  }
  const uint32_t pageCount = header[6] | (header[7] << 8);  // XtcHeader::pageCount at offset 0x06
  if (pageCount == 0) return -1;
  if (page >= pageCount) return 100;
  // The XTC reader's own count: the page on screen is read.
  return static_cast<int>((page + 1) * 100 / pageCount);
}

int loadOwnBookProgress(const std::string& path) {
  if (FsHelpers::hasReflowableBookExtension(path)) {
    // From the cache alone, without opening the book: opening re-reads the metadata cache, which
    // stalled Home for seconds per cover.
    return EpubProgress::percentFromCache(bookCachePath(path), "PROG");
  }
  if (FsHelpers::hasXtcExtension(path)) return xtcProgressPercent(path);
  return mangaProgressPercent(path);
}

int badgePercent(const std::string& path, const int percent) {
  return percent < 0 && !bookCachePath(path).empty() ? 0 : percent;
}

int loadBadgeProgress(const std::string& path) { return badgePercent(path, loadBookProgress(path)); }

int loadBookProgress(const std::string& path) {
  const int percent = loadOwnBookProgress(path);
  return std::max(percent, remoteProgress::percent(path));
}
