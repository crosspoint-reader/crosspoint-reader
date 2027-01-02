#include "SdCardFontManager.h"

#include <EpdFontFamily.h>
#include <Fnv1a.h>
#include <GfxRenderer.h>
#include <InkFont.h>
#include <Logging.h>
#include <Memory.h>
#include <SdCardFont.h>
#include <SdCardFontRegistry.h>

#include <cstring>

SdCardFontManager::SdCardFontManager() = default;
SdCardFontManager::~SdCardFontManager() = default;

// FNV-1a continuation: seeds with contentHash, then hashes family name + point size.
// Produces a deterministic ID that is stable across load/unload cycles and reboots,
// and changes when font content changes (different header/TOC = different contentHash).
int SdCardFontManager::computeFontId(uint32_t contentHash, const char* familyName, uint8_t pointSize) {
  uint32_t hash = fnv1a::hash(familyName, strlen(familyName), contentHash);
  hash = fnv1a::hash(&pointSize, 1, hash);
  int id = static_cast<int>(hash);
  return id != 0 ? id : 1;  // 0 is reserved as "not found" sentinel
}

int SdCardFontManager::loadFile(const SdCardFontFamilyInfo& family, const SdCardFontFileInfo& file,
                                GfxRenderer& renderer, const int fontIdOverride, const EpdFontFamily* menuFallback) {
  char path[SdCardFontFamilyInfo::PATH_BUFFER_SIZE];
  if (!family.filePath(file, path, sizeof(path))) {
    LOG_ERR("SDMGR", "Font path too long in family %s", family.name.c_str());
    return 0;
  }

  if (family.neural) {
    auto ink = makeUniqueNoThrow<InkFont>();
    if (!ink) {
      LOG_ERR("SDMGR", "Cannot allocate %u bytes for neural styles", static_cast<unsigned>(sizeof(InkFont)));
      return 0;
    }
    const auto use = menuFallback ? builtinFonts::Use::Menu : builtinFonts::Use::Book;
    if (!ink->load(path, file.pointSize, use)) return 0;
    const int id =
        fontIdOverride != 0 ? fontIdOverride : computeFontId(ink->contentHash(), family.name.c_str(), file.pointSize);
    if (renderer.getFontMap().count(id) != 0) {
      LOG_ERR("SDMGR", "Font ID %d collides with existing font, skipping %s", id, path);
      return 0;
    }
    EpdFontFamily fonts(file.pointSize, ink->font(0), ink->font(1), ink->font(2), ink->font(3));
    fonts.setGlyphFallback(menuFallback);
    renderer.insertFont(id, fonts);
    loaded_.push_back({nullptr, std::move(ink), id, file.pointSize});
    LOG_DBG("SDMGR", "Loaded %s size=%u id=%d", path, file.pointSize, id);
    return id;
  }

  auto font = makeUniqueNoThrow<SdCardFont>();
  if (!font) {
    LOG_ERR("SDMGR", "Cannot allocate %zu bytes for %s", sizeof(SdCardFont), path);
    return 0;
  }

  if (!font->load(path)) {
    LOG_ERR("SDMGR", "Failed to load %s", path);
    return 0;
  }

  const char* familyName = family.name.c_str();
  int fontId = fontIdOverride != 0 ? fontIdOverride : computeFontId(font->contentHash(), familyName, file.pointSize);
  // Guard against collision with built-in font IDs (astronomically unlikely
  // with FNV-1a hashes, but provides a safety net)
  if (renderer.getFontMap().count(fontId) != 0) {
    LOG_ERR("SDMGR", "Font ID %d collides with existing font, skipping %s", fontId, path);
    return 0;
  }
  renderer.registerSdCardFont(fontId, font.get());

  LOG_DBG("SDMGR", "Loaded %s size=%u id=%d styles=%u", path, file.pointSize, fontId, font->styleCount());

  const auto face = [&](uint8_t style) { return font->getEpdFont(font->resolveStyle(style)); };
  EpdFontFamily fontFamily(file.pointSize, face(0), face(1), face(2), face(3));
  fontFamily.setGlyphFallback(menuFallback);
  renderer.insertFont(fontId, fontFamily);
  loaded_.push_back({std::move(font), nullptr, fontId, file.pointSize});
  return fontId;
}

bool SdCardFontManager::loadFamily(const SdCardFontFamilyInfo& family, GfxRenderer& renderer, uint8_t pointSize) {
  // Unload any previously loaded family first
  if (!loadedFamilyName_.empty()) {
    unloadAll(renderer);
  }

  const SdCardFontFileInfo* selected = family.findNearestSize(pointSize);
  if (!selected) {
    LOG_ERR("SDMGR", "Family %s has no files to load", family.name.c_str());
    return false;
  }

  if (loadFile(family, *selected, renderer) == 0) {
    return false;
  }

  loadedFamilyName_ = family.name;
  loadedPointSize_ = selected->pointSize;
  return true;
}

int SdCardFontManager::loadFamilyExtraSize(const SdCardFontFamilyInfo& family, GfxRenderer& renderer, uint8_t pointSize,
                                           const int fontId) {
  const SdCardFontFileInfo* file = family.findFile(pointSize);
  if (!file) return 0;  // family has no .cpfont at this exact size

  // Reuse an already-loaded font of the same size (e.g. when a reader size
  // happens to match a UI size) instead of double-loading the file.
  if (const int loadedId = getFontId(family.name, pointSize); loadedId != 0) return loadedId;

  return loadFile(family, *file, renderer, fontId);
}

bool SdCardFontManager::loadFamilyVariant(const SdCardFontFamilyInfo& family, GfxRenderer& renderer,
                                          const uint8_t pointSize, const int fontId,
                                          const EpdFontFamily* menuFallback) {
  const SdCardFontFileInfo* file = family.findFile(pointSize);
  return file && loadFile(family, *file, renderer, fontId, menuFallback) != 0;
}

void SdCardFontManager::unloadFont(GfxRenderer& renderer, const int fontId) {
  for (auto it = loaded_.begin(); it != loaded_.end(); ++it) {
    if (it->fontId != fontId) continue;
    renderer.removeFont(fontId);
    loaded_.erase(it);
    return;
  }
}

void SdCardFontManager::unloadAll(GfxRenderer& renderer) {
  for (auto& lf : loaded_) {
    renderer.removeFont(lf.fontId);
  }
  loaded_.clear();
  loadedFamilyName_.clear();
  loadedPointSize_ = 0;
}

int SdCardFontManager::getFontId(const std::string& familyName, const uint8_t pointSize) const {
  if (familyName != loadedFamilyName_ || loaded_.empty()) return 0;
  if (pointSize == 0) return loaded_.front().fontId;
  for (const auto& lf : loaded_) {
    if (lf.size == pointSize) return lf.fontId;
  }
  return 0;
}
