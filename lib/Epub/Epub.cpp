#include "Epub.h"

#include <Bitmap.h>
#include <BitmapHelpers.h>
#include <FsHelpers.h>
#include <GifImageLayout.h>
#include <GifLimitedWriter.h>
#include <GifToBmpConverter.h>
#include <HalDisplay.h>
#include <HalStorage.h>
#include <JpegToBmpConverter.h>
#include <Logging.h>
#include <Memory.h>
#include <PngToBmpConverter.h>
#include <Txt.h>
#include <Utf8.h>
#include <ZipFile.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

#include <cstdlib>
#include <cstring>
#include <string_view>
#include <vector>

#include "Epub/parsers/ContainerParser.h"
#include "Epub/parsers/ContentOpfParser.h"
#include "Epub/parsers/TocNavParser.h"
#include "Epub/parsers/TocNcxParser.h"

namespace {
std::string pathOnlyCachePath(const std::string& filepath, const std::string& cacheDir) {
  return cacheDir + "/epub_" + std::to_string(std::hash<std::string>{}(filepath));
}
}  // namespace

std::string Epub::makeCachePath(const std::string& filepath, const std::string& cacheDir,
                                const std::string& identitySourcePath, bool* identityRead) {
  uint64_t fileSize = 0;
  uint32_t modificationTime = 0;
  HalFile source = Storage.open(identitySourcePath.c_str());
  if (source) {
    fileSize = source.fileSize64();
    modificationTime = source.modificationTime();
  } else {
    LOG_ERR("EBP", "Could not open book to identify cache: %s", identitySourcePath.c_str());
  }
  if (identityRead) *identityRead = static_cast<bool>(source);

  return pathOnlyCachePath(filepath, cacheDir) + "_" + std::to_string(fileSize) + "_" +
         std::to_string(modificationTime);
}

std::string Epub::findCachePath(const std::string& filepath, const std::string& cacheDir) {
  bool identityRead = false;
  const std::string path = makeCachePath(filepath, cacheDir, filepath, &identityRead);
  const std::string legacy = pathOnlyCachePath(filepath, cacheDir);
  if (Storage.exists(path.c_str()) || !Storage.exists(legacy.c_str())) return path;
  // An unread book gives a "_0_0" key; keep the old cache until it can be read.
  if (!identityRead) return legacy;
  // Sections store image paths inside the old folder, so drop them before the
  // move. Rebuilt sections restore the position from the text offset in progress.bin.
  const std::string sections = legacy + "/sections";
  if (Storage.exists(sections.c_str()) && !Storage.removeDir(sections.c_str())) {
    LOG_ERR("EBP", "Failed to clear old sections: %s", sections.c_str());
    return legacy;
  }
  if (!Storage.rename(legacy.c_str(), path.c_str())) {
    LOG_ERR("EBP", "Failed to move cache %s -> %s", legacy.c_str(), path.c_str());
    return legacy;
  }
  LOG_INF("EBP", "Moved cache %s -> %s", legacy.c_str(), path.c_str());
  return path;
}

Epub::Epub(std::string filepath, const std::string& cacheDir) : filepath(std::move(filepath)) {
  cachePath = findCachePath(this->filepath, cacheDir);
}

bool Epub::findContentOpfFile(std::string* contentOpfFile, ZipFile* sharedZip) const {
  const auto containerPath = "META-INF/container.xml";
  size_t containerSize;

  // Get file size without loading it all into heap
  const bool sizeFound = sharedZip ? sharedZip->getInflatedFileSize(containerPath, &containerSize)
                                   : getItemSize(containerPath, &containerSize);
  if (!sizeFound) {
    LOG_ERR("EBP", "Could not find or size META-INF/container.xml");
    return false;
  }

  ContainerParser containerParser(containerSize);

  if (!containerParser.setup()) {
    return false;
  }

  // Stream read (reusing your existing stream logic)
  const bool read = sharedZip ? sharedZip->readFileToStream(containerPath, containerParser, 512)
                              : readItemContentsToStream(containerPath, containerParser, 512);
  if (!read) {
    LOG_ERR("EBP", "Could not read META-INF/container.xml");
    return false;
  }

  // Extract the result
  if (containerParser.fullPath.empty()) {
    LOG_ERR("EBP", "Could not find valid rootfile in container.xml");
    return false;
  }

  *contentOpfFile = std::move(containerParser.fullPath);
  return true;
}

bool Epub::parseContentOpf(BookMetadataCache::BookMetadata& bookMetadata, const bool writeSpineEntries,
                           const bool metadataOnly, ZipFile* sharedZip, const bool normalizeLookup,
                           bool* noCoverPathFound) {
  std::string contentOpfFilePath;
  if (!findContentOpfFile(&contentOpfFilePath, sharedZip)) {
    LOG_ERR("EBP", "Could not find content.opf in zip");
    return false;
  }

  contentBasePath = contentOpfFilePath.substr(0, contentOpfFilePath.find_last_of('/') + 1);

  LOG_DBG("EBP", "Parsing content.opf: %s", contentOpfFilePath.c_str());

  if (sharedZip && normalizeLookup) sharedZip->restartMemberSearch();
  const auto normalizedPath = normalizeLookup ? FsHelpers::normalisePath(contentOpfFilePath) : std::string();
  const auto& lookupPath = normalizeLookup ? normalizedPath : contentOpfFilePath;
  size_t contentOpfSize;
  const bool sizeFound = sharedZip ? sharedZip->getInflatedFileSize(lookupPath.c_str(), &contentOpfSize)
                                   : getItemSize(contentOpfFilePath, &contentOpfSize);
  if (!sizeFound) {
    LOG_ERR("EBP", "Could not get size of content.opf");
    return false;
  }

  ContentOpfParser opfParser(getCachePath(), getBasePath(), contentOpfSize,
                             writeSpineEntries ? bookMetadataCache.get() : nullptr, metadataOnly);
  if (!opfParser.setup()) {
    LOG_ERR("EBP", "Could not setup content.opf parser");
    return false;
  }

  const bool read = sharedZip ? sharedZip->readFileToStream(lookupPath.c_str(), opfParser, 1024, metadataOnly)
                              : readItemContentsToStream(contentOpfFilePath, opfParser, 1024, metadataOnly);
  if (!read) {
    LOG_ERR("EBP", "Could not read content.opf");
    return false;
  }

  // Grab data from opfParser into epub. Normalize titles to NFC so NFD (combining
  // mark) text renders correctly — the device fonts have no mark positioning.
  bookMetadata.title = utf8ComposeNfc(opfParser.title);
  bookMetadata.author = utf8ComposeNfc(opfParser.author);
  bookMetadata.language = opfParser.language;

  if (metadataOnly) {
    LOG_DBG("EBP", "Successfully parsed package metadata");
    return true;
  }

  bookMetadata.coverItemHref = opfParser.coverItemHref;
  if (noCoverPathFound) *noCoverPathFound = opfParser.coverItemHref.empty() && opfParser.guideCoverPageHref.empty();

  // Guide-based cover fallback: if no cover found via metadata/properties,
  // try extracting the image reference from the guide's cover page XHTML
  if (bookMetadata.coverItemHref.empty() && !opfParser.guideCoverPageHref.empty()) {
    LOG_DBG("EBP", "No cover from metadata, trying guide cover page: %s", opfParser.guideCoverPageHref.c_str());
    size_t coverPageSize;
    uint8_t* coverPageData = readItemContentsToBytes(opfParser.guideCoverPageHref, &coverPageSize, true);
    if (coverPageData) {
      const std::string coverPageHtml(reinterpret_cast<char*>(coverPageData), coverPageSize);
      free(coverPageData);

      // Determine base path of the cover page for resolving relative image references
      std::string coverPageBase;
      const auto lastSlash = opfParser.guideCoverPageHref.rfind('/');
      if (lastSlash != std::string::npos) {
        coverPageBase = opfParser.guideCoverPageHref.substr(0, lastSlash + 1);
      }

      // Search for image references: xlink:href="..." (SVG) and src="..." (img)
      std::string imageRef;
      for (const char* pattern : {"xlink:href=\"", "src=\""}) {
        auto pos = coverPageHtml.find(pattern);
        while (pos != std::string::npos) {
          pos += strlen(pattern);
          const auto endPos = coverPageHtml.find('"', pos);
          if (endPos != std::string::npos) {
            const auto ref = std::string_view{coverPageHtml}.substr(pos, endPos - pos);
            // Cover BMP generation supports JPG/PNG/GIF. Skip unsupported wrappers so a later
            // supported raster image can still be selected.
            if (FsHelpers::hasPngExtension(ref) || FsHelpers::hasJpgExtension(ref) || FsHelpers::hasGifExtension(ref)) {
              imageRef = ref;
              break;
            }
          }
          pos = coverPageHtml.find(pattern, pos);
        }
        if (!imageRef.empty()) break;
      }

      if (!imageRef.empty()) {
        bookMetadata.coverItemHref = FsHelpers::normalisePath(FsHelpers::decodeUriEscapes(coverPageBase + imageRef));
        LOG_DBG("EBP", "Found cover image from guide: %s", bookMetadata.coverItemHref.c_str());
      }
    }
  }

  bookMetadata.textReferenceHref = opfParser.textReferenceHref;

  if (!opfParser.tocNcxPath.empty()) {
    tocNcxItem = opfParser.tocNcxPath;
  }

  if (!opfParser.tocNavPath.empty()) {
    tocNavItem = opfParser.tocNavPath;
  }

  if (!opfParser.cssFiles.empty()) {
    cssFiles = opfParser.cssFiles;
  }

  LOG_DBG("EBP", "Successfully parsed content.opf");
  return true;
}

