#include "InkFont.h"

#include <FlashBlobCache.h>
#include <Fnv1a.h>
#include <HalMemory.h>
#include <Logging.h>
#include <Memory.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <memory>
#include <utility>

namespace {
using Header = std::array<uint8_t, FIN_PACK_HEADER>;
constexpr uint32_t PREFIX = 16;  // File ID and checksum precede the hashed payload
static_assert(FIN_PACK_LIMIT <= FlashBlobCache::MAX_BLOB_BYTES);

bool readHeader(HalFile& file, Header& head, uint32_t& size, uint32_t& checksum) {
  const auto length = file.fileSize64();
  if (length < head.size() || length > FIN_PACK_LIMIT || !file.seek(0) ||
      file.read(head.data(), head.size()) != static_cast<int>(head.size()))
    return false;
  size = static_cast<uint32_t>(length);
  return fin_pack_header(head.data(), size, &checksum);
}

bool readPayload(void* ctx, uint32_t offset, uint8_t* dest, uint32_t count) {
  auto& file = *static_cast<HalFile*>(ctx);
  return file.seek(PREFIX + offset) && file.read(dest, count) == static_cast<int>(count);
}
}  // namespace

struct InkFont::File {
  FinPack pack{};
  const uint8_t* payload = nullptr;
  HalMemory::PsramBuffer ram;
  // Load and release are serialized with the renderer and FlashBlobCache.
  static inline std::array<std::unique_ptr<File>, 8> slots{};
  uint32_t bytes = 0;
  uint32_t users = 0;
  uint8_t slot = 0;

  ~File() {
    if (payload && !ram) FlashBlobCache::release(const_cast<uint8_t*>(payload));
  }

  bool map(HalFile& file, const Header& head, uint32_t size, uint32_t checksum) {
    bytes = size - PREFIX;
    payload = FlashBlobCache::acquire(checksum, bytes, readPayload, &file, FlashBlobCache::Kind::FontIndex);
    if (!payload) {
      ram = HalMemory::allocatePsram(bytes);
      if (!ram) {
        LOG_ERR("INK", "Cannot map %u bytes in flash or PSRAM", static_cast<unsigned>(bytes));
        return false;
      }
      if (!readPayload(&file, 0, ram.get(), bytes)) return false;
      payload = ram.get();
    }
    return fin_pack_bind(&pack, head.data(), payload, size);
  }
};

InkFont::~InkFont() {
  if (file_ && --file_->users == 0) {
    File::slots[file_->slot].reset();
  }
}

bool InkFont::supports(HalFile& file) {
  Header head;
  uint32_t size, checksum;
  if (!readHeader(file, head, size, checksum)) return false;

  // Reject a damaged upload before it can replace an installed family.
  uint32_t hash = fnv1a::hash(head.data() + PREFIX, head.size() - PREFIX);
  uint8_t buffer[192];
  for (uint32_t at = head.size(); at < size;) {
    const auto count = std::min<uint32_t>(size - at, sizeof(buffer));
    if (file.read(buffer, count) != static_cast<int>(count)) return false;
    hash = fnv1a::hash(buffer, count, hash);
    at += count;
  }
  if ((hash | 1u) != checksum) return false;
  // A new install can retry a failed copy. Ordinary book opens stay throttled.
  FlashBlobCache::retryFailedCopies();
  File candidate;
  if (!candidate.map(file, head, size, checksum)) return false;
  // A cache hit must match the upload even if two files share a checksum.
  if (candidate.ram) return true;
  for (uint32_t at = 0; at < candidate.bytes;) {
    const auto count = std::min<uint32_t>(candidate.bytes - at, sizeof(buffer));
    if (!readPayload(&file, at, buffer, count) || memcmp(candidate.payload + at, buffer, count)) return false;
    at += count;
  }
  return true;
}

bool InkFont::load(const char* path, const uint8_t points, builtinFonts::Use use) {
  if (!path || file_ || points < INKFONT_MIN_POINT_SIZE || points > INKFONT_MAX_POINT_SIZE) return false;
  HalFile input;
  Header head;
  uint32_t size, checksum;
  if (!Storage.openFileForRead("INK", path, input) || !readHeader(input, head, size, checksum)) return false;

  unsigned slot = File::slots.size();
  for (unsigned i = 0; i < File::slots.size(); ++i) {
    File* known = File::slots[i].get();
    if (!known) {
      slot = i;
      continue;
    }
    if (known->pack.checksum != checksum) continue;
    if (known->bytes != size - PREFIX || memcmp(known->payload, head.data() + PREFIX, head.size() - PREFIX))
      return false;
    file_ = known;
    break;
  }
  if (!file_) {
    if (slot == File::slots.size()) return false;
    auto opened = makeUniqueNoThrow<File>();
    if (!opened) {
      LOG_ERR("INK", "Cannot allocate %u bytes for the font mapping", static_cast<unsigned>(sizeof(File)));
      return false;
    }
    if (!opened->map(input, head, size, checksum)) {
      LOG_ERR("INK", "Could not map neural pack %s", path);
      return false;
    }
    // The previous owner of this slot may still have cached masks and advances.
    builtinFonts::releaseLetters();
    opened->slot = static_cast<uint8_t>(slot);
    File::slots[slot] = std::move(opened);
    file_ = File::slots[slot].get();
  }
  ++file_->users;
  hash_ = checksum;
  for (uint8_t i = 0; i < STYLES; ++i) {
    auto& style = styles_[i];
    builtinFonts::cardFace(style.face, style.data, file_->pack, file_->slot, points, i, use);
  }
  return true;
}
