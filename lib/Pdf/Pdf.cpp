#include "Pdf.h"

#if CROSSPOINT_BOOK_MODULES

#include <BitmapHelpers.h>
#include <FsHelpers.h>
#include <HalStorage.h>
#include <Logging.h>
#include <Memory.h>

#include <algorithm>
#include <cmath>
#include <functional>

namespace {
constexpr const char* TAG = "PDF";
constexpr uint32_t SLOW_MS = 10 * 1000;  // a failure after this time is not tried again
constexpr const char* SLOW_IMAGE_FILE = "/slow_image.txt";
}  // namespace

std::string Pdf::cachePathFor(const std::string& path, const std::string& identitySource) {
  HalFile source = Storage.open(identitySource.c_str());
  if (!source) LOG_ERR(TAG, "Could not open the book to identify its cache: %s", identitySource.c_str());
  return "/.crosspoint/pdf_" + std::to_string(std::hash<std::string>{}(path)) + "_" +
         std::to_string(source ? source.fileSize64() : 0) + "_" +
         std::to_string(source ? source.modificationTime() : 0);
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

template <typename Call>
BookModule::Error Pdf::callModule(Call&& call) {
  const bool used = module != nullptr;
  auto error = used ? BookModule::Error::None : openModule();
  if (error != BookModule::Error::None) return error;
  const uint32_t start = millis();
  error = call();
  // The reader waits, so there is no second try for a page that already took long.
  if (error == BookModule::Error::OutOfMemory && used && millis() - start < SLOW_MS) {
    LOG_INF(TAG, "Out of memory, trying again");
    error = openModule();
    if (error != BookModule::Error::None) return error;
    error = call();
  }
  if (error != BookModule::Error::None) module.reset();
  return error;
}

BookModule::Error Pdf::load() {
  if (module) return BookModule::Error::None;
  const auto error = openModule();
  if (error != BookModule::Error::None) return error;
  Storage.mkdir(cachePath.c_str());
  return module->pageCount(pageCount);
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

std::string Pdf::getThumbBmpPath(const int height) const {
  return cachePath + "/thumb_" + std::to_string(height) + ".bmp";
}

bool Pdf::generateThumbBmp(const int height) {
  const std::string bmpPath = getThumbBmpPath(height);
  if (Storage.exists(bmpPath.c_str())) return true;
  return writeFirstPage(bmpPath, height * 0.6f, height, true, 1);
}

bool Pdf::generateCoverBmp(const int width, const int height) {
  const std::string bmpPath = getCoverBmpPath();
  if (Storage.exists(bmpPath.c_str())) return true;
  return writeFirstPage(bmpPath, width, height, false, 2);
}

bool Pdf::writeFirstPage(const std::string& bmpPath, const float boxWidth, const float boxHeight, const bool fillBox,
                         const int bitsPerPixel) {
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
  const float scale = fillBox ? std::max(scaleX, scaleY) : std::min(scaleX, scaleY);
  const uint32_t width = std::clamp<uint32_t>(std::lround(info.width * scale), 1, MAX_SIDE);
  const uint32_t height = std::clamp<uint32_t>(std::lround(info.height * scale), 1, MAX_SIDE);
  const uint32_t rowBytes = (width * bitsPerPixel + 31) / 32 * 4;
  const auto gray = HalMemory::allocatePsram(size_t{width} * height);
  const auto row = makeUniqueNoThrow<uint8_t[]>(rowBytes);
  Atkinson1BitDitherer mono(width);
  AtkinsonDitherer levels(width, true);
  if (!gray || !row || !mono.isValid() || !levels.isValid()) {
    LOG_ERR(TAG, "OOM: %ux%u page image", static_cast<unsigned>(width), static_cast<unsigned>(height));
    return false;
  }
  if (renderPage({0, scale, 0, 0, width, height, gray.get()}) != BookModule::Error::None) return failed();

  HalFile bmp;
  if (!Storage.openFileForWrite(TAG, bmpPath, bmp)) return false;
  bool written = writeBmpHeader(bmp, width, height, bitsPerPixel, BmpRowOrder::TopDown);
  for (uint32_t y = 0; y < height && written; y++) {
    memset(row.get(), 0, rowBytes);
    for (uint32_t x = 0; x < width; x++) {
      const uint8_t value = gray[size_t{y} * width + x];
      const uint32_t bit = x * bitsPerPixel;
      const uint8_t level = bitsPerPixel == 1 ? mono.processPixel(value, x) : levels.processPixel(value, x);
      row[bit / 8] |= level << (8 - bitsPerPixel - bit % 8);
    }
    mono.nextRow();
    levels.nextRow();
    written = bmp.write(row.get(), rowBytes) == rowBytes;
  }
  written = bmp.close() && written;
  if (!written) Storage.remove(bmpPath.c_str());
  return written;
}

#endif