bool Epub::parseTocNcxFile(ZipFile* sharedZip) const {
  // the ncx file should have been specified in the content.opf file
  if (tocNcxItem.empty()) {
    LOG_DBG("EBP", "No ncx file specified");
    return false;
  }

  LOG_DBG("EBP", "Parsing toc ncx file: %s", tocNcxItem.c_str());

  size_t ncxSize;
  if (sharedZip) sharedZip->restartMemberSearch();
  const auto path = sharedZip ? FsHelpers::normalisePath(tocNcxItem) : std::string();
  const bool sizeFound =
      sharedZip ? sharedZip->getInflatedFileSize(path.c_str(), &ncxSize) : getItemSize(tocNcxItem, &ncxSize);
  if (!sizeFound) {
    LOG_ERR("EBP", "Could not get size of toc ncx file");
    return false;
  }

  TocNcxParser ncxParser(contentBasePath, ncxSize, bookMetadataCache.get());

  if (!ncxParser.setup()) {
    LOG_ERR("EBP", "Could not setup toc ncx parser");
    return false;
  }

  // Stream the decompressed NCX straight into the parser instead of round-tripping
  // through a temp file on the SD card (decompress -> write -> reopen -> reread -> delete).
  const bool read = sharedZip ? sharedZip->readFileToStream(path.c_str(), ncxParser, 1024)
                              : readItemContentsToStream(tocNcxItem, ncxParser, 1024);
  if (!read) {
    LOG_ERR("EBP", "Could not read toc ncx file");
    return false;
  }

  LOG_DBG("EBP", "Parsed TOC items");
  return true;
}

bool Epub::parseTocNavFile(ZipFile* sharedZip) const {
  // the nav file should have been specified in the content.opf file (EPUB 3)
  if (tocNavItem.empty()) {
    LOG_DBG("EBP", "No nav file specified");
    return false;
  }

  LOG_DBG("EBP", "Parsing toc nav file: %s", tocNavItem.c_str());

  size_t navSize;
  if (sharedZip) sharedZip->restartMemberSearch();
  const auto path = sharedZip ? FsHelpers::normalisePath(tocNavItem) : std::string();
  const bool sizeFound =
      sharedZip ? sharedZip->getInflatedFileSize(path.c_str(), &navSize) : getItemSize(tocNavItem, &navSize);
  if (!sizeFound) {
    LOG_ERR("EBP", "Could not get size of toc nav file");
    return false;
  }

  // Note: We can't use `contentBasePath` here as the nav file may be in a different folder to the content.opf
  // and the HTMLX nav file will have hrefs relative to itself
  const std::string navContentBasePath = tocNavItem.substr(0, tocNavItem.find_last_of('/') + 1);
  TocNavParser navParser(navContentBasePath, navSize, bookMetadataCache.get());

  if (!navParser.setup()) {
    LOG_ERR("EBP", "Could not setup toc nav parser");
    return false;
  }

  // Stream the decompressed nav document straight into the parser instead of round-tripping
  // through a temp file on the SD card (decompress -> write -> reopen -> reread -> delete).
  const bool read = sharedZip ? sharedZip->readFileToStream(path.c_str(), navParser, 1024)
                              : readItemContentsToStream(tocNavItem, navParser, 1024);
  if (!read) {
    LOG_ERR("EBP", "Could not read toc nav file");
    return false;
  }

  LOG_DBG("EBP", "Parsed TOC nav items");
  return true;
}

void Epub::discoverCssFilesFromZip(ZipFile* sharedZip) {
  const std::string& opfDir = contentBasePath;
  ZipFile localZip(filepath);
  auto& zf = sharedZip ? *sharedZip : localZip;

  if (!zf.enumerateFilePaths([&](std::string_view filePath) {
        if (!opfDir.empty() && filePath.find(opfDir) != 0) {
          return;
        }

        if (!FsHelpers::hasCssExtension(filePath)) {
          return;
        }

        if (std::find(cssFiles.begin(), cssFiles.end(), filePath) != cssFiles.end()) {
          return;
        }

        LOG_DBG("EBP", "Discovered CSS file via ZIP enumeration: %.*s", (int)filePath.size(), filePath.data());
        cssFiles.push_back(std::string{filePath});
      })) {
    LOG_ERR("EBP", "Failed to enumerate ZIP file paths for CSS discovery");
  }
}

