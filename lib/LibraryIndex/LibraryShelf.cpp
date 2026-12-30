#include "LibraryShelf.h"

#include <Arduino.h>
#include <HalStorage.h>
#include <Logging.h>
#include <Memory.h>
#include <strings.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "LibraryBuilder.h"

namespace library {
namespace {
struct Header {
  char magic[4];
  uint32_t count;
  uint32_t checksum;
};
static_assert(sizeof(Header) == 12);

struct Paths {
  char live[64];
  char backup[68];
  char temp[68];

  bool init(const char* root) {
    const int size = snprintf(live, sizeof(live), "%s/library.books", root);
    if (size <= 0 || size >= static_cast<int>(sizeof(live))) return false;
    snprintf(backup, sizeof(backup), "%s.bak", live);
    snprintf(temp, sizeof(temp), "%s.tmp", live);
    return true;
  }
};

// replaceFile leaves the last committed version in .bak until publication completes.
bool recover(const Paths& files) {
  if (!Storage.exists(files.backup)) return true;
  if (Storage.exists(files.live) && !Storage.remove(files.live)) return false;
  return Storage.rename(files.backup, files.live);
}
}  // namespace

bool LibraryShelf::allocate(uint16_t capacity) {
  if (!capacity) return true;
  keys = makeUniqueNoThrow<uint64_t[]>(capacity);
  if (!keys) LOG_ERR("SHELF", "OOM: %u bytes", static_cast<unsigned>(capacity * sizeof(uint64_t)));
  return keys != nullptr;
}

bool LibraryShelf::load(const char* root, bool reserveOne) {
  Paths files;
  HalFile file;
  Header header{};
  if (!files.init(root) || !recover(files) || !Storage.openFileForRead("SHELF", files.live, file) ||
      file.read(&header, sizeof(header)) != sizeof(header) || memcmp(header.magic, "CPB1", 4) != 0 ||
      header.count > CLIX_MAX_RECORDS)
    return false;
  const auto bytes = header.count * sizeof(uint64_t);
  if (file.fileSize64() != sizeof(header) + bytes ||
      !allocate(header.count + (reserveOne && header.count < CLIX_MAX_RECORDS ? 1 : 0)) ||
      (bytes && file.read(keys.get(), bytes) != static_cast<int>(bytes)) ||
      fnv1a::hash(keys.get(), bytes) != header.checksum)
    return false;
  count = static_cast<uint16_t>(header.count);
  return true;
}

bool LibraryShelf::save(const char* root) const {
  Paths files;
  HalFile out;
  if (!files.init(root) || !Storage.openFileForWrite("SHELF", files.temp, out)) return false;
  const auto bytes = count * sizeof(uint64_t);
  const Header header{{'C', 'P', 'B', '1'}, count, fnv1a::hash(keys.get(), bytes)};
  if (out.write(reinterpret_cast<const uint8_t*>(&header), sizeof(header)) != sizeof(header) ||
      (bytes && out.write(reinterpret_cast<const uint8_t*>(keys.get()), bytes) != bytes) || !out.close())
    return false;
  return Storage.replaceFile(files.temp, files.live);
}

bool LibraryShelf::seed(const char* root, bool importExisting, void (*service)()) {
  Paths files;
  if (!files.init(root) || !recover(files)) return false;
  if (Storage.exists(files.live)) return true;

  // A failed exists() must never turn a private library into a full-card import.
  auto dir = Storage.open(root);
  if (!dir || !dir.isDirectory()) return false;
  auto name = makeUniqueNoThrow<char[]>(FAT_NAME_BYTES);
  if (!name) {
    LOG_ERR("SHELF", "OOM: profile entry name");
    return false;
  }
  for (auto entry = dir.openNextFile(); entry; entry = dir.openNextFile()) {
    if (service) service();
    if (!entry.getName(name.get(), FAT_NAME_BYTES)) return false;
    if (strcasecmp(name.get(), "library.books") == 0 || strcasecmp(name.get(), "library.books.bak") == 0) return false;
  }
  if (dir.getError() || dir.openNextFile() || dir.getError() || !dir.close()) return false;
  name.reset();
  if (importExisting) {
    if (!allocate(CLIX_MAX_RECORDS) || !collectBookHashes(keys.get(), count, service)) return false;
    std::sort(keys.get(), keys.get() + count);
    count = static_cast<uint16_t>(std::unique(keys.get(), keys.get() + count) - keys.get());
  }
  return save(root);
}

bool LibraryShelf::contains(std::string_view path) const {
  return count && std::binary_search(keys.get(), keys.get() + count, clixPathHash(path.data(), path.size()));
}

bool LibraryShelf::beginScan(const char* root) {
  if (!load(root)) return false;
  if (!count) return true;
  const size_t bytes = (count + 7) / 8;
  seen = makeUniqueNoThrow<uint8_t[]>(bytes);
  if (!seen) {
    LOG_ERR("SHELF", "OOM: %u scan bytes", static_cast<unsigned>(bytes));
    return false;
  }
  memset(seen.get(), 0, bytes);
  return true;
}

bool LibraryShelf::matchForScan(std::string_view path) {
  if (!count) return false;
  const auto hash = clixPathHash(path.data(), path.size());
  const auto i = std::lower_bound(keys.get(), keys.get() + count, hash) - keys.get();
  if (i == count || keys[i] != hash) return false;
  seen[i / 8] |= 1u << (i % 8);
  return true;
}

// Only after a complete root walk. A folder deletion must release its slots too.
bool LibraryShelf::pruneMissing(const char* root) {
  uint16_t kept = 0;
  for (uint16_t i = 0; i < count; ++i) {
    if (seen[i / 8] & (1u << (i % 8))) keys[kept++] = keys[i];
  }
  if (kept == count) return true;
  count = kept;
  return markLibraryIndexDirty(root) && save(root);
}

bool LibraryShelf::update(const char* root, std::string_view path, bool include) {
  if (!load(root, include)) return false;
  if (contains(path) == include) return true;
  if (include && count == CLIX_MAX_RECORDS) return false;
  const auto hash = clixPathHash(path.data(), path.size());
  auto* end = keys.get() + count;
  auto* slot = std::lower_bound(keys.get(), end, hash);
  if (include) {
    std::move_backward(slot, end, end + 1);
    *slot = hash;
    ++count;
  } else {
    std::move(slot + 1, end, slot);
    --count;
  }
  return markLibraryIndexDirty(root) && save(root);
}

bool LibraryShelf::renameBook(const char* root, std::string_view from, std::string_view to) {
  if (!load(root)) return false;
  if (!contains(from)) return true;
  auto* end = keys.get() + count;
  auto* slot = std::lower_bound(keys.get(), end, clixPathHash(from.data(), from.size()));
  *slot = clixPathHash(to.data(), to.size());
  std::sort(keys.get(), end);
  count = static_cast<uint16_t>(std::unique(keys.get(), end) - keys.get());
  return markLibraryIndexDirty(root) && save(root);
}

bool resolveDownloadPath(std::string& path) {
  if (!fitsLibraryIndex(path)) return false;
  auto name = makeUniqueNoThrow<char[]>(FAT_NAME_BYTES);
  if (!name) {
    LOG_ERR("SHELF", "OOM: download filename");
    return false;
  }
  size_t start = 1;
  for (;;) {
    const auto slash = path.find('/', start);
    const bool last = slash == std::string::npos;
    if (!last) path[slash] = 0;
    auto file = Storage.open(path.c_str());
    if (!last) path[slash] = '/';
    if (!file) return last && !Storage.exists(path.c_str()) && fitsLibraryIndex(path);
    if (file.isDirectory() == last || !file.getName(name.get(), FAT_NAME_BYTES)) return false;
    path.replace(start, slash - start, name.get());
    if (last) return fitsLibraryIndex(path);
    start += strlen(name.get()) + 1;
  }
}

DownloadInstall installDownload(const char* staged, const char* destination, void (*service)()) {
  if (!isLibraryBookFile(destination)) return DownloadInstall::Failed;
  if (!Storage.exists(destination)) {
    return Storage.rename(staged, destination) ? DownloadInstall::Added : DownloadInstall::Failed;
  }
  HalFile incoming, existing;
  if (!Storage.openFileForRead("SHELF", staged, incoming) || !Storage.openFileForRead("SHELF", destination, existing))
    return DownloadInstall::Failed;
  auto left = incoming.fileSize64();
  if (left != existing.fileSize64()) return DownloadInstall::Conflict;
  constexpr size_t CHUNK = 2048;
  auto buffer = makeUniqueNoThrow<uint8_t[]>(2 * CHUNK);
  if (!buffer) {
    LOG_ERR("SHELF", "OOM: %u comparison bytes", static_cast<unsigned>(2 * CHUNK));
    return DownloadInstall::Failed;
  }
  unsigned chunks = 0;
  while (left) {
    const size_t n = std::min<uint64_t>(CHUNK, left);
    if (incoming.read(buffer.get(), n) != static_cast<int>(n) ||
        existing.read(buffer.get() + CHUNK, n) != static_cast<int>(n))
      return DownloadInstall::Failed;
    if (memcmp(buffer.get(), buffer.get() + CHUNK, n) != 0) return DownloadInstall::Conflict;
    left -= n;
    if (++chunks % 32 == 0) delay(1);
    if (service) service();
  }
  return DownloadInstall::Reused;
}
}  // namespace library
