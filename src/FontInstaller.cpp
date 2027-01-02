#include "FontInstaller.h"

#include <HalStorage.h>
#include <InkFont.h>
#include <Logging.h>
#include <SdCardFont.h>
#include <VectorFontSupport.h>

#include <cctype>
#include <cstring>

#include "CrossPointSettings.h"
#include "activities/RenderLock.h"

FontInstaller::FontInstaller(const SdCardFontRegistry& registry) : registry_(registry) {}

bool FontInstaller::isValidFamilyName(const char* name) {
  if (name == nullptr || name[0] == '\0') return false;

  // Reject path traversal
  if (strstr(name, "..") != nullptr) return false;
  if (strchr(name, '/') != nullptr) return false;
  if (strchr(name, '\\') != nullptr) return false;

  for (const char* p = name; *p != '\0'; ++p) {
    char c = *p;
    if (!std::isalnum(static_cast<unsigned char>(c)) && c != '-' && c != '_') {
      return false;
    }
  }
  return true;
}

// Shared filename validation: rejects path separators / traversal, requires
// the given extension (case-insensitive), and restricts the basename to
// alphanumeric + hyphen + underscore. No additional dots — keeps stray
// "Foo.cpfont.tmp"-style names out. Anything that could escape the family
// directory or refer to a different one is a hard reject.
static bool isValidFontFilenameWithExt(const char* name, const char* ext) {
  if (name == nullptr || name[0] == '\0') return false;

  if (strstr(name, "..") != nullptr) return false;
  if (strchr(name, '/') != nullptr) return false;
  if (strchr(name, '\\') != nullptr) return false;

  const size_t extLen = strlen(ext);
  const size_t nameLen = strlen(name);
  if (nameLen <= extLen) return false;
  if (strcasecmp(name + nameLen - extLen, ext) != 0) return false;

  const size_t baseLen = nameLen - extLen;
  for (size_t i = 0; i < baseLen; ++i) {
    char c = name[i];
    if (!std::isalnum(static_cast<unsigned char>(c)) && c != '-' && c != '_') {
      return false;
    }
  }
  return true;
}

bool FontInstaller::isInkPackFilename(const char* name) { return isValidFontFilenameWithExt(name, ".inkpack"); }

bool FontInstaller::isValidFontFilename(const char* name) {
  return isInkPackFilename(name) ||
         (isValidFontFilenameWithExt(name, ".cpfont") && SdCardFontRegistry::cpfontPointSize(name) != 0);
}

bool FontInstaller::isValidVectorFontFilename(const char* name) {
  return isValidFontFilenameWithExt(name, ".ttf") || isValidFontFilenameWithExt(name, ".otf");
}

bool FontInstaller::ensureFamilyDir(const char* familyName) {
  // Reuse the family's existing root if installed; otherwise pick the
  // default-write root (hidden if no roots exist yet).
  const char* root = SdCardFontRegistry::findFamilyRoot(familyName);
  if (!root) root = SdCardFontRegistry::defaultWriteRoot();

  if (!Storage.exists(root)) {
    if (!Storage.mkdir(root)) {
      LOG_ERR("FONT", "Failed to create fonts dir: %s", root);
      return false;
    }
  }

  char dirPath[160];
  snprintf(dirPath, sizeof(dirPath), "%s/%s", root, familyName);

  if (!Storage.exists(dirPath)) {
    if (!Storage.mkdir(dirPath)) {
      LOG_ERR("FONT", "Failed to create family dir: %s", dirPath);
      return false;
    }
  }
  return true;
}

bool FontInstaller::supportsFile(const char* temporary, const char* destination) {
  const char* slash = strrchr(destination, '/');
  const char* name = slash ? slash + 1 : destination;
  HalFile file;
  if (!Storage.openFileForRead("FONT", temporary, file)) return false;
  bool supported = false;
  if (isInkPackFilename(name)) {
    RenderLock lock;
    supported = InkFont::supports(file);
  }
#if CROSSPOINT_VECTOR_FONTS
  else if (isValidVectorFontFilename(name)) {
    uint8_t magic[8];
    supported = file.read(magic, sizeof(magic)) == sizeof(magic) &&
                (!memcmp(magic, "\0\1\0\0", 4) || !memcmp(magic, "OTTO", 4) || !memcmp(magic, "true", 4));
  }
#endif
  else if (isValidFontFilename(name)) {
    supported = SdCardFont::supports(file);
  }
  file.close();
  return supported;
}

bool FontInstaller::installFile(const char* temporary, const char* destination) {
  return supportsFile(temporary, destination) && Storage.replaceFile(temporary, destination);
}

bool FontInstaller::buildFontPath(const char* family, const char* filename, char* outBuf, size_t outBufSize) {
  // Use the same root selection as ensureFamilyDir: existing install dir wins,
  // otherwise the default-write root.
  const char* root = SdCardFontRegistry::findFamilyRoot(family);
  if (!root) root = SdCardFontRegistry::defaultWriteRoot();
  const int length = snprintf(outBuf, outBufSize, "%s/%s/%s", root, family, filename);
  return length > 0 && static_cast<size_t>(length) < outBufSize;
}

FontInstaller::Error FontInstaller::deleteFamily(const char* familyName) {
  if (!isValidFamilyName(familyName)) {
    return Error::INVALID_FAMILY_NAME;
  }

  // A family may exist in either root (or, edge case, both). Remove from both.
  const char* roots[] = {SdCardFontRegistry::FONTS_DIR_HIDDEN, SdCardFontRegistry::FONTS_DIR_VISIBLE};
  bool removedAny = false;
  bool sawAny = false;
  for (const char* root : roots) {
    char dirPath[160];
    snprintf(dirPath, sizeof(dirPath), "%s/%s", root, familyName);
    if (!Storage.exists(dirPath)) continue;
    sawAny = true;
    if (!Storage.removeDir(dirPath)) {
      LOG_ERR("FONT", "Failed to remove family dir: %s", dirPath);
      return Error::SD_WRITE_ERROR;
    }
    removedAny = true;
  }

  if (!sawAny) {
    LOG_DBG("FONT", "Family not found in any fonts root: %s", familyName);
    return Error::OK;  // Already gone
  }
  (void)removedAny;

  // If this was the active font, clear the setting
  if (strcmp(SETTINGS.sdFontFamilyName, familyName) == 0) {
    SETTINGS.clearSdFontFamily();
    LOG_DBG("FONT", "Cleared active SD font (deleted family: %s)", familyName);
  }

  return Error::OK;
}

const SdCardFontFamilyInfo* FontInstaller::findFamily(const char* familyName) const {
  return registry_.findFamily(familyName);
}
