#include "Pdf.h"

#if CROSSPOINT_BOOK_MODULES

#include <BmpStreamWriter.h>
#include <Epub.h>
#include <FsHelpers.h>
#include <HalStorage.h>
#include <Logging.h>

#include <algorithm>
#include <cmath>

namespace {
constexpr const char* TAG = "PDF";
constexpr uint32_t SLOW_MS = 10 * 1000;  // a failure after this time is not tried again
constexpr const char* SLOW_IMAGE_FILE = "/slow_image.txt";
constexpr const char* THUMB_FILE = "/thumb_[HEIGHT].bmp";
}  // namespace

std::string Pdf::cachePathFor(const std::string& path, const std::string& identitySource) {
  return Epub::makeCachePath(path, "/.crosspoint", identitySource, nullptr, "/pdf_");
}

Pdf::Pdf(std::string path)
    : path(std::move(path)),
      cachePath(cachePathFor(this->path)),
      title(FsHelpers::getFileNameWithoutExtension(this->path)) {}

BookModule::Error Pdf::openModule() {
  module.reset();  // before the next one is loaded: both do not fit well
  auto error = BookModule::Error::None;
  module = BookModule::open(path, cachePath, error);
  return error;
}

// Decides after each call whether it is worth another one, with a newly loaded module.
bool Pdf::tryAgain(BookModule::Error& error, bool& used, const uint32_t start) {
  if (error == BookModule::Error::None) return false;
  module.reset();
  // The reader waits, so there is no second try for a page that already took long.
  if (error != BookModule::Error::OutOfMemory || !used || millis() - start >= SLOW_MS) return false;
  used = false;
  LOG_INF(TAG, "Out of memory, trying again");
  error = openModule();
  return error == BookModule::Error::None;
}

template <typename Call>
BookModule::Error Pdf::callModule(Call&& call) {
  bool used = module != nullptr;
  auto error = used ? BookModule::Error::None : openModule();
  if (error != BookModule::Error::None) return error;
  const uint32_t start = millis();
  do {
    error = call();
  } while (tryAgain(error, used, start));
  return error;
}

BookModule::Error Pdf::load() {
  if (module) return BookModule::Error::None;
  const auto error = openModule();
  if (error != BookModule::Error::None) return error;
  Storage.mkdir(cachePath.c_str());
  const auto counted = module->pageCount(pageCount);
  return counted == BookModule::Error::None && !pageCount ? BookModule::Error::Damaged : counted;
}

BookModule::Error Pdf::loadDetails() {
  const CpmBookSink sink = {
      this,
      [](void* ctx, const CpmMetadata key, const char* value) {
        auto& pdf = *static_cast<Pdf*>(ctx);
        if (key == CPM_TITLE) pdf.title = value;
        if (key == CPM_AUTHOR) pdf.author = value;
      },
      [](void*, const char*, uint32_t) {},
      [](void* ctx, const char* title, const char* href, const char*, const uint8_t level) {
        std::string label((std::max<int>(level, 1) - 1) * 2, ' ');
        label += title;
        static_cast<Pdf*>(ctx)->chapters.push_back({std::move(label), static_cast<uint32_t>(atoi(href))});
      }};
  const auto error = callModule([&] {
    chapters.clear();
    return module->describe(sink);
  });
  if (error != BookModule::Error::None) chapters.clear();
  return error;
}

BookModule::Error Pdf::pageInfo(const uint32_t page, CpmPageInfo& info) {
  return callModule([&] { return module->pageInfo(page, info); });
}

BookModule::Error Pdf::renderPage(const CpmPageRequest& request) {
  return callModule([&] { return module->renderPage(request); });
}

bool Pdf::findLink(const uint32_t page, const float x, const float y, uint32_t& target) {
  bool found = false;
  const auto error = callModule([&] { return module->findLink(page, x, y, target, found); });
  return error == BookModule::Error::None && found && target < pageCount;
}

bool Pdf::loadProgress(const std::string& cachePath, Progress& progress) {
  HalFile file;
  const std::string progressPath = cachePath + "/progress.bin";
  return Storage.exists(progressPath.c_str()) && Storage.openFileForRead(TAG, progressPath, file) &&
         file.read(&progress, sizeof(progress)) == sizeof(progress);
}

std::string Pdf::thumbBmpPathFor(const std::string& path) { return cachePathFor(path) + THUMB_FILE; }

std::string Pdf::getThumbBmpPath() const { return cachePath + THUMB_FILE; }

std::string Pdf::getThumbBmpPath(const int height) const {
  return cachePath + "/thumb_" + std::to_string(height) + ".bmp";
}

bool Pdf::generateThumbBmp(const int height) {
  const std::string bmpPath = getThumbBmpPath(height);
  if (Storage.exists(bmpPath.c_str())) return true;
  return writeFirstPage(bmpPath, height * 0.6f, height, true);
}

bool Pdf::makeThumbBmp(const std::string& path, const int height) { return Pdf(path).generateThumbBmp(height); }

std::string Pdf::makeCoverBmp(const std::string& path, const int width, const int height) {
  Pdf pdf(path);
  const std::string bmpPath = pdf.cachePath + "/cover.bmp";
  if (Storage.exists(bmpPath.c_str()) || pdf.writeFirstPage(bmpPath, width, height, false)) return bmpPath;
  LOG_ERR(TAG, "Failed to generate the cover");
  return "";
}

bool Pdf::writeFirstPage(const std::string& bmpPath, const float boxWidth, const float boxHeight, const bool isThumb) {
  constexpr uint32_t MAX_SIDE = 2000;
  // Home and the sleep screen ask for these images again and again.
  const std::string slowPath = cachePath + SLOW_IMAGE_FILE;
  std::string installed;
  std::string failedWith;
  if (!BookModule::readSignature(BookModule::nameFor(path), installed)) return false;
  if (Storage.exists(slowPath.c_str()) && Storage.readFileToString(TAG, slowPath, installed.size(), failedWith) &&
      failedWith == installed) {
    return false;
  }
  const uint32_t start = millis();
  const auto failed = [&] {
    if (millis() - start > SLOW_MS) Storage.writeFile(slowPath.c_str(), installed.c_str());
    return false;
  };
  CpmPageInfo info;
  if (load() != BookModule::Error::None || pageInfo(0, info) != BookModule::Error::None) return failed();
  const float scaleX = boxWidth / info.width;
  const float scaleY = boxHeight / info.height;
  const float scale = isThumb ? std::max(scaleX, scaleY) : std::min(scaleX, scaleY);
  const uint32_t width = std::clamp<uint32_t>(std::lround(info.width * scale), 1, MAX_SIDE);
  const uint32_t height = std::clamp<uint32_t>(std::lround(info.height * scale), 1, MAX_SIDE);
  const auto gray = HalMemory::allocatePsram(size_t{width} * height);
  if (!gray) {
    LOG_ERR(TAG, "OOM: %ux%u page image", static_cast<unsigned>(width), static_cast<unsigned>(height));
    return false;
  }
  if (renderPage({0, scale, 0, 0, width, height, gray.get()}) != BookModule::Error::None) return failed();

  HalFile bmp;
  if (!Storage.openFileForWrite(TAG, bmpPath, bmp)) return false;
  BmpStreamWriter writer;
  bool written = writer.begin(bmp, width, height, isThumb, true);
  for (uint32_t y = 0; y < height && written; y++) written = writer.writeRow(gray.get() + size_t{y} * width, y);
  written = bmp.close() && written;
  if (!written) Storage.remove(bmpPath.c_str());
  return written;
}

#endif
