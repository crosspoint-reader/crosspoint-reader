#include "BookModule.h"

#if CROSSPOINT_BOOK_MODULES

#include <FsHelpers.h>
#include <Logging.h>
#include <Memory.h>
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/idf_additions.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include <algorithm>

namespace {

constexpr const char* TAG = "MOD";
constexpr const char* INDEX_FILE = "/module.idx";
constexpr uint32_t WORKER_STACK_BYTES = 96 * 1024;  // PSRAM, only during a call
#if configNUM_CORES > 1
constexpr BaseType_t WORKER_CORE = 1;  // the watchdog checks only the idle task of core 0
#else
constexpr BaseType_t WORKER_CORE = 0;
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

BookModule::Error toError(const ModuleImage::Error error) {
  switch (error) {
    case ModuleImage::Error::None:
      return BookModule::Error::None;
    case ModuleImage::Error::Incompatible:
      return BookModule::Error::Incompatible;
    case ModuleImage::Error::OutOfMemory:
      return BookModule::Error::OutOfMemory;
    case ModuleImage::Error::ReadError:
      break;
  }
  return BookModule::Error::ReadError;
}

int32_t readAt(void* ctx, const uint32_t offset, void* out, const uint32_t bytes) {
  auto& file = *static_cast<HalFile*>(ctx);
  return file.seek(offset) ? file.read(out, bytes) : -1;
}

}  // namespace

const char* BookModule::nameFor(const std::string_view bookPath) {
  for (const auto& format : BOOK_MODULE_FORMATS) {
    if (FsHelpers::checkFileExtension(bookPath, format.extension)) return format.module;
  }
  return nullptr;
}

bool BookModule::readSignature(const char* name, std::string& signature) {
  const std::string path = ModuleImage::findFile(name);
  CpmFileHeader header;
  if (path.empty() || !ModuleImage::readHeader(path, CPM_ABI_VERSION, header)) return false;
  signature = std::string(header.name) + " " + header.version;
  return true;
}

BookModule::BookModule(std::string cachePath)
    : cachePath(std::move(cachePath)),
      host(ModuleImage::makeHost(
          CPM_ABI_VERSION,
          [](void* ctx) {
            const auto& self = *static_cast<BookModule*>(ctx);
            return millis() - self.callStart > self.callLimit;
          },
          this)) {}

BookModule::~BookModule() {
  // Not on a worker, which might not start when memory is short.
  if (module) module->shutdown();
}

std::unique_ptr<BookModule> BookModule::open(const std::string& bookPath, const std::string& cachePath, Error& error) {
  const char* name = nameFor(bookPath);
  const std::string path = name ? ModuleImage::findFile(name) : "";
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
  error = toError(loaded->image.load(path, CPM_ABI_VERSION));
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

BookModule::Error BookModule::openBook(const std::string& bookPath) {
  if (!Storage.openFileForRead(TAG, bookPath, book)) return Error::ReadError;
  if (book.fileSize64() > INT32_MAX) return Error::Unsupported;
  title = FsHelpers::getFileNameWithoutExtension(bookPath);
  source = {&book, title.c_str(), static_cast<uint32_t>(book.size()), readAt};
  return run(
      [](BookModule& self, void*) {
        self.module = reinterpret_cast<CpmEntry>(self.image.entryPoint())(&self.host);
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