CssParser::ParseResult Epub::parseCssFiles(const CssParser::CacheStatus existingCacheStatus) const {
  // Maximum CSS file size we'll attempt to parse (uncompressed)
  // Larger files risk memory exhaustion on ESP32
  constexpr size_t MAX_CSS_FILE_SIZE = 128 * 1024;  // 128KB
  // Minimum heap required before attempting CSS parsing
  constexpr size_t MIN_HEAP_FOR_CSS_PARSING = 64 * 1024;  // 64KB

  if (cssFiles.empty()) {
    LOG_DBG("EBP", "No CSS files to parse, but CssParser created for inline styles");
  }

  LOG_DBG("EBP", "CSS files to parse: %zu", cssFiles.size());

  const bool hasPartialCache = existingCacheStatus == CssParser::CacheStatus::Partial;
  cssParser->clear();

  // Some converters emit one byte-identical stylesheet per chapter (100+ .css
  // entries), and each parse costs a zip locate plus an SD extract round-trip.
  // Match each normalized CSS path to its central-directory (CRC32,
  // compressed size) without throwing container allocations, then parse only
  // the first of each identical pair. If scratch allocation fails, parsing all
  // stylesheets is slower but remains correct.
  struct CssDedupEntry {
    uint64_t pathHash = 0;
    uint64_t contentKey = 0;
    size_t cssIndex = 0;
  };
  std::unique_ptr<CssDedupEntry[]> dedupEntries;
  if (cssFiles.size() > 1) {
    dedupEntries = makeUniqueNoThrow<CssDedupEntry[]>(cssFiles.size());
  }
  if (dedupEntries) {
    for (size_t i = 0; i < cssFiles.size(); i++) {
      dedupEntries[i].pathHash = ZipFile::fnvHash64(cssFiles[i].data(), cssFiles[i].size());
      dedupEntries[i].cssIndex = i;
    }
    std::sort(dedupEntries.get(), dedupEntries.get() + cssFiles.size(),
              [](const CssDedupEntry& lhs, const CssDedupEntry& rhs) { return lhs.pathHash < rhs.pathHash; });

    ZipFile(filepath).enumerateFileEntries([&](std::string_view entryPath, uint32_t crc32, uint32_t compressedSize) {
      if (!FsHelpers::hasCssExtension(entryPath)) {
        return;
      }

      const uint64_t pathHash = ZipFile::fnvHash64(entryPath.data(), entryPath.size());
      auto* match = std::lower_bound(
          dedupEntries.get(), dedupEntries.get() + cssFiles.size(), pathHash,
          [](const CssDedupEntry& candidate, const uint64_t hash) { return candidate.pathHash < hash; });
      for (const auto* end = dedupEntries.get() + cssFiles.size(); match != end && match->pathHash == pathHash;
           match++) {
        if (entryPath == cssFiles[match->cssIndex]) {
          match->contentKey = (static_cast<uint64_t>(crc32) << 32) | compressedSize;
          break;
        }
      }
    });
    std::sort(dedupEntries.get(), dedupEntries.get() + cssFiles.size(),
              [](const CssDedupEntry& lhs, const CssDedupEntry& rhs) { return lhs.cssIndex < rhs.cssIndex; });
  } else if (cssFiles.size() > 1) {
    LOG_ERR("EBP", "Insufficient heap for CSS deduplication; parsing every stylesheet");
  }

  size_t skippedDuplicates = 0;
  CssParser::ParseResult parseResult = CssParser::ParseResult::Complete;

  // No cache yet - parse CSS files
  for (size_t cssIndex = 0; cssIndex < cssFiles.size(); cssIndex++) {
    const auto& cssPath = cssFiles[cssIndex];
    const uint64_t dedupKey = dedupEntries ? dedupEntries[cssIndex].contentKey : 0;
    if (dedupKey != 0) {
      const bool seen =
          std::any_of(dedupEntries.get(), dedupEntries.get() + cssIndex,
                      [dedupKey](const CssDedupEntry& candidate) { return candidate.contentKey == dedupKey; });
      if (seen) {
        skippedDuplicates++;
        continue;
      }
    }
    LOG_DBG("EBP", "Parsing CSS file: %s", cssPath.c_str());

    // Check heap before parsing - CSS parsing allocates heavily
    const uint32_t freeHeap = ESP.getFreeHeap();
    if (freeHeap < MIN_HEAP_FOR_CSS_PARSING) {
      LOG_ERR("EBP", "Insufficient heap for CSS parsing (%u bytes free, need %zu), skipping: %s", freeHeap,
              MIN_HEAP_FOR_CSS_PARSING, cssPath.c_str());
      if (parseResult == CssParser::ParseResult::Complete) {
        parseResult = CssParser::ParseResult::Partial;
      }
      continue;
    }

    // Check CSS file size before decompressing - skip files that are too large
    size_t cssFileSize = 0;
    if (getItemSize(cssPath, &cssFileSize)) {
      if (cssFileSize > MAX_CSS_FILE_SIZE) {
        LOG_ERR("EBP", "CSS file too large (%zu bytes > %zu max), skipping: %s", cssFileSize, MAX_CSS_FILE_SIZE,
                cssPath.c_str());
        if (parseResult == CssParser::ParseResult::Complete) {
          parseResult = CssParser::ParseResult::Partial;
        }
        continue;
      }
    }

    // Extract CSS file to temp location
    const auto tmpCssPath = getCachePath() + "/.tmp.css";
    HalFile tempCssFile;
    if (!Storage.openFileForWrite("EBP", tmpCssPath, tempCssFile)) {
      LOG_ERR("EBP", "Could not create temp CSS file");
      parseResult = CssParser::ParseResult::Error;
      continue;
    }
    if (!readItemContentsToStream(cssPath, tempCssFile, 1024)) {
      LOG_ERR("EBP", "Could not read CSS file: %s", cssPath.c_str());
      // Explicitly close() file before calling Storage.remove()
      tempCssFile.close();
      Storage.remove(tmpCssPath.c_str());
      parseResult = CssParser::ParseResult::Error;
      continue;
    }
    // Explicitly close() file before reopening for reading
    tempCssFile.close();

    // Parse the CSS file
    if (!Storage.openFileForRead("EBP", tmpCssPath, tempCssFile)) {
      LOG_ERR("EBP", "Could not open temp CSS file for reading");
      Storage.remove(tmpCssPath.c_str());
      parseResult = CssParser::ParseResult::Error;
      continue;
    }
    const size_t cssDirEnd = cssPath.find_last_of('/');
    const std::string_view cssDir =
        cssDirEnd == std::string::npos ? std::string_view{} : std::string_view(cssPath).substr(0, cssDirEnd + 1);
    const CssParser::ParseResult streamResult = cssParser->loadFromStream(tempCssFile, cssDir);
    // Explicitly close() file before calling Storage.remove()
    tempCssFile.close();
    Storage.remove(tmpCssPath.c_str());
    if (streamResult == CssParser::ParseResult::Error) {
      parseResult = CssParser::ParseResult::Error;
    } else if (streamResult == CssParser::ParseResult::Partial && parseResult == CssParser::ParseResult::Complete) {
      parseResult = CssParser::ParseResult::Partial;
    }
  }

  if (parseResult == CssParser::ParseResult::Error) {
    LOG_ERR("EBP", "CSS parse failed; preserving any previous cache for a later retry");
    cssParser->clear();
    return parseResult;
  }

  if (parseResult == CssParser::ParseResult::Partial && cssParser->empty()) {
    LOG_ERR("EBP", "CSS parsing stopped before any usable rules were loaded; cache will not be replaced");
    cssParser->clear();
    return CssParser::ParseResult::Error;
  }

  if (parseResult == CssParser::ParseResult::Partial && hasPartialCache) {
    LOG_DBG("EBP", "CSS retry remained partial; preserving the previous partial cache");
    cssParser->clear();
    return parseResult;
  }

  // A partial cache remains useful for this session, but its header ensures a
  // later EPUB load retries the source stylesheets when more heap is available.
  if (!cssParser->saveToCache(parseResult == CssParser::ParseResult::Complete)) {
    LOG_ERR("EBP", "Failed to save CSS rules to cache");
    cssParser->clear();
    return CssParser::ParseResult::Error;
  }
  if (!cssParser->saveFontFaces()) {
    LOG_ERR("EBP", "Failed to save @font-face rules");
  }

  LOG_DBG("EBP", "Loaded %zu CSS style rules from %zu files (%zu identical duplicates skipped, %s)",
          cssParser->ruleCount(), cssFiles.size(), skippedDuplicates,
          parseResult == CssParser::ParseResult::Complete ? "complete" : "partial");
  cssParser->clear();
  return parseResult;
}

// load in the meta data for the epub file
// Opens the optional encrypted-entry accessor. A null result without an error
// means normal ZIP reads should be used. A hard error refuses the open with a
// user-presentable reason.
bool Epub::openProtection() {
  std::string err;
  decryptor = freeink::content::openProtectedBook(filepath, err);
  if (!err.empty()) {
    LOG_ERR("EBP", "protected content unavailable: %s", err.c_str());
    protectionError = err;
    return false;
  }
  if (decryptor) {
    LOG_DBG("EBP", "protected content; on-read access path open");
  }
  return true;
}

