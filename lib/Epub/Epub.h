#pragma once

#include <ContentProtection.h>
#include <Print.h>

#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "Epub/BookMetadataCache.h"
#include "Epub/ModuleBook.h"
#include "Epub/css/CssParser.h"

class ZipFile;

class Epub {
 public:
  struct SyncMetadata {
    std::string isbn;
    std::string asin;
    std::string series;
    std::optional<float> seriesIndex;
  };

 private:
  // the ncx file (EPUB 2)
  std::string tocNcxItem;
  // the nav file (EPUB 3)
  std::string tocNavItem;
  // where is the EPUBfile?
  std::string filepath;
  // the base path for items in the EPUB file
  std::string contentBasePath;
  // Cache key based on filepath, source size, and modification time.
  std::string cachePath;
  // Spine and TOC cache
  std::unique_ptr<BookMetadataCache> bookMetadataCache;
  // CSS parser for styling
  std::unique_ptr<CssParser> cssParser;
  // CSS files
  std::vector<std::string> cssFiles;
  // Optional encrypted-entry accessor. Entries are decoded in memory and stay
  // encrypted at rest. Null when the accessor is not needed or unavailable.
  std::unique_ptr<freeink::content::ContentDecryptor> decryptor;
  // A text file that Txt converts, Markdown included unless a module reads it.
  bool isText = false;
#if CROSSPOINT_BOOK_MODULES
  // Set when a format module on the card provides this book's content instead of a ZIP archive.
  std::unique_ptr<ModuleBook> moduleBook;
#endif
  // User-presentable reason the encrypted-entry accessor could not be opened.
  std::string protectionError;

  bool findContentOpfFile(std::string* contentOpfFile, ZipFile* sharedZip = nullptr) const;
  bool parseContentOpf(BookMetadataCache::BookMetadata& bookMetadata, bool writeSpineEntries = true,
                       bool metadataOnly = false, ZipFile* sharedZip = nullptr, bool normalizeLookup = false,
                       bool* noCoverPathFound = nullptr);
  bool generateThumbBmpForCover(int height, const std::string& coverImageHref) const;
  // True when the cover is a file on the card that can be converted where it is.
  bool coverIsCardFile(const std::string& href) const;
  bool openProtection();
  bool parseTocNcxFile(ZipFile* sharedZip) const;
  bool parseTocNavFile(ZipFile* sharedZip) const;
  void discoverCssFilesFromZip(ZipFile* sharedZip = nullptr);
  CssParser::ParseResult parseCssFiles(CssParser::CacheStatus existingCacheStatus) const;
  void releaseIndexingLists();

 public:
  // Computes the cache key only; never creates or moves a cache folder.
  // identityRead reports whether the size and date came from the book.
  static std::string makeCachePath(const std::string& filepath, const std::string& cacheDir,
                                   const std::string& identitySourcePath, bool* identityRead = nullptr,
                                   const char* prefix = "/epub_");
  // Cache of the book now at filepath. Moves its path-only cache from older firmware to the new key.
  static std::string findCachePath(const std::string& filepath, const std::string& cacheDir);
  explicit Epub(std::string filepath, const std::string& cacheDir);
  ~Epub() = default;
  std::string& getBasePath() { return contentBasePath; }
  bool load(bool buildIfMissing = true, bool skipLoadingCss = false);
  bool loadMetadata(std::string& title, std::string& author);
  bool loadSyncMetadata(SyncMetadata& metadata);
  bool clearCache() const;
  void setupCacheDir() const;
  const std::string& getCachePath() const;
  const std::string& getPath() const;
  // Empty unless the encrypted-entry accessor failed to open.
  const std::string& getProtectionError() const { return protectionError; }
#if CROSSPOINT_BOOK_MODULES
  BookModule::Error getModuleError() const { return moduleBook ? moduleBook->lastError() : BookModule::Error::None; }
  // True when the installed module has to build the cache.
  bool moduleCacheIsOld() const;
#endif
  const std::string& getTitle() const;
  const std::string& getAuthor() const;
  const std::string& getLanguage() const;
  std::string getCoverBmpPath(bool cropped = false, bool originalThresholds = false) const;
  bool generateCoverBmp(bool cropped = false, bool originalThresholds = false) const;
  std::string getThumbBmpPath() const;
  std::string getThumbBmpPath(int height) const;
  bool generateThumbBmp(int height) const;
  // Locate the cover without building spine, TOC, or reading caches.
  bool generateThumbBmpFromSource(int height);
  uint8_t* readItemContentsToBytes(const std::string& itemHref, size_t* size = nullptr,
                                   bool trailingNullByte = false) const;
  // allowEarlyStop: a short write from `out` means it has what it needs, and counts as success.
  bool readItemContentsToStream(const std::string& itemHref, Print& out, size_t chunkSize,
                                bool allowEarlyStop = false) const;
  // Extract an item to a file on SD. On failure the partial file is removed.
  bool extractItemToFile(const std::string& itemHref, const std::string& destPath) const;
  bool getItemSize(const std::string& itemHref, size_t* size) const;
  BookMetadataCache::SpineEntry getSpineItem(int spineIndex) const;
  BookMetadataCache::TocEntry getTocItem(int tocIndex) const;
  int getSpineItemsCount() const;
  int getTocItemsCount() const;
  int getTocIndexForSpineIndex(int spineIndex) const;
  size_t getCumulativeSpineItemSize(int spineIndex) const;
  // First spine index whose cumulative size reaches `bytes`, or -1 past the end.
  int getSpineIndexForSize(size_t bytes) const;
  int getSpineIndexForTextReference() const;

  size_t getBookSize() const;
  float calculateProgress(int currentSpineIndex, float currentSpineRead) const;
  CssParser* getCssParser() const { return cssParser.get(); }
  int resolveHrefToSpineIndex(const std::string& href) const;
};
