#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "SdCardFontMap.h"
#include "VectorFontSupport.h"

struct SdCardFontFileInfo {
  // Filename, stored only when SdCardFontFamilyInfo::filePath() cannot rebuild
  // it: a .cpfont not named "<Family>_<size>.cpfont", or any vector file. Null
  // for the canonical name, so downloaded families keep no per-file heap strings
  // and the entry is two pointers wide (8 bytes on the ESP32-C3).
  std::unique_ptr<char[]> name;
  uint8_t pointSize = 0;  // Zero for direct TTF/OTF files.
  uint8_t style = 0;      // Converted families keep all styles in the same file.
                          // Vector family: resolved role (0=regular, 1=bold,
                          // 2=italic, 3=bold-italic). A loose file is always role 0.
  uint16_t weight = 400;  // Vector metadata weight (unused for .cpfont).
};

struct SdCardFontFamilyInfo {
  // Buffer size for filePath(), matching the installer's own path buffers.
  // Discovery drops files whose path would not fit, so every registered file
  // can be opened through filePath() with a buffer of this size.
  static constexpr size_t PATH_BUFFER_SIZE = 160;

  std::string name;  // directory name, e.g. "NotoSansCJK"
  std::vector<SdCardFontFileInfo> files;
  // SdCardFontRegistry::FONTS_DIR_HIDDEN or FONTS_DIR_VISIBLE: static storage,
  // never freed, so a pointer is enough.
  const char* root = nullptr;
  // true for TrueType/OpenType files (.ttf/.otf/.ttc) rendered at any size via
  // the FreeInkFont engine (see TtfEpdFont / SdCardFontSystem): `files` holds
  // one entry per style role, each with its filename in `name` and pointSize 0
  // (size-free).
  bool vector = false;
  bool neural = false;  // One <name>.inkpack supplies all sizes. Its path needs no per-file storage.
  bool loose = false;   // vector file directly under `root`, no family directory

  // Writes the file's SD path, e.g. "/.fonts/Libron/Libron.inkpack".
  // Returns false when `outSize` is too small; `out` is then truncated.
  bool filePath(const SdCardFontFileInfo& file, char* out, size_t outSize) const;

  std::span<const SdCardFontFileInfo> variants() const;
  const SdCardFontFileInfo* findFile(uint8_t size, uint8_t style = 0) const;
  // Installed file closest to `pointSize` (ties → smaller). nullptr when the
  // family ships nothing in `style`.
  const SdCardFontFileInfo* findNearestSize(uint8_t pointSize, uint8_t style = 0) const;
  bool hasSize(uint8_t size) const;
  std::vector<uint8_t> availableSizes() const;
};

class SdCardFontRegistry {
 public:
  static constexpr int MAX_SD_FAMILIES = 128;
  static constexpr size_t FAMILY_NAME_CAPACITY = 128;
  struct SavedFamilies {
    std::string_view reader;
    std::string_view ui;
    bool retain = false;
    bool readerUnavailable = false;
    bool uiUnavailable = false;
  };
  // Two top-level roots are scanned at discovery time. Hidden is preferred
  // when creating new installs; both are read from if present.
  static constexpr const char* FONTS_DIR_HIDDEN = "/.fonts";
  static constexpr const char* FONTS_DIR_VISIBLE = "/fonts";

  // Returns the existing root for `familyName` (the one that contains
  // /<root>/<familyName>/), or nullptr if the family is not installed in
  // either root. Used by writers to keep re-installs in their existing dir.
  static const char* findFamilyRoot(const char* familyName);

  // Returns the root path that should be used when creating a brand-new
  // family on disk (no prior install): the existing root if exactly one of
  // the two roots exists, otherwise the hidden root.
  static const char* defaultWriteRoot();

  // Returns zero if the file does not name a bitmap size the registry can load.
  static uint8_t cpfontPointSize(const char* filename);

  // Scan SD card, populate families_. Invalidates pointers and references
  // obtained from getFamilies()/findFamily(). Returns true if any families found.
#if CROSSPOINT_VECTOR_FONTS
  // Report unavailable saved families; optionally keep found selections at the cap.
  bool discover(SavedFamilies* saved = nullptr);
#else
  bool discover();
#endif

  const std::vector<SdCardFontFamilyInfo>& getFamilies() const { return families_; }
  const SdCardFontFamilyInfo* findFamily(std::string_view name) const;
  // A partial scan must not overwrite a saved family or point size.
  bool scanIncomplete() const { return scanIncomplete_; }
  int getFamilyCount() const { return static_cast<int>(families_.size()); }

#if CROSSPOINT_VECTOR_FONTS
  // Changes on every scan, including empty or incomplete scans.
  uint32_t scanGeneration() const { return scanGeneration_; }

  // FtFont::ReadFn over a HalFile* ctx (absolute-offset reads; count 0 is a
  // seek probe). Shared by face inspection here and streamed TTF sources
  // (SdCardFontSystem).
  static unsigned long halFileRead(void* ctx, unsigned long offset, unsigned char* buffer, unsigned long count);
#endif

 private:
  bool scanIncomplete_ = false;
  std::vector<SdCardFontFamilyInfo> families_;  // sorted alphabetically

  // True when `filename` is exactly "<family>_<size>.cpfont", the name
  // filePath() rebuilds without a stored string.
  static bool isCanonicalCpfontName(const char* filename, const std::string& family, uint8_t size);
#if CROSSPOINT_VECTOR_FONTS
  uint32_t scanGeneration_ = 0;
  // Match a loose vector font filename (.ttf/.otf/.ttc, case-insensitive) and
  // return the length of the base name (extension stripped) in `baseLen`.
  static bool parseVectorFontName(const char* filename, size_t& baseLen);
  // Bits 0-1: filename bold/italic hints. Bits 2-5: explicit suffix role.
  static uint8_t guessVectorStyle(const char* baseName, size_t baseLen);
  // Reject inspection failures, then prefer suffixes over filename hints OR metadata.
  // Rank nearest 400 (unsuffixed italic: regular weight) or regular weight + 300 for bold.
  // Ties prefer heavier, then lexical. No file reuse.
  static bool refineVectorStyles(const char* dirPath, std::vector<SdCardFontFileInfo>& files);
  bool scanDirectory(const char* dirPath, SdCardFontFamilyInfo& family);
  void scanRoot(const char* rootPath, SavedFamilies* saved);
#else
  void scanDirectory(const char* dirPath, SdCardFontFamilyInfo& family);
  void scanRoot(const char* rootPath);
#endif
};