bool Epub::load(const bool buildIfMissing, const bool skipLoadingCss) {
  LOG_DBG("EBP", "Loading ePub: %s", filepath.c_str());

  if (!openProtection()) return false;

  // Initialize spine/TOC cache
  bookMetadataCache = makeUniqueNoThrow<BookMetadataCache>(cachePath);
  // Always create CssParser - needed for inline style parsing even without CSS files
  cssParser = makeUniqueNoThrow<CssParser>(cachePath);
  if (!bookMetadataCache || !cssParser) {
    LOG_ERR("EBP", "OOM: metadata cache or CSS parser");
    return false;
  }

  // Try to load existing cache first
  if (bookMetadataCache->load()) {
    if (Txt::isTxtOrMd(filepath)) {
      if (!Txt::validateCache(filepath, cachePath, bookMetadataCache->getCumulativeSize(0))) {
        LOG_DBG("EBP", "TXT/MD cache invalid or outdated: %s", filepath.c_str());
        if (!buildIfMissing) {
          return false;
        }
        bookMetadataCache = makeUniqueNoThrow<BookMetadataCache>(cachePath);
        if (!bookMetadataCache) {
          LOG_ERR("EBP", "OOM: TXT/MD metadata cache");
          return false;
        }
        return Txt::buildTxtCache(filepath, cachePath, bookMetadataCache);
      }
      LOG_DBG("EBP", "Loaded TXT/MD from cache: %s", filepath.c_str());
      return true;
    }
    if (!skipLoadingCss) {
      const CssParser::CacheStatus cacheStatus = cssParser->inspectCache();
      CssParser::CacheLoadResult cacheLoadResult = CssParser::CacheLoadResult::Invalid;
      if (cacheStatus == CssParser::CacheStatus::Complete) {
        cacheLoadResult = cssParser->loadFromCache();
      }

      if (cacheLoadResult == CssParser::CacheLoadResult::LowMemory) {
        LOG_ERR("EBP", "Insufficient heap to load CSS cache; keeping it for a later retry");
      } else if (cacheLoadResult != CssParser::CacheLoadResult::Complete) {
        LOG_DBG("EBP", "CSS cache missing, partial, or invalid; attempting to parse source stylesheets");
        if (cacheStatus == CssParser::CacheStatus::Invalid ||
            (cacheStatus == CssParser::CacheStatus::Complete &&
             cacheLoadResult == CssParser::CacheLoadResult::Invalid)) {
          cssParser->deleteCache();
        }

        BookMetadataCache::BookMetadata cachedMetadata = bookMetadataCache->coreMetadata;
        CssParser::ParseResult cssParseResult = CssParser::ParseResult::Error;
        if (!parseContentOpf(cachedMetadata, /*writeSpineEntries=*/false)) {
          LOG_ERR("EBP", "Could not parse content.opf from cached bookMetadata for CSS files");
        } else {
          discoverCssFilesFromZip();
          bookMetadataCache.reset();
          cssParseResult = parseCssFiles(cacheStatus);
        }
        bookMetadataCache.reset();
        bookMetadataCache = makeUniqueNoThrow<BookMetadataCache>(cachePath);
        if (!bookMetadataCache || !bookMetadataCache->load()) {
          LOG_ERR("EBP", "Failed to reload cache after CSS rebuild");
          return false;
        }
        const bool cssCacheChanged =
            cssParseResult == CssParser::ParseResult::Complete ||
            (cssParseResult == CssParser::ParseResult::Partial && cacheStatus != CssParser::CacheStatus::Partial);
        if (cssCacheChanged) {
          // The CSS cache changed, so section caches must use the same rule set.
          Storage.removeDir((cachePath + "/sections").c_str());
        }
      }
    }
    // Release the resolved CSS rule map: it is only needed transiently while building
    // section caches, and createSectionFile reloads it from cache on demand. Holding it
    // resident pins tens of KB for the whole reading session (more on warm resume into
    // an already-cached chapter, where createSectionFile never runs to clear it).
    cssParser->clear();
    LOG_DBG("EBP", "Loaded ePub: %s", filepath.c_str());
    return true;
  }

  // If we didn't load from cache above and we aren't allowed to build, fail now
  if (!buildIfMissing) {
    return false;
  }

  if (Txt::isTxtOrMd(filepath)) {
    return Txt::buildTxtCache(filepath, cachePath, bookMetadataCache);
  }

  // Cache doesn't exist or is invalid, build it
  LOG_DBG("EBP", "Cache not found, building spine/TOC cache");
  setupCacheDir();

  const uint32_t indexingStart = millis();

  // Begin building cache - stream entries to disk immediately
  if (!bookMetadataCache->beginWrite()) {
    LOG_ERR("EBP", "Could not begin writing cache");
    return false;
  }

  // Keep size lookups and reads on the same open archive. Protected
  // entries still go through the content decryptor.
  ZipFile zip(filepath);
  ZipFile* sharedZip = !decryptor && zip.open() ? &zip : nullptr;

  // OPF Pass
  const uint32_t opfStart = millis();
  BookMetadataCache::BookMetadata bookMetadata;
  if (!bookMetadataCache->beginContentOpfPass()) {
    LOG_ERR("EBP", "Could not begin writing content.opf pass");
    return false;
  }
  if (!parseContentOpf(bookMetadata, true, false, sharedZip, /*normalizeLookup=*/sharedZip != nullptr)) {
    LOG_ERR("EBP", "Could not parse content.opf");
    return false;
  }
  discoverCssFilesFromZip(sharedZip);
  if (!bookMetadataCache->endContentOpfPass()) {
    LOG_ERR("EBP", "Could not end writing content.opf pass");
    return false;
  }
  LOG_DBG("EBP", "OPF pass completed in %lu ms", millis() - opfStart);

  // TOC Pass - try EPUB 3 nav first, fall back to NCX
  const uint32_t tocStart = millis();
  if (!bookMetadataCache->beginTocPass()) {
    LOG_ERR("EBP", "Could not begin writing toc pass");
    return false;
  }

  bool tocParsed = false;

  // Try EPUB 3 nav document first (preferred)
  if (!tocNavItem.empty()) {
    LOG_DBG("EBP", "Attempting to parse EPUB 3 nav document");
    tocParsed = parseTocNavFile(sharedZip);
  }

  // Fall back to NCX if nav parsing failed or wasn't available
  if (!tocParsed && !tocNcxItem.empty()) {
    LOG_DBG("EBP", "Falling back to NCX TOC");
    tocParsed = parseTocNcxFile(sharedZip);
  }

  if (!tocParsed) {
    LOG_ERR("EBP", "Warning: Could not parse any TOC format");
    // Continue anyway - book will work without TOC
  }

  if (!bookMetadataCache->endTocPass()) {
    LOG_ERR("EBP", "Could not end writing toc pass");
    return false;
  }
  if (sharedZip) zip.close();
  LOG_DBG("EBP", "TOC pass completed in %lu ms", millis() - tocStart);

  // Close the cache files
  if (!bookMetadataCache->endWrite()) {
    LOG_ERR("EBP", "Could not end writing cache");
    return false;
  }

  // Build final book.bin
  const uint32_t buildStart = millis();
  if (!bookMetadataCache->buildBookBin(filepath, bookMetadata)) {
    LOG_ERR("EBP", "Could not update mappings and sizes");
    return false;
  }
  LOG_DBG("EBP", "buildBookBin completed in %lu ms", millis() - buildStart);
  LOG_DBG("EBP", "Total indexing completed in %lu ms", millis() - indexingStart);

  if (!bookMetadataCache->cleanupTmpFiles()) {
    LOG_DBG("EBP", "Could not cleanup tmp files - ignoring");
  }

  if (!skipLoadingCss) {
    // Parse CSS before reloading book.bin to leave more heap for CSS rule-table growth.
    bookMetadataCache.reset();
    if (parseCssFiles(cssParser->inspectCache()) != CssParser::ParseResult::Error) {
      Storage.removeDir((cachePath + "/sections").c_str());
    }
  }

  // Reload the cache from disk so it's in the correct state
  bookMetadataCache = makeUniqueNoThrow<BookMetadataCache>(cachePath);
  if (!bookMetadataCache || !bookMetadataCache->load()) {
    LOG_ERR("EBP", "Failed to reload cache after writing");
    return false;
  }

  LOG_DBG("EBP", "Loaded ePub: %s", filepath.c_str());
  return true;
}

