#include "SourceStamp.h"

#include <HalStorage.h>
#include <Logging.h>
#include <Memory.h>

#include <cstring>

namespace {

constexpr uint32_t STAMP_MAGIC = 0x31435253;  // "SRC1"
constexpr size_t STAMP_BYTES = 16;            // magic u32, size u64, mtime u32

struct Stamp {
  uint64_t size = 0;
  uint32_t mtime = 0;
  bool operator==(const Stamp& o) const { return size == o.size && mtime == o.mtime; }
};

std::string stampPath(const std::string& cachePath) { return cachePath + "/source.bin"; }

void encode(const Stamp& s, uint8_t (&buf)[STAMP_BYTES]) {
  memcpy(buf, &STAMP_MAGIC, 4);
  memcpy(buf + 4, &s.size, 8);
  memcpy(buf + 12, &s.mtime, 4);
}

enum class StampRead { Absent, Unreadable, Ok };

// A stamp that is short or carries the wrong magic counts as absent, so a torn
// write is adopted instead of being read as a zero-size book. One that exists
// but cannot be opened or read says nothing about the cache, so it is
// unreadable rather than absent and is never silently replaced.
StampRead readStamp(const std::string& cachePath, Stamp& out) {
  const std::string path = stampPath(cachePath);
  if (!Storage.exists(path.c_str())) return StampRead::Absent;
  HalFile f;
  if (!Storage.openFileForRead("SRC", path, f)) return StampRead::Unreadable;
  uint8_t buf[STAMP_BYTES];
  const int n = f.read(buf, sizeof(buf));
  if (n < 0) return StampRead::Unreadable;
  if (n != static_cast<int>(sizeof(buf))) return StampRead::Absent;
  uint32_t magic;
  memcpy(&magic, buf, 4);
  if (magic != STAMP_MAGIC) return StampRead::Absent;
  memcpy(&out.size, buf + 4, 8);
  memcpy(&out.mtime, buf + 12, 4);
  return StampRead::Ok;
}

void writeStamp(const std::string& cachePath, const Stamp& s) {
  const std::string path = stampPath(cachePath);
  uint8_t buf[STAMP_BYTES];
  encode(s, buf);
  bool ok = false;
  {
    HalFile f;
    if (Storage.openFileForWrite("SRC", path, f)) ok = f.write(buf, sizeof(buf)) == sizeof(buf) && f.close();
  }
  if (!ok) {
    LOG_ERR("SRC", "Could not write %s", path.c_str());
    Storage.remove(path.c_str());
  }
}

bool startsWith(std::string_view s, std::string_view p) { return s.substr(0, p.size()) == p; }

// Returns false if any derived entry is still there afterwards.
//
// Entries are collected a batch at a time with the directory closed before
// anything is removed, so memory stays bounded for a cache with thousands of
// extracted images. Every pass removes its whole batch or gives up, so the
// loop ends.
bool clearDerived(const std::string& cachePath) {
  constexpr size_t BATCH = 32;
  struct Entry {
    char name[64];
    bool isDir;
  };
  // About 2 KB: on the heap, since reader task stacks are small.
  auto batch = makeUniqueNoThrow<Entry[]>(BATCH);
  if (!batch) {
    LOG_ERR("SRC", "OOM: cache cleanup batch");
    return false;
  }
  for (;;) {
    size_t count = 0;
    bool more = false;
    {
      HalFile dir = Storage.open(cachePath.c_str());
      if (!dir || !dir.isDirectory()) return false;
      char name[128];
      for (HalFile entry = dir.openNextFile(); entry; entry = dir.openNextFile()) {
        // Derived names are all short; a longer one is never derived.
        if (entry.getName(name, sizeof(name)) >= sizeof(Entry::name)) continue;
        const bool isDir = entry.isDirectory();
        if (!SourceStamp::isDerived(name, isDir)) continue;
        if (count == BATCH) {
          more = true;
          break;
        }
        strcpy(batch[count].name, name);
        batch[count].isDir = isDir;
        count++;
      }
    }
    size_t removed = 0;
    for (size_t i = 0; i < count; i++) {
      const std::string path = cachePath + "/" + batch[i].name;
      if (batch[i].isDir) {
        Storage.removeDir(path.c_str());
      } else {
        Storage.remove(path.c_str());
      }
      if (Storage.exists(path.c_str())) {
        LOG_ERR("SRC", "Could not remove %s", path.c_str());
      } else {
        removed++;
      }
    }
    if (removed < count) return false;
    if (!more) return true;
  }
}

}  // namespace

namespace SourceStamp {

// Files and directories rebuilt from the book. Anything else (progress.bin,
// links.bin, plugin state) is the reader's and stays.
bool isDerived(const std::string_view name, const bool isDirectory) {
  if (isDirectory) return name == "sections" || name == "html";
  // md_retry.bin counts Markdown low-memory retries for this version of the file (Txt.cpp).
  return name == "book.bin" || name == ".items.bin" || name == ".tmp.css" || name == "css_fonts.cache" ||
         name == "md_retry.bin" || startsWith(name, "css_rules.cache") || startsWith(name, "img_") ||
         startsWith(name, "thumb_") || startsWith(name, "cover") || startsWith(name, ".cover");
}

bool refresh(const std::string& bookPath, const std::string& cachePath, const bool create) {
  const bool cached = Storage.exists(cachePath.c_str());
  if (!cached && !create) return true;
  Stamp now;
  {
    HalFile book;
    // Without the book there is nothing to compare; opening it fails later anyway.
    if (!Storage.openFileForRead("SRC", bookPath, book)) return true;
    now.size = book.fileSize64();
    now.mtime = book.modificationTime();
  }
  if (!cached && !Storage.mkdir(cachePath.c_str())) return true;
  Stamp saved;
  const StampRead read = readStamp(cachePath, saved);
  if (read == StampRead::Ok && saved == now) return true;
  if (read != StampRead::Absent) {
    if (read == StampRead::Ok) {
      LOG_INF("SRC", "Book changed since it was cached, rebuilding: %s", bookPath.c_str());
    } else {
      LOG_ERR("SRC", "Unreadable stamp, rebuilding: %s", bookPath.c_str());
    }
    // Keep the old stamp until the stale files are really gone.
    if (!clearDerived(cachePath)) return false;
  }
  writeStamp(cachePath, now);
  return true;
}

}  // namespace SourceStamp
