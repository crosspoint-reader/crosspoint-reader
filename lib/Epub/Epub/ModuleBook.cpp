#include "ModuleBook.h"

#if CROSSPOINT_BOOK_MODULES

#include <FsHelpers.h>
#include <HalStorage.h>
#include <Logging.h>
#include <Memory.h>
#include <Txt.h>
#include <Utf8.h>

#include <vector>

#include "BookMetadataCache.h"

namespace {
constexpr size_t MAX_SIGNATURE_BYTES = 4096;
constexpr uint32_t SLOW_MS = 10 * 1000;

// The cache refers to chapters and contents entries with signed 16-bit numbers.
constexpr size_t MAX_ENTRIES = INT16_MAX;

struct Description {
  BookMetadataCache& cache;
  std::vector<std::string>& stylesheets;
  BookMetadataCache::BookMetadata metadata;
  std::vector<uint32_t> itemSizes;
  bool inToc = false;
  bool tooLong = false;
  bool ok = true;
};
}  // namespace

bool ModuleBook::cacheIsCurrent(std::vector<std::string>& stylesheets) const {
  stylesheets.clear();
  const std::string path = cachePath + BOOK_MODULE_SIGNATURE_FILE;
  std::string installed;
  std::string cached;
  if (!BookModule::readSignature(BookModule::nameFor(filepath), installed) || !Storage.exists(path.c_str()) ||
      !Storage.readFileToString("MOD", path, MAX_SIGNATURE_BYTES, cached) || !cached.starts_with(installed + "\n")) {
    return false;
  }
  size_t end;
  for (size_t at = installed.size() + 1; (end = cached.find('\n', at)) != std::string::npos; at = end + 1) {
    stylesheets.push_back(cached.substr(at, end - at));
  }
  return true;
}

bool ModuleBook::ensureOpen() {
  if (!module) module = BookModule::open(filepath, cachePath, error);
  return module != nullptr;
}