bool Epub::loadMetadata(std::string& title, std::string& author) {
  title.clear();
  author.clear();

  if (Txt::isTxtOrMd(filepath)) {
    title = utf8ComposeNfc(FsHelpers::getFileNameWithoutExtension(filepath));
    return true;
  }

  auto metadataCache = makeUniqueNoThrow<BookMetadataCache>(cachePath);
  if (metadataCache && metadataCache->load()) {
    title = metadataCache->coreMetadata.title;
    author = metadataCache->coreMetadata.author;
    return true;
  }
  if (!metadataCache) {
    LOG_ERR("EBP", "Could not allocate metadata cache reader");
  }
  metadataCache.reset();

  ZipFile zip(filepath);
  if (!zip.open()) {
    LOG_DBG("EBP", "Could not open ePub for package metadata: %s", filepath.c_str());
    return false;
  }

  BookMetadataCache::BookMetadata metadata;
  const bool loaded = parseContentOpf(metadata, /*writeSpineEntries=*/false, /*metadataOnly=*/true, &zip);
  zip.close();
  if (!loaded) return false;

  title = std::move(metadata.title);
  author = std::move(metadata.author);
  return true;
}

bool Epub::loadSyncMetadata(SyncMetadata& metadata) {
  metadata = {};

  ZipFile zip(filepath);
  if (!zip.open()) {
    LOG_DBG("EBP", "Could not open ePub for sync metadata: %s", filepath.c_str());
    return false;
  }

  std::string contentOpfFilePath;
  if (!findContentOpfFile(&contentOpfFilePath, &zip)) {
    zip.close();
    return false;
  }

  size_t contentOpfSize;
  if (!zip.getInflatedFileSize(contentOpfFilePath.c_str(), &contentOpfSize)) {
    zip.close();
    return false;
  }

  const std::string basePath = contentOpfFilePath.substr(0, contentOpfFilePath.find_last_of('/') + 1);
  ContentOpfParser parser(cachePath, basePath, contentOpfSize, nullptr, true);
  if (!parser.setup()) {
    zip.close();
    return false;
  }

  const bool read = zip.readFileToStream(contentOpfFilePath.c_str(), parser, 1024, true);
  zip.close();
  if (!read) return false;

  metadata.isbn = std::move(parser.isbn);
  metadata.asin = std::move(parser.asin);
  metadata.series = std::move(parser.series);
  metadata.seriesIndex = parser.seriesIndex;
  return true;
}

bool Epub::clearCache() const {
  if (!Storage.exists(cachePath.c_str())) {
    LOG_DBG("EPB", "Cache does not exist, no action needed");
    return true;
  }

  if (!Storage.removeDir(cachePath.c_str())) {
    LOG_ERR("EPB", "Failed to clear cache");
    return false;
  }

  LOG_DBG("EPB", "Cache cleared successfully");
  return true;
}

void Epub::setupCacheDir() const {
  if (Storage.exists(cachePath.c_str())) {
    return;
  }

  Storage.mkdir(cachePath.c_str());
}

const std::string& Epub::getCachePath() const { return cachePath; }

const std::string& Epub::getPath() const { return filepath; }

const std::string& Epub::getTitle() const {
  static std::string blank;
  if (!bookMetadataCache || !bookMetadataCache->isLoaded()) return blank;
  return bookMetadataCache->coreMetadata.title;
}

const std::string& Epub::getAuthor() const {
  static std::string blank;
  if (!bookMetadataCache || !bookMetadataCache->isLoaded()) return blank;
  return bookMetadataCache->coreMetadata.author;
}

const std::string& Epub::getLanguage() const {
  static std::string blank;
  if (!bookMetadataCache || !bookMetadataCache->isLoaded()) return blank;
  return bookMetadataCache->coreMetadata.language;
}

std::string Epub::getCoverBmpPath(bool cropped, bool originalThresholds) const {
  const auto coverFileName = std::string("cover") +
                             (originalThresholds ? std::string("_original") + panelGrayLevelsTag() : "_legacy_v2") +
                             (cropped ? "_crop" : "");
  return cachePath + "/" + coverFileName + ".bmp";
}

namespace {
StaticSemaphore_t gifGenerationMutexStorage;
const SemaphoreHandle_t gifGenerationMutex = xSemaphoreCreateMutexStatic(&gifGenerationMutexStorage);

void removeGifTemporaryFile(const std::string& path) {
  if (!Storage.remove(path.c_str()) && Storage.exists(path.c_str())) {
    LOG_ERR("EBP", "Failed to remove GIF temporary file: %s", path.c_str());
  }
}

bool extractGifCover(const Epub& epub, const std::string& href, const std::string& path) {
  HalFile file;
  bool success = false;
  const ScopedCleanup cleanup{[&]() {
    file.close();
    if (!success) removeGifTemporaryFile(path);
  }};
  if (!Storage.openFileForWrite("EBP", path, file)) {
    LOG_ERR("EBP", "Failed to create GIF extraction file: %s", path.c_str());
    return false;
  }
  GifLimitedWriter limited(file, GifCommon::MAX_FILE_BYTES);
  success = epub.readItemContentsToStream(href, limited, 1024);
  const bool closed = file.close();
  success = success && closed;
  if (!success) LOG_ERR("EBP", "GIF extraction failed, exceeded byte limit, or could not close: %s", path.c_str());
  return success;
}

template <typename Convert>
bool generateGifBmp(const Epub& epub, const std::string& href, const std::string& bmpPath, Convert convert) {
  if (!gifGenerationMutex || xSemaphoreTake(gifGenerationMutex, portMAX_DELAY) != pdTRUE) {
    LOG_ERR("EBP", "Failed to lock GIF cache generation");
    return false;
  }
  const ScopedCleanup unlock{[]() { xSemaphoreGive(gifGenerationMutex); }};
  // Another caller may have completed this cache while we waited.
  if (Storage.exists(bmpPath.c_str())) return true;

  const auto gifTempPath = epub.getCachePath() + "/.cover.gif";
  const auto bmpTempPath = bmpPath + ".tmp";
  if (!extractGifCover(epub, href, gifTempPath)) return false;

  HalFile gifFile;
  if (!Storage.openFileForRead("EBP", gifTempPath, gifFile)) {
    LOG_ERR("EBP", "Failed to open extracted GIF: %s", gifTempPath.c_str());
    removeGifTemporaryFile(gifTempPath);
    return false;
  }
  HalFile bmpFile;
  if (!Storage.openFileForWrite("EBP", bmpTempPath, bmpFile)) {
    LOG_ERR("EBP", "Failed to create GIF BMP: %s", bmpPath.c_str());
    gifFile.close();
    removeGifTemporaryFile(gifTempPath);
    removeGifTemporaryFile(bmpTempPath);
    return false;
  }

  bool success = convert(gifFile, bmpFile);
  const bool sourceClosed = gifFile.close();
  const bool outputClosed = bmpFile.close();
  success = success && sourceClosed && outputClosed;
  removeGifTemporaryFile(gifTempPath);
  if (success && !Storage.rename(bmpTempPath.c_str(), bmpPath.c_str())) {
    LOG_ERR("EBP", "Failed to publish GIF BMP: %s", bmpPath.c_str());
    success = false;
  }
  if (!success) removeGifTemporaryFile(bmpTempPath);
  return success;
}
}  // namespace

