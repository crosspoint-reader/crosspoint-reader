#pragma once

#include <BookModule.h>

#if CROSSPOINT_BOOK_MODULES

#include <HalMemory.h>

#include <string>
#include <vector>

// A PDF file, read by the module on the SD card. Pages come as 8-bit gray pixels.
// Not for concurrent use. The constructor reads size and date of the file but does not load the module.
class Pdf {
 public:
  struct Chapter {
    std::string title;  // indented by its level
    uint32_t page;
  };

  // How the reader left the book, in progress.bin. Home reads the first two fields.
  struct Progress {
    uint32_t page = 0;
    uint32_t pageCount = 0;
    uint16_t view = 0;
    uint8_t viewMode = 0;
    uint8_t keepMargins = 0;
  };
  static_assert(sizeof(Progress) == 12);

  explicit Pdf(std::string path);

  BookModule::Error load();         // the page count only
  BookModule::Error loadDetails();  // title, author and chapters

  const std::string& getCachePath() const { return cachePath; }
  // The key contains size and date, so a replaced file starts anew. They come from identitySource while the
  // file at path does not exist yet.
  static std::string cachePathFor(const std::string& path, const std::string& identitySource);
  static std::string cachePathFor(const std::string& path) { return cachePathFor(path, path); }
  const std::string& getTitle() const { return title; }  // the file name until loadDetails()
  const std::string& getAuthor() const { return author; }
  const std::vector<Chapter>& getChapters() const { return chapters; }
  uint32_t getPageCount() const { return pageCount; }

  BookModule::Error pageInfo(uint32_t page, CpmPageInfo& info);
  BookModule::Error renderPage(const CpmPageRequest& request);
  // Page that a link at this point of a page leads to, in points from the top left corner.
  bool findLink(uint32_t page, float x, float y, uint32_t& target);

  static bool loadProgress(const std::string& cachePath, Progress& progress);

  // Images of the first page. The thumbnail covers 0.6 * height by height, the cover fits into the given size.
  std::string getThumbBmpPath() const;
  static std::string thumbBmpPathFor(const std::string& path);
  std::string getThumbBmpPath(int height) const;
  bool generateThumbBmp(int height);
  static bool makeThumbBmp(const std::string& path, int height);
  static std::string makeCoverBmp(const std::string& path, int width, int height);  // its path, empty on failure

 private:
  // Loads the module if a failed call dropped it. When memory ran out, tries once more without old caches.
  template <typename Call>
  BookModule::Error callModule(Call&& call);
  bool tryAgain(BookModule::Error& error, bool& used, uint32_t start);
  BookModule::Error openModule();
  bool writeFirstPage(const std::string& bmpPath, float boxWidth, float boxHeight, bool isThumb);

  std::string path;
  std::string cachePath;
  std::string title;
  std::string author;
  std::vector<Chapter> chapters;
  uint32_t pageCount = 0;
  std::unique_ptr<BookModule> module;
};

#endif
