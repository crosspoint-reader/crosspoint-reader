#include "BookModule.h"

#if CROSSPOINT_BOOK_MODULES

#include <FsHelpers.h>
#include <HalMemory.h>
#include <Logging.h>
#include <Memory.h>
#include <esp_cache.h>
#include <esp_heap_caps.h>
#include <esp_rom_crc.h>
#include <freertos/FreeRTOS.h>
#include <freertos/idf_additions.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <soc/ext_mem_defs.h>

#include <algorithm>
#include <cstring>

namespace {

constexpr const char* TAG = "MOD";
constexpr const char* MODULE_DIRS[] = {"/modules/", "/.crosspoint/modules/"};
constexpr const char* INDEX_FILE = "/module.idx";
constexpr uint32_t WORKER_STACK_BYTES = 96 * 1024;  // PSRAM, only during a call
constexpr size_t PSRAM_RESERVE = 256 * 1024;        // never given to a module
#if configNUM_CORES > 1
constexpr BaseType_t WORKER_CORE = 1;  // the watchdog checks only the idle task of core 0
#else
constexpr BaseType_t WORKER_CORE = 0;
#endif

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

BookModule::Error toError(const CpmStatus status) {
  switch (status) {
    case CPM_OK:
      return BookModule::Error::None;
    case CPM_STOPPED:
    case CPM_UNSUPPORTED:
      return BookModule::Error::Unsupported;
    case CPM_PROTECTED:
      return BookModule::Error::Protected;
    case CPM_NO_MEMORY:
      return BookModule::Error::OutOfMemory;
    case CPM_IO_ERROR:
      return BookModule::Error::ReadError;
    case CPM_DAMAGED:
    case CPM_NOT_FOUND:
      break;
  }
  return BookModule::Error::Damaged;
}

// The module owns these blocks and releases them, at the latest in shutdown().
void* hostAlloc(const size_t bytes) {
  constexpr uint32_t CAPS = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
  const size_t left = heap_caps_get_free_size(CAPS);
  return left > PSRAM_RESERVE && bytes < left - PSRAM_RESERVE ? heap_caps_malloc(bytes, CAPS) : nullptr;
}
void hostRelease(void* block) { heap_caps_free(block); }
void hostLog(const char* message) { LOG_INF(TAG, "%s", message); }

int32_t readAt(void* ctx, const uint32_t offset, void* out, const uint32_t bytes) {
  auto& file = *static_cast<HalFile*>(ctx);
  return file.seek(offset) ? file.read(out, bytes) : -1;
}

bool headerIsUsable(const CpmFileHeader& header, const uint32_t fileBytes) {
  const uint64_t expected = sizeof(header) + uint64_t{header.imageBytes} + uint64_t{header.relocCount} * 4;
  return header.magic == CPM_FILE_MAGIC && header.abiVersion == CPM_ABI_VERSION && header.arch == ARCH &&
         expected == fileBytes && header.imageBytes % 4 == 0 && header.imageBytes <= header.memoryBytes &&
         header.memoryBytes <= CPM_MAX_MEMORY_BYTES && header.entryOffset < header.imageBytes &&
         memchr(header.name, 0, sizeof(header.name)) && memchr(header.version, 0, sizeof(header.version));
}

bool readHeader(HalFile& file, CpmFileHeader& header) {
  return file.read(&header, sizeof(header)) == sizeof(header) && headerIsUsable(header, file.size());
}

}  // namespace

const char* BookModule::nameFor(const std::string_view bookPath) {
  for (const auto& format : BOOK_MODULE_FORMATS) {
    if (FsHelpers::checkFileExtension(bookPath, format.extension)) return format.module;
  }
  return nullptr;
}

std::string BookModule::findFile(const char* name) {
  for (const char* dir : MODULE_DIRS) {
    std::string path = std::string(dir) + name + ".cpm";
    if (Storage.exists(path.c_str())) return path;
  }
  return "";
}

bool BookModule::readSignature(const char* name, std::string& signature) {
  const std::string path = findFile(name);
  HalFile file;
  CpmFileHeader header;
  if (path.empty() || !Storage.openFileForRead(TAG, path, file) || !readHeader(file, header)) return false;
  signature = std::string(header.name) + " " + header.version;
  return true;
}

BookModule::BookModule(std::string cachePath)
    : cachePath(std::move(cachePath)),
      host{CPM_ABI_VERSION,
           hostAlloc,
           hostRelease,
           hostLog,
           [](void* ctx) {
             const auto& self = *static_cast<BookModule*>(ctx);
             return millis() - self.callStart > self.callLimit;
           },
           this} {}