#if CROSSPOINT_GRAY_UI
// On a gray-UI panel a cover carries an 8-bit gray copy after its 2-bit
// pixels, for the 16-level sleep screen. One made before that is made again.
static bool coverUpToDate(const std::string& path) {
  return Storage.exists(path.c_str()) && !Bitmap::lacksGrayCopy(path);
}
// Records that no gray copy will follow, so the cover is not made again.
static void markCoverWithoutGray(const std::string& path) {
  HalFile marker;
  if (Storage.openFileForWrite("EBP", path + ".nogray", marker)) marker.close();
}
// Upgrade a usable cover in place. Only the optional second BMP is overwritten.
static bool appendCoverGray(const std::string& path, HalFile& source, bool cropped,
                            bool (*convert)(HalFile&, Print&, bool)) {
  auto file = Storage.open(path.c_str(), O_RDWR);
  if (!file) return Storage.exists(path.c_str());
  Bitmap base(file);
  if (base.parseHeaders() != BmpReaderError::Ok || file.size() < base.dataEnd()) return false;
  if (!file.seek(base.dataEnd()) || !convert(source, file, cropped)) markCoverWithoutGray(path);
  return true;  // The original pixels are usable even if the gray write failed.
}
#else
static bool coverUpToDate(const std::string& path) { return Storage.exists(path.c_str()); }
#endif

bool Epub::generateCoverBmp(bool cropped, bool originalThresholds) const {
  // Already generated, return true
  if (coverUpToDate(getCoverBmpPath(cropped, originalThresholds))) {
    return true;
  }

  if (!bookMetadataCache || !bookMetadataCache->isLoaded()) {
    LOG_ERR("EBP", "Cannot generate cover BMP, cache not loaded");
    return false;
  }

  const auto coverImageHref = bookMetadataCache->coreMetadata.coverItemHref;
  if (coverImageHref.empty()) {
    LOG_ERR("EBP", "No known cover image");
    return false;
  }

  if (Txt::isTxtOrMd(filepath)) {
    const bool converted = Txt::convertCoverImageToBmp(coverImageHref, getCoverBmpPath(cropped, originalThresholds), 0,
                                                       cropped, originalThresholds);
#if CROSSPOINT_GRAY_UI
    if (converted) markCoverWithoutGray(getCoverBmpPath(cropped, originalThresholds));
#endif
    return converted;
  }

  if (FsHelpers::hasJpgExtension(coverImageHref)) {
    LOG_DBG("EBP", "Generating BMP from JPG cover image (%s mode%s)", cropped ? "cropped" : "fit",
            originalThresholds ? ", original thresholds" : "");
    const auto coverJpgTempPath = getCachePath() + "/.cover.jpg";
    if (!extractItemToFile(coverImageHref, coverJpgTempPath)) return false;

    HalFile coverJpg;
    if (!Storage.openFileForRead("EBP", coverJpgTempPath, coverJpg)) {
      return false;
    }

#if CROSSPOINT_GRAY_UI
    if (appendCoverGray(getCoverBmpPath(cropped, originalThresholds), coverJpg, cropped,
                        JpegToBmpConverter::jpegFileToGray8BmpStream)) {
      coverJpg.close();
      Storage.remove(coverJpgTempPath.c_str());
      return true;
    }
#endif
    HalFile coverBmp;
    if (!Storage.openFileForWrite("EBP", getCoverBmpPath(cropped, originalThresholds), coverBmp)) {
      return false;
    }
    const bool success = JpegToBmpConverter::jpegFileToBmpStream(coverJpg, coverBmp, cropped, originalThresholds);
#if CROSSPOINT_GRAY_UI
    // The 8-bit gray copy goes straight after the 2-bit pixels, in the same file.
    if (success && !(coverJpg.seek(0) && JpegToBmpConverter::jpegFileToGray8BmpStream(coverJpg, coverBmp, cropped))) {
      markCoverWithoutGray(getCoverBmpPath(cropped, originalThresholds));
    }
#endif
    // Explicitly close() files before calling Storage.remove()
    coverJpg.close();
    coverBmp.close();
    Storage.remove(coverJpgTempPath.c_str());

    if (!success) {
      LOG_ERR("EBP", "Failed to generate BMP from cover image");
      Storage.remove(getCoverBmpPath(cropped, originalThresholds).c_str());
    }
    LOG_DBG("EBP", "Generated BMP from JPG cover image, success: %s", success ? "yes" : "no");
    return success;
  }

  if (FsHelpers::hasPngExtension(coverImageHref)) {
    LOG_DBG("EBP", "Generating BMP from PNG cover image (%s mode%s)", cropped ? "cropped" : "fit",
            originalThresholds ? ", original thresholds" : "");
    const auto coverPngTempPath = getCachePath() + "/.cover.png";
    if (!extractItemToFile(coverImageHref, coverPngTempPath)) return false;

    HalFile coverPng;
    if (!Storage.openFileForRead("EBP", coverPngTempPath, coverPng)) {
      return false;
    }

#if CROSSPOINT_GRAY_UI
    if (appendCoverGray(getCoverBmpPath(cropped, originalThresholds), coverPng, cropped,
                        PngToBmpConverter::pngFileToGray8BmpStream)) {
      coverPng.close();
      Storage.remove(coverPngTempPath.c_str());
      return true;
    }
#endif
    HalFile coverBmp;
    if (!Storage.openFileForWrite("EBP", getCoverBmpPath(cropped, originalThresholds), coverBmp)) {
      return false;
    }
    const bool success = PngToBmpConverter::pngFileToBmpStream(coverPng, coverBmp, cropped, originalThresholds);
#if CROSSPOINT_GRAY_UI
    if (success && !(coverPng.seek(0) && PngToBmpConverter::pngFileToGray8BmpStream(coverPng, coverBmp, cropped))) {
      markCoverWithoutGray(getCoverBmpPath(cropped, originalThresholds));
    }
#endif
    // Explicitly close() files before calling Storage.remove()
    coverPng.close();
    coverBmp.close();
    Storage.remove(coverPngTempPath.c_str());

    if (!success) {
      LOG_ERR("EBP", "Failed to generate BMP from PNG cover image");
      Storage.remove(getCoverBmpPath(cropped, originalThresholds).c_str());
    }
    LOG_DBG("EBP", "Generated BMP from PNG cover image, success: %s", success ? "yes" : "no");
    return success;
  }

  if (FsHelpers::hasGifExtension(coverImageHref)) {
    const bool converted =
        generateGifBmp(*this, coverImageHref, getCoverBmpPath(cropped, originalThresholds),
                       [cropped, originalThresholds](HalFile& gif, Print& bmp) {
                         return GifToBmpConverter::gifFileToBmpStream(gif, bmp, cropped, originalThresholds);
                       });
#if CROSSPOINT_GRAY_UI
    if (converted) markCoverWithoutGray(getCoverBmpPath(cropped, originalThresholds));
#endif
    return converted;
  }

  LOG_ERR("EBP", "Cover image is not a supported format, skipping");
  return false;
}

std::string Epub::getThumbBmpPath() const { return cachePath + "/thumb_[HEIGHT].bmp"; }
std::string Epub::getThumbBmpPath(int height) const { return cachePath + "/thumb_" + std::to_string(height) + ".bmp"; }

bool Epub::generateThumbBmp(int height) const {
  // Already generated, return true
  if (Storage.exists(getThumbBmpPath(height).c_str())) {
    return true;
  }

  if (!bookMetadataCache || !bookMetadataCache->isLoaded()) {
    LOG_ERR("EBP", "Cannot generate thumb BMP, cache not loaded");
    return false;
  }

  return generateThumbBmpForCover(height, bookMetadataCache->coreMetadata.coverItemHref);
}

