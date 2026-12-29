#include "FlashBlobCache.h"

#if defined(FLASH_BLOB_CACHE_EXTERNAL_BACKEND) || \
    (defined(ESP_PLATFORM) && !defined(SIMULATOR) && !defined(BOARD_HAS_PSRAM))
#define CROSSPOINT_FLASH_BLOBS 1
#else
#define CROSSPOINT_FLASH_BLOBS 0
#endif

#if CROSSPOINT_FLASH_BLOBS

#include <Fnv1a.h>
#include <Logging.h>
#include <Memory.h>

#include <algorithm>
#include <atomic>
#include <cstring>

// Partition access. The device build maps these onto esp_partition; a host
// test can supply its own by defining FLASH_BLOB_CACHE_EXTERNAL_BACKEND.
namespace FlashBlobCache::backend {
bool open(uint32_t* size);
bool read(uint32_t offset, void* buf, uint32_t length);
bool erase(uint32_t offset, uint32_t length);
bool write(uint32_t offset, const void* buf, uint32_t length);
const uint8_t* map(uint32_t offset, uint32_t length, uint32_t* handle);
void unmap(uint32_t handle);
}  // namespace FlashBlobCache::backend

#ifndef FLASH_BLOB_CACHE_EXTERNAL_BACKEND
#include <esp_partition.h>

namespace FlashBlobCache::backend {
namespace {
const esp_partition_t* partition = nullptr;
}

bool open(uint32_t* size) {
  if (partition == nullptr) {
    partition = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, nullptr);
  }
  if (partition == nullptr) return false;
  *size = partition->size;
  return true;
}
bool read(const uint32_t offset, void* buf, const uint32_t length) {
  return esp_partition_read(partition, offset, buf, length) == ESP_OK;
}
bool erase(const uint32_t offset, const uint32_t length) {
  return esp_partition_erase_range(partition, offset, length) == ESP_OK;
}
bool write(const uint32_t offset, const void* buf, const uint32_t length) {
  return esp_partition_write(partition, offset, buf, length) == ESP_OK;
}
const uint8_t* map(const uint32_t offset, const uint32_t length, uint32_t* handle) {
  const void* ptr = nullptr;
  esp_partition_mmap_handle_t h;
  if (esp_partition_mmap(partition, offset, length, ESP_PARTITION_MMAP_DATA, &ptr, &h) != ESP_OK) return nullptr;
  *handle = static_cast<uint32_t>(h);
  return static_cast<const uint8_t*>(ptr);
}
void unmap(const uint32_t handle) { esp_partition_munmap(static_cast<esp_partition_mmap_handle_t>(handle)); }
}  // namespace FlashBlobCache::backend
#endif

namespace FlashBlobCache {
namespace {

constexpr uint32_t kMagic = 0x33465043;  // CPF3. Earlier fixed slots can be discarded.
constexpr uint32_t kSector = 4096;
constexpr unsigned kEntries = 20;  // Two collections and ten script tables fit in the directory.
constexpr unsigned kLive = 12;     // Two five-index families and two active shapers.
constexpr unsigned kFailed = 8;
constexpr uint32_t rounded(uint32_t n) { return (n + kSector - 1) & ~(kSector - 1); }

struct Entry {
  uint32_t key;
  uint32_t length;
  uint32_t start;

  uint32_t end() const { return start + rounded(length); }
  bool overlaps(uint32_t at, uint32_t bytes) const { return at < end() && start < at + bytes; }
};

struct Mapping {
  const uint8_t* data;
  uint32_t handle;
  Entry entry;
  uint16_t references;
};
Mapping gMappings[kLive] = {};
uint8_t gMappingCount = 0;
uint32_t gCapacity = 0;
bool gChecked = false;

// Avoid erasing flash on each retry of a damaged file. A registry refresh allows a new attempt.
uint32_t gRejected[kFailed] = {};
uint8_t gNext = 0;
std::atomic<bool> gRetry{false};

void rememberRejected(const uint32_t key) {
  gRejected[gNext] = key;
  gNext = (gNext + 1) % kFailed;
}

uint32_t contentKey(const uint8_t* data, const uint32_t length) { return fnv1a::hash(data, length) | 1u; }

bool inUse(const Entry& entry) {
  for (unsigned i = 0; i < gMappingCount; ++i) {
    if (gMappings[i].entry.overlaps(entry.start, entry.length)) return true;
  }
  return false;
}

// Entries run from oldest to newest. One sector holds the directory, followed by
// consecutive sectors for each table. Small script tables share the space left by indexes.
struct Directory {
  uint32_t magic;
  unsigned count;
  Entry entries[kEntries];
  uint32_t checksum;

  uint32_t digest() const { return contentKey(reinterpret_cast<const uint8_t*>(this), offsetof(Directory, checksum)); }

  bool valid() const {
    if (magic != kMagic || count > kEntries || checksum != digest()) return false;
    for (unsigned i = 0; i < count; ++i) {
      const auto& e = entries[i];
      if (!e.key || !e.length || e.length > MAX_BLOB_BYTES || e.start < kSector || e.start % kSector ||
          e.start > gCapacity - rounded(e.length))
        return false;
    }
    return true;
  }

  // A failed directory write can leave a live mapping out of the directory.
  uint32_t findSpace(uint32_t bytes, uint32_t limit, bool liveOnly = false) const {
    uint32_t at = kSector;
    while (at + bytes <= limit) {
      const auto first = at;
      for (unsigned i = 0; !liveOnly && i < count; ++i) {
        if (entries[i].overlaps(at, bytes)) at = entries[i].end();
      }
      for (unsigned i = 0; i < gMappingCount; ++i) {
        const auto& e = gMappings[i].entry;
        if (e.overlaps(at, bytes)) at = e.end();
      }
      if (first == at) return at;
    }
    return 0;
  }