bool ModuleBook::buildCache(std::unique_ptr<BookMetadataCache>& metadataCache, std::vector<std::string>& stylesheets) {
  stylesheets.clear();
  // The old cache is of use again once the module is back on the card.
  std::string installed;
  const char* name = BookModule::nameFor(filepath);
  if (!BookModule::readSignature(name, installed)) {
    error = ModuleImage::findFile(name).empty() ? BookModule::Error::Missing : BookModule::Error::Incompatible;
    return false;
  }
  Storage.mkdir(cachePath.c_str());
  for (const char* folder : {"/html", "/sections"}) Storage.removeDir((cachePath + folder).c_str());
  for (const char* file : {"/book.bin", BOOK_MODULE_SIGNATURE_FILE, "/module.idx"}) {
    if (Storage.exists((cachePath + file).c_str())) Storage.remove((cachePath + file).c_str());
  }
  if (!ensureOpen()) return false;

  metadataCache = makeUniqueNoThrow<BookMetadataCache>(cachePath);
  auto description = metadataCache ? makeUniqueNoThrow<Description>(*metadataCache, stylesheets) : nullptr;
  if (!description) {
    LOG_ERR("MOD", "OOM: book description");
    error = BookModule::Error::OutOfMemory;
    return false;
  }
  if (!metadataCache->beginWrite() || !metadataCache->beginContentOpfPass()) {
    error = BookModule::Error::ReadError;
    return false;
  }
  const CpmBookSink sink = {
      description.get(),
      [](void* ctx, const CpmMetadata key, const char* value) {
        auto& book = *static_cast<Description*>(ctx);
        auto& metadata = book.metadata;
        switch (key) {
          case CPM_TITLE:
            metadata.title = utf8ComposeNfc(value);
            break;
          case CPM_AUTHOR:
            metadata.author = utf8ComposeNfc(value);
            break;
          case CPM_LANGUAGE:
            metadata.language = value;
            break;
          case CPM_COVER_HREF:
            metadata.coverItemHref = value;
            break;
          case CPM_STYLESHEET_HREF:
            book.stylesheets.push_back(value);
            break;
        }
      },
      [](void* ctx, const char* href, const uint32_t bytes) {
        auto& book = *static_cast<Description*>(ctx);
        if (book.itemSizes.size() == MAX_ENTRIES) {
          book.tooLong = true;
          book.ok = false;
          return;
        }
        book.cache.createSpineEntry(href);
        book.itemSizes.push_back(bytes);
      },
      [](void* ctx, const char* title, const char* href, const char* anchor, const uint8_t level) {
        auto& book = *static_cast<Description*>(ctx);
        if (!book.inToc) {
          book.inToc = true;
          book.ok = book.cache.endContentOpfPass() && book.ok && book.cache.beginTocPass();
        }
        if (book.ok && book.cache.getTocCount() < static_cast<int>(MAX_ENTRIES)) {
          book.cache.createTocEntry(title, href, anchor, level);
        }
      }};
  error = module->describe(sink);
  if (error != BookModule::Error::None) return false;
  if (description->itemSizes.empty()) {
    LOG_ERR("MOD", "No text in %s", filepath.c_str());
    error = BookModule::Error::Unsupported;
    return false;
  }

  auto& metadata = description->metadata;
  if (metadata.title.empty()) metadata.title = utf8ComposeNfc(FsHelpers::getFileNameWithoutExtension(filepath));
  if (metadata.language.empty()) metadata.language = "en";
  if (metadata.coverItemHref.empty()) metadata.coverItemHref = Txt::findCompanionCoverImage(filepath);

  bool ok = description->ok;
  if (!description->inToc) ok = metadataCache->endContentOpfPass() && ok && metadataCache->beginTocPass();
  ok = ok && metadataCache->endTocPass() && metadataCache->endWrite() &&
       metadataCache->buildBookBin(filepath, metadata, &description->itemSizes);
  metadataCache->cleanupTmpFiles();
  std::string signature = installed + "\n";
  for (const auto& href : stylesheets) {
    if (signature.size() + href.size() < MAX_SIGNATURE_BYTES) signature += href + "\n";
  }
  ok = ok && Storage.writeFile((cachePath + BOOK_MODULE_SIGNATURE_FILE).c_str(), signature.c_str());
  if (!ok) {
    LOG_ERR("MOD", description->tooLong ? "Too many chapters" : "Could not write the book cache");
    error = description->tooLong ? BookModule::Error::Unsupported : BookModule::Error::ReadError;
    return false;
  }
  metadataCache = makeUniqueNoThrow<BookMetadataCache>(cachePath);
  return metadataCache && metadataCache->load();
}

bool ModuleBook::readModuleItem(const std::string& href, Print& out, bool& found, bool& stopped) {
  xSemaphoreTake(mutex, portMAX_DELAY);
  const ScopedCleanup unlock{[this] { xSemaphoreGive(mutex); }};
  if (href == slowItem || !ensureOpen()) return false;
  const uint32_t start = millis();
  error = module->readItem(href.c_str(), out, found, stopped);
  if (error == BookModule::Error::None) return true;
  if (millis() - start > SLOW_MS) slowItem = href;
  module.reset();  // the next item opens the book again
  return false;
}

bool ModuleBook::readItem(const std::string& href, Print& out, const size_t chunkSize, const bool allowEarlyStop) {
  // An absolute path is a companion cover on the card.
  const bool onCard = href.starts_with('/');
  if (!onCard) {
    bool found = false;
    bool stopped = false;
    if (!readModuleItem(href, out, found, stopped)) return false;
    if (found) return allowEarlyStop || !stopped;
  }
  const std::string path =
      onCard ? href : FsHelpers::normalisePath(FsHelpers::extractFolderPath(filepath) + "/" + href);
  HalFile file;
  if (!Storage.exists(path.c_str()) || !Storage.openFileForRead("MOD", path, file)) return false;
  auto buffer = makeUniqueNoThrow<uint8_t[]>(chunkSize);
  if (!buffer) {
    LOG_ERR("MOD", "OOM: %u byte copy buffer", static_cast<unsigned>(chunkSize));
    return false;
  }
  int got;
  while ((got = file.read(buffer.get(), chunkSize)) > 0) {
    if (out.write(buffer.get(), got) != static_cast<size_t>(got)) return allowEarlyStop;
  }
  return got == 0;
}

#endif
