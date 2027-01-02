#include "ModuleImage.h"

#if CROSSPOINT_BOOK_MODULES

#include <HalStorage.h>
#include <Logging.h>
#include <esp_cache.h>
#include <esp_heap_caps.h>
#include <esp_rom_crc.h>
#include <soc/ext_mem_defs.h>

#include <cstring>

namespace {

constexpr const char* TAG = "MOD";
constexpr const char* MODULE_DIRS[] = {"/modules/", "/.crosspoint/modules/"};
constexpr size_t PSRAM_RESERVE = 256 * 1024;  // never given to a module

#if CONFIG_IDF_TARGET_ESP32S3
constexpr uint16_t ARCH = CPM_ARCH_ESP32S3;
// The same PSRAM page appears at a fixed distance on the instruction bus.
constexpr uint32_t INSTRUCTION_BUS_OFFSET = SOC_IROM_LOW - SOC_DROM_LOW;
#elif CONFIG_IDF_TARGET_ESP32S31
constexpr uint16_t ARCH = CPM_ARCH_ESP32S31;
constexpr uint32_t INSTRUCTION_BUS_OFFSET = 0;
#if CONFIG_ESP_SYSTEM_PMP_IDRAM_SPLIT
#error "This option forbids code in PSRAM that is also written as data"
#endif
#endif

// The module owns these blocks and releases them, at the latest in shutdown().
void* hostAlloc(const size_t bytes) {
  constexpr uint32_t CAPS = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
  const size_t left = heap_caps_get_free_size(CAPS);
  return left > PSRAM_RESERVE && bytes < left - PSRAM_RESERVE ? heap_caps_malloc(bytes, CAPS) : nullptr;
}
void hostRelease(void* block) { heap_caps_free(block); }
void hostLog(const char* message) { LOG_INF(TAG, "%s", message); }

bool headerIsUsable(const CpmFileHeader& header, const uint16_t abiVersion, const uint32_t fileBytes) {
  const uint64_t expected = sizeof(header) + uint64_t{header.imageBytes} + uint64_t{header.relocCount} * 4;
  return header.magic == CPM_FILE_MAGIC && header.abiVersion == abiVersion && header.arch == ARCH &&
         expected == fileBytes && header.imageBytes % 4 == 0 && header.imageBytes <= header.memoryBytes &&
         header.memoryBytes <= CPM_MAX_MEMORY_BYTES && header.entryOffset < header.imageBytes &&
         memchr(header.name, 0, sizeof(header.name)) && memchr(header.version, 0, sizeof(header.version));
}

bool readUsableHeader(HalFile& file, const uint16_t abiVersion, CpmFileHeader& header) {
  return file.read(&header, sizeof(header)) == sizeof(header) && headerIsUsable(header, abiVersion, file.size());
}

}  // namespace

std::string ModuleImage::findFile(const char* name) {
  for (const char* dir : MODULE_DIRS) {
    std::string path = std::string(dir) + name + ".cpm";
    if (Storage.exists(path.c_str())) return path;
  }
  return "";
}

bool ModuleImage::readHeader(const std::string& path, const uint16_t abiVersion, CpmFileHeader& header) {
  HalFile file;
  return Storage.openFileForRead(TAG, path, file) && readUsableHeader(file, abiVersion, header);
}

CpmHost ModuleImage::makeHost(const uint16_t abiVersion, bool (*const shouldStop)(void* ctx), void* const ctx) {
  return {abiVersion, hostAlloc, hostRelease, hostLog, shouldStop, ctx};
}

ModuleImage::Error ModuleImage::load(const std::string& path, const uint16_t abiVersion) {
  HalFile file;
  CpmFileHeader header;
  if (!Storage.openFileForRead(TAG, path, file)) return Error::ReadError;
  if (!readUsableHeader(file, abiVersion, header)) {
    LOG_ERR(TAG, "%s was built for another firmware or is damaged", path.c_str());
    return Error::Incompatible;
  }

  // Whole cache lines, so the sync below never touches a neighbor's data.
  constexpr size_t CACHE_LINE = 64;
  static_assert(CPM_IMAGE_ALIGNMENT % CACHE_LINE == 0);
  const size_t bytes = (size_t{header.memoryBytes} + CACHE_LINE - 1) & ~(CACHE_LINE - 1);
  const size_t relocBytes = size_t{header.relocCount} * sizeof(uint32_t);
  image.reset(
      static_cast<uint8_t*>(heap_caps_aligned_alloc(CPM_IMAGE_ALIGNMENT, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)));
  const auto relocations = HalMemory::allocatePsram(relocBytes + 1);
  if (!image || !relocations) {
    LOG_ERR(TAG, "OOM: module image, %u bytes", static_cast<unsigned>(bytes + relocBytes));
    return Error::OutOfMemory;
  }

  uint8_t* base = image.get();
  if (file.read(base, header.imageBytes) != static_cast<int>(header.imageBytes) ||
      file.read(relocations.get(), relocBytes) != static_cast<int>(relocBytes)) {
    return Error::ReadError;
  }
  uint32_t crc = esp_rom_crc32_le(0, base, header.imageBytes);
  crc = esp_rom_crc32_le(crc, relocations.get(), relocBytes);
  if (crc != header.crc32) {
    LOG_ERR(TAG, "%s: checksum mismatch", path.c_str());
    return Error::Incompatible;
  }
  memset(base + header.imageBytes, 0, bytes - header.imageBytes);

  const uint32_t delta = reinterpret_cast<uint32_t>(base) - header.linkBase;
  if (delta % CPM_IMAGE_ALIGNMENT) return Error::Incompatible;
  const auto* offsets = reinterpret_cast<const uint32_t*>(relocations.get());
  for (uint32_t i = 0; i < header.relocCount; i++) {
    if (offsets[i] > header.imageBytes - sizeof(uint32_t)) return Error::Incompatible;
    uint32_t word;
    memcpy(&word, base + offsets[i], sizeof(word));
    word += delta;
    memcpy(base + offsets[i], &word, sizeof(word));
  }

  // Code was written as data: push it to PSRAM, then drop what the instruction cache holds for that range.
  auto* code = reinterpret_cast<void*>(reinterpret_cast<uint32_t>(base) + INSTRUCTION_BUS_OFFSET);
  if (esp_cache_msync(base, bytes, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_TYPE_DATA) != ESP_OK ||
      esp_cache_msync(code, bytes, ESP_CACHE_MSYNC_FLAG_DIR_M2C | ESP_CACHE_MSYNC_FLAG_TYPE_INST) != ESP_OK) {
    LOG_ERR(TAG, "Cache sync failed");
    return Error::Incompatible;
  }
  entry = static_cast<uint8_t*>(code) + header.entryOffset;
  return Error::None;
}

#endif