bool Epub::generateThumbBmpFromSource(int height) {
  if (Storage.exists(getThumbBmpPath(height).c_str())) return true;
  if (Txt::isTxtOrMd(filepath)) {
    std::string companionCover = Txt::findCompanionCoverImage(filepath);
    if (companionCover.empty()) return false;
    setupCacheDir();
    return generateThumbBmpForCover(height, companionCover);
  }
  // Parser input and metadata outlive parsing but exceed the small task stack budget.
  auto metadata = makeUniqueNoThrow<BookMetadataCache::BookMetadata>();
  auto zip = makeUniqueNoThrow<ZipFile>(filepath);
  if (!metadata || !zip) {
    LOG_ERR("EBP", "OOM: cover metadata");
    return false;
  }
  if (!zip->open()) {
    LOG_ERR("EBP", "Could not open EPUB for cover metadata");
    return false;
  }
  bool noCoverPathFound = false;
  if (!parseContentOpf(*metadata, /*writeSpineEntries=*/false, /*metadataOnly=*/false, zip.get(),
                       /*normalizeLookup=*/false, &noCoverPathFound)) {
    return false;
  }
  zip.reset();
  // The cover of a protected book is encrypted like everything else.
  if (!decryptor && !openProtection()) return false;
  setupCacheDir();
  // A guide path can exist even if its image could not be resolved.
  if (noCoverPathFound) {
    auto marker = Storage.open(getThumbBmpPath(height).c_str(), O_WRONLY | O_CREAT);
    if (!marker) LOG_ERR("EBP", "Could not cache missing thumbnail");
    return false;
  }
  return generateThumbBmpForCover(height, metadata->coverItemHref);
}

bool Epub::generateThumbBmpForCover(int height, const std::string& coverImageHref) const {
  if (coverImageHref.empty()) {
    LOG_DBG("EBP", "No known cover image for thumbnail");
    return false;
  }

  if (Txt::isTxtOrMd(filepath)) {
    return Txt::convertCoverImageToBmp(coverImageHref, getThumbBmpPath(height), height);
  }

  if (FsHelpers::hasJpgExtension(coverImageHref)) {
    LOG_DBG("EBP", "Generating thumb BMP from JPG cover image");
    const auto coverJpgTempPath = getCachePath() + "/.cover.jpg";
    if (!extractItemToFile(coverImageHref, coverJpgTempPath)) return false;

    HalFile coverJpg;
    if (!Storage.openFileForRead("EBP", coverJpgTempPath, coverJpg)) {
      return false;
    }

    HalFile thumbBmp;
    if (!Storage.openFileForWrite("EBP", getThumbBmpPath(height), thumbBmp)) {
      return false;
    }
    // Use smaller target size for Continue Reading card (half of screen: 240x400)
    // Generate 1-bit BMP for fast home screen rendering (no gray passes needed)
    int THUMB_TARGET_WIDTH = height * 0.6;
    int THUMB_TARGET_HEIGHT = height;
    const bool success = JpegToBmpConverter::jpegFileTo1BitBmpStreamWithSize(coverJpg, thumbBmp, THUMB_TARGET_WIDTH,
                                                                             THUMB_TARGET_HEIGHT);
    // Explicitly close() files before calling Storage.remove()
    coverJpg.close();
    thumbBmp.close();
    Storage.remove(coverJpgTempPath.c_str());

    if (!success) {
      LOG_ERR("EBP", "Failed to generate thumb BMP from JPG cover image");
      Storage.remove(getThumbBmpPath(height).c_str());
    }
    LOG_DBG("EBP", "Generated thumb BMP from JPG cover image, success: %s", success ? "yes" : "no");
    return success;
  } else if (FsHelpers::hasPngExtension(coverImageHref)) {
    LOG_DBG("EBP", "Generating thumb BMP from PNG cover image");
    const auto coverPngTempPath = getCachePath() + "/.cover.png";
    if (!extractItemToFile(coverImageHref, coverPngTempPath)) return false;

    HalFile coverPng;
    if (!Storage.openFileForRead("EBP", coverPngTempPath, coverPng)) {
      return false;
    }

    HalFile thumbBmp;
    if (!Storage.openFileForWrite("EBP", getThumbBmpPath(height), thumbBmp)) {
      return false;
    }
    int THUMB_TARGET_WIDTH = height * 0.6;
    int THUMB_TARGET_HEIGHT = height;
    const bool success =
        PngToBmpConverter::pngFileTo1BitBmpStreamWithSize(coverPng, thumbBmp, THUMB_TARGET_WIDTH, THUMB_TARGET_HEIGHT);
    // Explicitly close() files before calling Storage.remove()
    coverPng.close();
    thumbBmp.close();
    Storage.remove(coverPngTempPath.c_str());

    if (!success) {
      LOG_ERR("EBP", "Failed to generate thumb BMP from PNG cover image");
      Storage.remove(getThumbBmpPath(height).c_str());
    }
    LOG_DBG("EBP", "Generated thumb BMP from PNG cover image, success: %s", success ? "yes" : "no");
    return success;
  } else if (FsHelpers::hasGifExtension(coverImageHref)) {
    return generateGifBmp(*this, coverImageHref, getThumbBmpPath(height), [height](HalFile& gif, Print& bmp) {
      return GifToBmpConverter::gifFileTo1BitBmpStreamWithSize(gif, bmp, height * 0.6, height);
    });
  } else {
    LOG_ERR("EBP", "Cover image is not a supported format, skipping thumbnail");
  }

  // Write an empty bmp file to avoid generation attempts in the future
  HalFile thumbBmp;
  Storage.openFileForWrite("EBP", getThumbBmpPath(height), thumbBmp);
  return false;
}

uint8_t* Epub::readItemContentsToBytes(const std::string& itemHref, size_t* size, const bool trailingNullByte) const {
  if (itemHref.empty()) {
    LOG_DBG("EBP", "Failed to read item, empty href");
    return nullptr;
  }

  const std::string path = FsHelpers::normalisePath(itemHref);

  // Decode encrypted entries on demand in memory.
  if (decryptor && decryptor->isEncrypted(path)) {
    const size_t plainSize = decryptor->decryptedSize(path);
    if (plainSize > SIZE_MAX - (trailingNullByte ? 1 : 0)) return nullptr;
    const size_t total = plainSize + (trailingNullByte ? 1 : 0);
    uint8_t* content = static_cast<uint8_t*>(malloc(total > 0 ? total : 1));
    if (!content) {
      LOG_ERR("EBP", "insufficient memory for %s (%u bytes)", path.c_str(), static_cast<unsigned>(total));
      return nullptr;
    }
    struct BufferSink {
      uint8_t* data;
      size_t capacity;
      size_t written;
    } state{content, plainSize, 0};
    auto append = [](void* context, const uint8_t* data, size_t size) {
      auto* target = static_cast<BufferSink*>(context);
      if (size > target->capacity - target->written) return false;
      memcpy(target->data + target->written, data, size);
      target->written += size;
      return true;
    };
    if (!decryptor->decryptToSink(path, append, &state) || state.written != plainSize) {
      free(content);
      LOG_ERR("EBP", "content read failed for %s", path.c_str());
      return nullptr;
    }
    if (trailingNullByte) content[plainSize] = 0;
    if (size) *size = plainSize;
    return content;
  }

  const auto content = ZipFile(filepath).readFileToMemory(path.c_str(), size, trailingNullByte);
  if (!content) {
    LOG_DBG("EBP", "Failed to read item %s", path.c_str());
    return nullptr;
  }

  return content;
}