BookModule::~BookModule() {
  // Not on a worker, which might not start when memory is short.
  if (module) module->shutdown();
  heap_caps_free(image);
}

std::unique_ptr<BookModule> BookModule::open(const std::string& bookPath, const std::string& cachePath, Error& error) {
  const char* name = nameFor(bookPath);
  const std::string path = name ? findFile(name) : "";
  if (path.empty()) {
    LOG_ERR(TAG, "No module for %s", bookPath.c_str());
    error = Error::Missing;
    return nullptr;
  }
  auto loaded = std::unique_ptr<BookModule>(new (std::nothrow) BookModule(cachePath));
  if (!loaded) {
    LOG_ERR(TAG, "OOM: module state");
    error = Error::OutOfMemory;
    return nullptr;
  }
  const uint32_t start = millis();
  error = loaded->loadImage(path);
  const uint32_t ready = millis();
  if (error == Error::None) error = loaded->openBook(bookPath);
  if (error != Error::None) {
    LOG_ERR(TAG, "%s: could not open %s (error %u)", path.c_str(), bookPath.c_str(), static_cast<unsigned>(error));
    return nullptr;
  }
  LOG_INF(TAG, "%s: loaded in %lu ms, book opened in %lu ms", path.c_str(), static_cast<unsigned long>(ready - start),
          static_cast<unsigned long>(millis() - ready));
  return loaded;
}

