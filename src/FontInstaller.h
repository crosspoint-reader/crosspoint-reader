#pragma once

#include <SdCardFontRegistry.h>

#include <cstddef>
#include <cstdint>

/// Shared utility for font installation (device download + browser upload).
/// Handles directory creation, file validation, deletion, and registry refresh.
class FontInstaller {
 public:
  enum class Error {
    OK,
    INVALID_FAMILY_NAME,
    INVALID_FILE,
    SD_WRITE_ERROR,
    MAX_FAMILIES_REACHED,
  };

  explicit FontInstaller(const SdCardFontRegistry& registry);

  /// Validate a family name: alphanumeric + hyphen + underscore only, no path traversal.
  static bool isValidFamilyName(const char* name);

  /// Validate the filename of a converted font: ends with ".inkfont" or ".cpfont", no path separators or
  /// traversal sequences, basename uses only alphanumeric + hyphen + underscore
  /// + dot (only as the extension separator). Rejects "../foo.cpfont" and
  /// "evil/foo.cpfont".
  static bool isValidFontFilename(const char* name);

  /// Validate a vector font filename (.ttf/.otf, case-insensitive extension)
  /// with the same path-traversal and basename rules as isValidFontFilename.
  static bool isValidVectorFontFilename(const char* name);

  /// Ensure /<root>/<family>/ exists, where <root> is /.fonts (preferred) or /fonts.
  /// Re-uses the existing root if the family is already installed; otherwise
  /// creates it under SdCardFontRegistry::defaultWriteRoot().
  bool ensureFamilyDir(const char* familyName);

  /// Whether the file is an outline font, which is named after its family: "Libron/Libron.inkfont".
  static bool isInkFontFilename(const char* name);

  /// Whether `header` starts like the kind of font that `name` says it is.
  static bool hasFontMagic(const char* name, const uint8_t* header, size_t length);

  /// Validate a converted font on disk (check magic bytes).
  bool validateFontFile(const char* path);

  /// Build the full SD path for a font file.
  /// Writes "/<root>/<family>/<filename>" to outBuf, choosing <root> the same
  /// way ensureFamilyDir does (existing install dir, else default-write root).
  static void buildFontPath(const char* family, const char* filename, char* outBuf, size_t outBufSize);

  /// Delete a family directory and all font files in it.
  /// If the deleted family is the active reader font, clears the setting.
  Error deleteFamily(const char* familyName);

  /// The installed family with this name, or nullptr. A registry rescan invalidates the pointer.
  const SdCardFontFamilyInfo* findFamily(const char* familyName) const;

 private:
  const SdCardFontRegistry& registry_;

  static constexpr size_t FONT_MAGIC_LEN = 8;
};
