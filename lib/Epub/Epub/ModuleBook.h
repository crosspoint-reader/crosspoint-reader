#pragma once

#include <BookModule.h>

#if CROSSPOINT_BOOK_MODULES

#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

#include <memory>
#include <string>
#include <vector>

class BookMetadataCache;

// A reflowable book whose chapters a format module writes as XHTML. Epub reads it like an archive.
// The module is loaded on first use: a cached book opens without loading it.
// Items may be read from any task.
class ModuleBook {
 public:
  ModuleBook(const std::string& filepath, const std::string& cachePath)
      : filepath(filepath), cachePath(cachePath), mutex(xSemaphoreCreateMutexStatic(&mutexStorage)) {}
  ~ModuleBook() { vSemaphoreDelete(mutex); }
  ModuleBook(const ModuleBook&) = delete;
  ModuleBook& operator=(const ModuleBook&) = delete;

  // False when the cache was built without this module, by another version of it, or not at all.
  // Else lists the style sheets, which are cached separately.
  bool cacheIsCurrent(std::vector<std::string>& stylesheets) const;
  bool buildCache(std::unique_ptr<BookMetadataCache>& metadataCache, std::vector<std::string>& stylesheets);
  // Items the module does not have are looked up next to the book, for pictures a text file links to.
  bool readItem(const std::string& href, Print& out, size_t chunkSize, bool allowEarlyStop);
  BookModule::Error lastError() const { return error; }

 private:
  bool ensureOpen();
  bool readModuleItem(const std::string& href, Print& out, bool& found, bool& stopped);

  const std::string& filepath;
  const std::string& cachePath;
  StaticSemaphore_t mutexStorage;
  const SemaphoreHandle_t mutex;
  std::unique_ptr<BookModule> module;
  std::string slowItem;  // failed after a long time; callers try again, which would block the reader as long
  BookModule::Error error = BookModule::Error::None;
};

#endif