BookModule::Error BookModule::loadImage(const std::string& modulePath) {
  HalFile file;
  CpmFileHeader header;
  if (!Storage.openFileForRead(TAG, modulePath, file)) return Error::ReadError;
  if (!readHeader(file, header)) {
    LOG_ERR(TAG, "%s was built for another firmware or is damaged", modulePath.c_str());
    return Error::Incompatible;
  }

  // Whole cache lines, so the sync below never touches a neighbor's data.
  constexpr size_t CACHE_LINE = 64;
  static_assert(CPM_IMAGE_ALIGNMENT % CACHE_LINE == 0);
  const size_t bytes = (size_t{header.memoryBytes} + CACHE_LINE - 1) & ~(CACHE_LINE - 1);
  const size_t relocBytes = size_t{header.relocCount} * sizeof(uint32_t);
  image = heap_caps_aligned_alloc(CPM_IMAGE_ALIGNMENT, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  const auto relocations = HalMemory::allocatePsram(relocBytes + 1);
  if (!image || !relocations) {
    LOG_ERR(TAG, "OOM: module image, %u bytes", static_cast<unsigned>(bytes + relocBytes));
    return Error::OutOfMemory;
  }

  auto* base = static_cast<uint8_t*>(image);
  if (file.read(base, header.imageBytes) != static_cast<int>(header.imageBytes) ||
      file.read(relocations.get(), relocBytes) != static_cast<int>(relocBytes)) {
    return Error::ReadError;
  }
  uint32_t crc = esp_rom_crc32_le(0, base, header.imageBytes);
  crc = esp_rom_crc32_le(crc, relocations.get(), relocBytes);
  if (crc != header.crc32) {
    LOG_ERR(TAG, "%s: checksum mismatch", modulePath.c_str());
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
  entry = reinterpret_cast<CpmEntry>(reinterpret_cast<uint32_t>(code) + header.entryOffset);
  return Error::None;
}

BookModule::Error BookModule::openBook(const std::string& bookPath) {
  if (!Storage.openFileForRead(TAG, bookPath, book)) return Error::ReadError;
  if (book.fileSize64() > INT32_MAX) return Error::Unsupported;
  title = FsHelpers::getFileNameWithoutExtension(bookPath);
  source = {&book, title.c_str(), static_cast<uint32_t>(book.size()), readAt};
  return run(
      [](BookModule& self, void*) {
        self.module = self.entry(&self.host);
        if (!self.module || self.module->abiVersion != CPM_ABI_VERSION) return CPM_UNSUPPORTED;
        const CpmStore store = {
            &self,
            [](void* ctx, const uint32_t offset, void* out, const uint32_t bytes) -> uint32_t {
              auto& module = *static_cast<BookModule*>(ctx);
              const std::string path = module.cachePath + INDEX_FILE;
              if (!module.index && (!Storage.exists(path.c_str()) || !Storage.openFileForRead(TAG, path, module.index)))
                return 0;
              return std::max<int32_t>(0, readAt(&module.index, offset, out, bytes));
            },
            [](void* ctx, const void* data, const uint32_t bytes) {
              auto& module = *static_cast<BookModule*>(ctx);
              if (module.index) module.index.close();
              Storage.mkdir(module.cachePath.c_str());
              const std::string path = module.cachePath + INDEX_FILE;
              HalFile file;
              const bool saved = Storage.openFileForWrite(TAG, path, file) && file.write(data, bytes) == bytes;
              const bool closed = file && file.close();
              if (!saved || !closed) Storage.remove(path.c_str());
              return saved && closed;
            }};
        const CpmStatus status = self.module->open(&self.source, &store);
        if (self.index) self.index.close();
        return status;
      },
      nullptr, OPEN_LIMIT_MS);
}

BookModule::Error BookModule::run(const Call call, void* args, const uint32_t limitMs) {
  callStart = millis();
  callLimit = limitMs;
  struct Work {
    BookModule& module;
    Call call;
    void* args;
    CpmStatus status = CPM_NO_MEMORY;
    SemaphoreHandle_t done;
  } work{*this, call, args, CPM_NO_MEMORY, xSemaphoreCreateBinary()};
  if (!work.done) {
    LOG_ERR(TAG, "OOM: module worker semaphore");
    return Error::OutOfMemory;
  }
  const ScopedCleanup freeDone{[&work] { vSemaphoreDelete(work.done); }};
  TaskHandle_t worker = nullptr;
  const auto entryPoint = [](void* arg) {
    auto& work = *static_cast<Work*>(arg);
    work.status = work.call(work.module, work.args);
    LOG_DBG(TAG, "Worker stack left: %u bytes", static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)));
    xSemaphoreGive(work.done);
    vTaskSuspend(nullptr);  // the caller deletes this task together with its stack
  };
  if (xTaskCreatePinnedToCoreWithCaps(entryPoint, "book-module", WORKER_STACK_BYTES, &work, uxTaskPriorityGet(nullptr),
                                      &worker, WORKER_CORE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
    LOG_ERR(TAG, "OOM: module worker, %u bytes", static_cast<unsigned>(WORKER_STACK_BYTES));
    return Error::OutOfMemory;
  }
  xSemaphoreTake(work.done, portMAX_DELAY);
  vTaskDeleteWithCaps(worker);
  return toError(work.status);
}

BookModule::Error BookModule::describe(const CpmBookSink& sink) {
  return run([](BookModule& self, void* args) { return self.module->describe(static_cast<const CpmBookSink*>(args)); },
             const_cast<CpmBookSink*>(&sink));
}

BookModule::Error BookModule::readItem(const char* href, Print& out, bool& found, bool& stopped) {
  struct Args {
    const char* href;
    Print& out;
    bool stopped;
    CpmStatus status;
  } args{href, out, false, CPM_OK};
  const Error error = run(
      [](BookModule& self, void* raw) {
        auto& args = *static_cast<Args*>(raw);
        const CpmWriter writer = {&args, [](void* ctx, const void* data, const uint32_t bytes) {
                                    auto& args = *static_cast<Args*>(ctx);
                                    args.stopped = args.out.write(static_cast<const uint8_t*>(data), bytes) != bytes;
                                    return !args.stopped;
                                  }};
        args.status = self.module->readItem(args.href, &writer);
        return args.status == CPM_NOT_FOUND ? CPM_OK : args.status;
      },
      &args);
  found = args.status != CPM_NOT_FOUND;
  stopped = args.stopped;
  return error;
}

BookModule::Error BookModule::pageCount(uint32_t& count) {
  return run([](BookModule& self, void* args) { return self.module->pageCount(static_cast<uint32_t*>(args)); }, &count);
}

BookModule::Error BookModule::pageInfo(const uint32_t page, CpmPageInfo& info) {
  struct Args {
    uint32_t page;
    CpmPageInfo& info;
  } args{page, info};
  return run(
      [](BookModule& self, void* raw) {
        const auto& args = *static_cast<Args*>(raw);
        return self.module->pageInfo(args.page, &args.info);
      },
      &args);
}

BookModule::Error BookModule::findLink(const uint32_t page, const float x, const float y, uint32_t& target,
                                       bool& found) {
  struct Args {
    uint32_t page;
    float x, y;
    uint32_t& target;
    bool& found;
  } args{page, x, y, target, found};
  return run(
      [](BookModule& self, void* raw) {
        const auto& args = *static_cast<Args*>(raw);
        const CpmStatus status = self.module->findLink(args.page, args.x, args.y, &args.target);
        args.found = status == CPM_OK;
        return status == CPM_NOT_FOUND || status == CPM_UNSUPPORTED ? CPM_OK : status;
      },
      &args);
}

BookModule::Error BookModule::renderPage(const CpmPageRequest& request) {
  return run(
      [](BookModule& self, void* args) { return self.module->renderPage(static_cast<const CpmPageRequest*>(args)); },
      const_cast<CpmPageRequest*>(&request));
}

#endif