  uint32_t reserve(uint32_t length, Kind kind) {
    // Keep two contiguous shaping slots when placing long-lived indexes. An
    // unusually large family can still use the tail if the rest is pinned.
    const auto bytes = rounded(length);
    const auto indexEnd = gCapacity - 2 * MAX_BLOB_BYTES;
    const bool fits = kind == Kind::FontIndex && findSpace(bytes, indexEnd, true);
    const auto limit = fits ? indexEnd : gCapacity;
    for (;;) {
      if (count < kEntries) {
        const auto start = findSpace(bytes, limit);
        if (start) return start;
      }
      unsigned oldest = 0;
      while (oldest < count && inUse(entries[oldest])) ++oldest;
      if (oldest == count) return 0;
      --count;
      memmove(entries + oldest, entries + oldest + 1, (count - oldest) * sizeof(Entry));
    }
  }
};
static_assert(sizeof(Directory) < 256);

const uint8_t* mapVerified(const Entry& entry) {
  uint32_t handle = 0;
  const uint8_t* data = backend::map(entry.start, entry.length, &handle);
  if (!data) return nullptr;
  if (contentKey(data, entry.length) != entry.key) {
    backend::unmap(handle);
    return nullptr;
  }
  gMappings[gMappingCount++] = Mapping{data, handle, entry, 1};
  return data;
}

bool copyIn(const Entry& entry, Reader read, void* ctx, uint8_t* chunk) {
  if (!backend::erase(entry.start, rounded(entry.length))) return false;
  for (uint32_t done = 0; done < entry.length;) {
    const uint32_t n = std::min(entry.length - done, COPY_BYTES);
    if (!read(ctx, done, chunk, n) || !backend::write(entry.start + done, chunk, n)) return false;
    done += n;
  }
  return true;
}

}  // namespace

const uint8_t* acquire(const uint32_t key, const uint32_t length, const Reader read, void* ctx, const Kind kind) {
  if (!canHold(key, length)) return nullptr;
  for (unsigned i = 0; i < gMappingCount; ++i) {
    auto& m = gMappings[i];
    if (m.entry.key != key || m.entry.length != length) continue;
    if (m.references == UINT16_MAX) return nullptr;
    ++m.references;
    return m.data;
  }
  if (gMappingCount == kLive) return nullptr;

  Directory dir{};
  if (!backend::read(0, &dir, sizeof(dir))) return nullptr;
  if (!dir.valid()) {
    dir = {};
    dir.magic = kMagic;
  }
  for (unsigned i = 0; i < dir.count; ++i) {
    const auto& entry = dir.entries[i];
    if (entry.key != key || entry.length != length || inUse(entry)) continue;
    if (const auto* data = mapVerified(entry)) return data;
  }

  const uint32_t start = dir.reserve(length, kind);
  if (!start) return nullptr;
  Entry entry{key, length, start};
  {
    auto chunk = makeUniqueNoThrow<uint8_t[]>(COPY_BYTES);
    if (!chunk) {
      LOG_ERR("FBC", "OOM: %u-byte copy buffer", COPY_BYTES);
      return nullptr;
    }
    LOG_DBG("FBC", "Copying %u-byte font table to flash at %u", length, start);
    if (!copyIn(entry, read, ctx, chunk.get())) {
      LOG_ERR("FBC", "Flash copy at %u failed", start);
      rememberRejected(key);
      return nullptr;
    }
  }
  const auto* data = mapVerified(entry);
  if (!data) {
    LOG_ERR("FBC", "Verification at %u failed after copy", start);
    rememberRejected(key);
    return nullptr;
  }
  dir.entries[dir.count++] = entry;
  dir.checksum = dir.digest();
  if (!backend::erase(0, kSector) || !backend::write(0, &dir, sizeof(dir))) {
    LOG_ERR("FBC", "Flash directory update failed");
  }
  return data;
}

void retryFailedCopies() { gRetry.store(true, std::memory_order_release); }

bool canHold(const uint32_t key, const uint32_t length) {
  if (!key || !length || length > MAX_BLOB_BYTES) return false;
  if (!gChecked) {
    uint32_t size = 0;
    if (backend::open(&size) && size >= 2 * MAX_BLOB_BYTES + kSector) gCapacity = size - size % kSector;
    if (!gCapacity) LOG_ERR("FBC", "No usable flash cache (%u bytes)", size);
    gChecked = true;
  }
  if (gRetry.exchange(false, std::memory_order_acquire)) memset(gRejected, 0, sizeof(gRejected));
  for (auto failed : gRejected) {
    if (failed == key) return false;
  }
  return gCapacity != 0;
}

void release(void* data) {
  for (uint8_t i = 0; i < gMappingCount; i++) {
    if (gMappings[i].data != data) continue;
    if (--gMappings[i].references) return;
    backend::unmap(gMappings[i].handle);
    gMappings[i] = gMappings[--gMappingCount];
    return;
  }
}

}  // namespace FlashBlobCache

#else

namespace FlashBlobCache {
const uint8_t* acquire(uint32_t, uint32_t, Reader, void*, Kind) { return nullptr; }
void release(void*) {}
void retryFailedCopies() {}
bool canHold(uint32_t, uint32_t) { return false; }
}  // namespace FlashBlobCache

#endif