bool Epub::readItemContentsToStream(const std::string& itemHref, Print& out, const size_t chunkSize,
                                    const bool allowEarlyStop) const {
  if (itemHref.empty()) {
    LOG_DBG("EBP", "Failed to read item, empty href");
    return false;
  }

  if (Txt::isTxtOrMd(filepath)) {
    return Txt::streamTxtToHtml(filepath, out);
  }

  const std::string path = FsHelpers::normalisePath(itemHref);

  if (decryptor && decryptor->isEncrypted(path)) {
    auto append = [](void* context, const uint8_t* data, size_t size) {
      return static_cast<Print*>(context)->write(data, size) == size;
    };
    if (!decryptor->decryptToSink(path, append, &out)) {
      LOG_ERR("EBP", "content read failed for %s", path.c_str());
      return false;
    }
    return true;
  }

  return ZipFile(filepath).readFileToStream(path.c_str(), out, chunkSize, allowEarlyStop);
}

bool Epub::extractItemToFile(const std::string& itemHref, const std::string& destPath) const {
  HalFile out;
  if (!Storage.openFileForWrite("EBP", destPath, out)) {
    return false;
  }
  // Large images dominate lazy extraction. Match the section streamer size to
  // halve SD read/write calls while adding only 8 KB of transient ZIP buffers.
  const bool ok = readItemContentsToStream(itemHref, out, 8192);
  out.flush();
  out.close();
  if (!ok) {
    Storage.remove(destPath.c_str());
  }
  return ok;
}

bool Epub::getItemSize(const std::string& itemHref, size_t* size) const {
  if (Txt::isTxtOrMd(filepath)) {
    HalFile f;
    if (Storage.openFileForRead("EBP", filepath, f)) {
      if (size) *size = f.size();
      return true;
    }
    return false;
  }
  const std::string path = FsHelpers::normalisePath(itemHref);
  return ZipFile(filepath).getInflatedFileSize(path.c_str(), size);
}

int Epub::getSpineItemsCount() const {
  if (!bookMetadataCache || !bookMetadataCache->isLoaded()) {
    return 0;
  }
  return bookMetadataCache->getSpineCount();
}

size_t Epub::getCumulativeSpineItemSize(const int spineIndex) const {
  if (!bookMetadataCache || !bookMetadataCache->isLoaded()) {
    return 0;
  }
  return bookMetadataCache->getCumulativeSize(spineIndex);
}

BookMetadataCache::SpineEntry Epub::getSpineItem(const int spineIndex) const {
  if (!bookMetadataCache || !bookMetadataCache->isLoaded()) {
    LOG_ERR("EBP", "getSpineItem called but cache not loaded");
    return {};
  }

  if (spineIndex < 0 || spineIndex >= bookMetadataCache->getSpineCount()) {
    LOG_ERR("EBP", "getSpineItem index:%d is out of range", spineIndex);
    return bookMetadataCache->getSpineEntry(0);
  }

  return bookMetadataCache->getSpineEntry(spineIndex);
}

BookMetadataCache::TocEntry Epub::getTocItem(const int tocIndex) const {
  if (!bookMetadataCache || !bookMetadataCache->isLoaded()) {
    LOG_DBG("EBP", "getTocItem called but cache not loaded");
    return {};
  }

  if (tocIndex < 0 || tocIndex >= bookMetadataCache->getTocCount()) {
    LOG_DBG("EBP", "getTocItem index:%d is out of range", tocIndex);
    return {};
  }

  return bookMetadataCache->getTocEntry(tocIndex);
}

int Epub::getTocItemsCount() const {
  if (!bookMetadataCache || !bookMetadataCache->isLoaded()) {
    return 0;
  }

  return bookMetadataCache->getTocCount();
}

int Epub::getTocIndexForSpineIndex(const int spineIndex) const { return getSpineItem(spineIndex).tocIndex; }

int Epub::getSpineIndexForSize(const size_t bytes) const {
  if (!bookMetadataCache || !bookMetadataCache->isLoaded() || static_cast<uint64_t>(bytes) > UINT32_MAX) return -1;
  return bookMetadataCache->getSpineIndexForSize(static_cast<uint32_t>(bytes));
}

size_t Epub::getBookSize() const {
  if (!bookMetadataCache || !bookMetadataCache->isLoaded() || bookMetadataCache->getSpineCount() == 0) {
    return 0;
  }
  return getCumulativeSpineItemSize(getSpineItemsCount() - 1);
}

int Epub::getSpineIndexForTextReference() const {
  if (!bookMetadataCache || !bookMetadataCache->isLoaded()) {
    LOG_ERR("EBP", "getSpineIndexForTextReference called but cache not loaded");
    return 0;
  }
  LOG_DBG("EBP", "Core Metadata: cover(%d)=%s, textReference(%d)=%s",
          bookMetadataCache->coreMetadata.coverItemHref.size(), bookMetadataCache->coreMetadata.coverItemHref.c_str(),
          bookMetadataCache->coreMetadata.textReferenceHref.size(),
          bookMetadataCache->coreMetadata.textReferenceHref.c_str());

  if (bookMetadataCache->coreMetadata.textReferenceHref.empty()) {
    // there was no textReference in epub, so we return 0 (the first chapter)
    return 0;
  }

  // loop through spine items to get the correct index matching the text href
  for (size_t i = 0; i < getSpineItemsCount(); i++) {
    if (getSpineItem(i).href == bookMetadataCache->coreMetadata.textReferenceHref) {
      LOG_DBG("EBP", "Text reference %s found at index %d", bookMetadataCache->coreMetadata.textReferenceHref.c_str(),
              i);
      return i;
    }
  }
  // This should not happen, as we checked for empty textReferenceHref earlier
  LOG_DBG("EBP", "Section not found for text reference");
  return 0;
}

// Calculate progress in book (returns 0.0-1.0)
float Epub::calculateProgress(const int currentSpineIndex, const float currentSpineRead) const {
  const size_t bookSize = getBookSize();
  if (bookSize == 0) {
    return 0.0f;
  }
  const size_t prevChapterSize = (currentSpineIndex >= 1) ? getCumulativeSpineItemSize(currentSpineIndex - 1) : 0;
  const size_t curChapterSize = getCumulativeSpineItemSize(currentSpineIndex) - prevChapterSize;
  const float sectionProgSize = currentSpineRead * static_cast<float>(curChapterSize);
  const float totalProgress = static_cast<float>(prevChapterSize) + sectionProgSize;
  return totalProgress / static_cast<float>(bookSize);
}

int Epub::resolveHrefToSpineIndex(const std::string& href) const {
  if (!bookMetadataCache || !bookMetadataCache->isLoaded()) return -1;

  // Split before decoding so escaped '#' characters in filenames stay part of the path.
  const size_t hashPos = href.find('#');
  const std::string rawTarget = hashPos != std::string::npos ? href.substr(0, hashPos) : href;
  const std::string target = FsHelpers::normalisePath(FsHelpers::decodeUriEscapes(rawTarget));

  // Same-file reference (anchor-only)
  if (target.empty()) return -1;

  // Extract just the filename for comparison
  size_t targetSlash = target.find_last_of('/');
  std::string targetFilename = (targetSlash != std::string::npos) ? target.substr(targetSlash + 1) : target;

  // An exact path match anywhere beats the first filename-only match.
  int filenameMatch = -1;
  for (int i = 0; i < getSpineItemsCount(); i++) {
    const auto& spineHref = getSpineItem(i).href;
    if (spineHref == target) return i;
    if (filenameMatch != -1) continue;
    const size_t spineSlash = spineHref.find_last_of('/');
    if (spineHref.compare(spineSlash == std::string::npos ? 0 : spineSlash + 1, std::string::npos, targetFilename) == 0)
      filenameMatch = i;
  }
  return filenameMatch;
}
