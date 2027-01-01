#include "FontDownloadActivity.h"

#include <ArduinoJson.h>
#include <FontCacheManager.h>
#include <GfxRenderer.h>
#include <HalMemory.h>
#include <HalStorage.h>
#include <I18n.h>
#include <Logging.h>
#include <Memory.h>
#include <WiFi.h>
#include <esp_rom_crc.h>
#include <strings.h>

#include <algorithm>
#include <cstdint>
#include <cstring>

#include "CrossPointSettings.h"
#include "FontManifestReader.h"
#include "MappedInputManager.h"
#include "SdCardFontSystem.h"
#include "SilentRestart.h"
#include "activities/network/WifiSelectionActivity.h"
#include "activities/util/ConfirmationActivity.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "network/HttpDownloader.h"

namespace fui = freeink::ui;

FontDownloadActivity::FontDownloadActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
    : UiListActivity("FontDownload", renderer, mappedInput), fontInstaller_(sdFontSystem.registry()) {}

void FontDownloadActivity::activateIndex(const int index) {
  switch (state_) {
    case GROUP_LIST:
      app.clearTapFlash();
      enterGroup(index);
      requestUpdate();
      return;
    case FAMILY_LIST:
      nav.selected = index;
      // Activation starts a download or opens the delete prompt; a lingering
      // flash would gray an unrelated row.
      app.clearTapFlash();
      activateSelected();  // ends with requestUpdateAndWait itself
      return;
    case WIFI_SELECTION:
    case LOADING_MANIFEST:
    case DOWNLOADING:
    case COMPLETE:
    case ERROR:
      return;
  }
}

fui::ListNav& FontDownloadActivity::activeNav() { return state_ == GROUP_LIST ? groupNav_ : nav; }

void FontDownloadActivity::onBackButton() {
  if (state_ != FAMILY_LIST || !hasGroupScreen()) {
    finish();
    return;
  }

  closeRouting();
  {
    RenderLock lock(*this);
    state_ = GROUP_LIST;
    rowsDirty_ = true;
  }
  requestUpdate();
}

// --- Lifecycle ---

void FontDownloadActivity::onEnter() {
  UiListActivity::onEnter();
  WiFi.mode(WIFI_STA);
  startActivityForResult(std::make_unique<WifiSelectionActivity>(renderer, mappedInput),
                         [this](const ActivityResult& result) { onWifiSelectionComplete(!result.isCancelled); });
}

void FontDownloadActivity::onExit() {
  Activity::onExit();

  if (WiFi.getMode() != WIFI_MODE_NULL) {
    WiFi.disconnect(false);
    delay(30);
    silentRestart();
  }
}

void FontDownloadActivity::onWifiSelectionComplete(const bool success) {
  if (!success) {
    finish();
    return;
  }

  {
    RenderLock lock(*this);
    state_ = LOADING_MANIFEST;
  }
  requestUpdateAndWait();

  if (!fetchAndParseManifest()) {
    // Drop whatever was parsed before the failure: it would otherwise sit in
    // the heap behind the error screen, and leave the retry path pointing at a
    // half-built family table.
    clearManifest();
    {
      RenderLock lock(*this);
      state_ = ERROR;
    }
    return;
  }

  if (!hasGroupScreen()) buildFilteredIndices(0);

  {
    RenderLock lock(*this);
    rowsDirty_ = true;  // families_ just loaded
    if (hasGroupScreen()) {
      groupNav_.reset();
      state_ = GROUP_LIST;
    } else {
      nav.reset();
      state_ = FAMILY_LIST;
    }
  }
}

// --- Manifest fetching ---

void FontDownloadActivity::clearManifest() {
  // Swap rather than clear: clear() keeps the capacity, and this runs to hand
  // the heap back while the error screen is up. Reverse allocation order.
  std::vector<fui::ListItem>().swap(rowItems_);
  std::vector<std::string>().swap(rowLabels_);
  std::vector<int>().swap(filteredIndices_);
  std::vector<ManifestFamily>().swap(families_);
  std::vector<StrRef>().swap(scriptGroupLabels_);
  files_.reset();
  fileEntryCount_ = 0;
  stringArena_.reset();
  arenaUsed_ = 0;
  arenaCapacity_ = 0;
}

bool FontDownloadActivity::internString(const char* text, StrRef& outRef) {
  if (text == nullptr || *text == '\0') {
    outRef = 0;
    return true;
  }
  const size_t length = std::strlen(text) + 1;
  if (arenaUsed_ + length > arenaCapacity_) {
    LOG_ERR("FONT", "Manifest string arena overflow at %u/%u bytes", arenaUsed_, arenaCapacity_);
    return false;
  }
  outRef = arenaUsed_;
  std::memcpy(stringArena_.get() + arenaUsed_, text, length);
  arenaUsed_ = static_cast<uint32_t>(arenaUsed_ + length);
  return true;
}

bool FontDownloadActivity::fetchAndParseManifest() {
  if (auto* fcm = renderer.getFontCacheManager()) {
    RenderLock lock(*this);
    fcm->releaseSdFontCaches();
  }
  // Rescan installed families before any TLS or JSON buffers exist. The rescan
  // frees and reallocates every registry entry, which fragments the heap if it
  // runs while the manifest DOM and the catalog arena are live.
  clearManifest();
  sdFontSystem.refreshRegistry();

  // Download manifest to a temp file on SD card to avoid holding both
  // TLS buffers and the full JSON string in RAM simultaneously.
  static constexpr const char* MANIFEST_TMP = "/fonts_manifest.tmp";

  if (ESP.getFreeHeap() < HttpDownloader::MIN_TLS_FREE_HEAP ||
      ESP.getMaxAllocHeap() < HttpDownloader::MIN_TLS_MAX_ALLOC) {
    LOG_ERR("FONT", "Low heap for manifest (%u free, %u max block)", ESP.getFreeHeap(), ESP.getMaxAllocHeap());
    errorMessage_ = tr(STR_MEMORY_ERROR);
    return false;
  }

  // No downgradeRedirectsToHttp here, unlike the font transfers below: this
  // response carries the crc32 values that are the only integrity anchor for
  // those plain-HTTP downloads.
  auto result = HttpDownloader::downloadToFile(FONT_MANIFEST_URL, MANIFEST_TMP, nullptr);
  if (result != HttpDownloader::OK) {
    LOG_ERR("FONT", "Failed to fetch manifest from %s", FONT_MANIFEST_URL);
    errorMessage_ = "Failed to fetch font list";
    Storage.remove(MANIFEST_TMP);
    return false;
  }

  // HTTP client is now closed — TLS buffers freed. Parse JSON from file.
  HalFile manifestFile;
  if (!Storage.openFileForRead("FONT", MANIFEST_TMP, manifestFile)) {
    LOG_ERR("FONT", "Failed to open temp manifest");
    Storage.remove(MANIFEST_TMP);
    errorMessage_ = "Failed to read font list";
    return false;
  }

  const bool parsed = parseManifest(manifestFile);
  manifestFile.close();
  Storage.remove(MANIFEST_TMP);
  return parsed;
}

bool FontDownloadActivity::parseManifest(HalFile& manifestFile) {
  FontManifestReader reader(manifestFile);
  JsonDocument doc;
  DeserializationError err;
  {
    JsonDocument filter;
    filter["version"] = true;
    filter["baseUrl"] = true;
    filter["scriptGroups"][0]["tag"] = true;
    filter["scriptGroups"][0]["label"] = true;
    if (filter.overflowed()) {
      LOG_ERR("FONT", "OOM building manifest header filter");
      errorMessage_ = tr(STR_MEMORY_ERROR);
      return false;
    }
    err = deserializeJson(doc, reader, DeserializationOption::Filter(filter));
  }
  if (err) {
    LOG_ERR("FONT", "Manifest parse error: %s", err.c_str());
    errorMessage_ = tr(STR_INVALID_FONT_MANIFEST);
    return false;
  }

  int version = doc["version"] | 0;
  if (version != FONTS_MANIFEST_VERSION) {
    LOG_ERR("FONT", "Unsupported manifest version: %d", version);
    errorMessage_ = "Unsupported manifest version";
    return false;
  }

  baseUrl_ = doc["baseUrl"] | "";
  downloadUrl_.reserve(baseUrl_.size() + 128);

  JsonArray groupsArr = doc["scriptGroups"].as<JsonArray>();
  err = reader.locateFamilies();
  if (err) {
    LOG_ERR("FONT", "Cannot locate manifest families: %s", err.c_str());
    errorMessage_ = err == DeserializationError::NoMemory ? tr(STR_MEMORY_ERROR) : tr(STR_INVALID_FONT_MANIFEST);
    return false;
  }
  JsonDocument filter;
  filter["name"] = true;
  filter["description"] = true;
  filter["scripts"] = true;
  filter["files"][0]["name"] = true;
  filter["files"][0]["size"] = true;
  filter["files"][0]["crc32"] = true;
  if (filter.overflowed()) {
    LOG_ERR("FONT", "OOM building manifest family filter");
    errorMessage_ = tr(STR_MEMORY_ERROR);
    return false;
  }
  size_t familyCount = 0;

  // Size the arena and the file table in one pass so neither reallocates while
  // the catalog is built: a mid-build growth would both fragment the heap and
  // invalidate arena pointers already handed out below.
  const size_t groupCount = std::min(groupsArr.size(), MAX_SCRIPT_GROUPS);
  size_t arenaBytes = 1;  // leading terminator makes offset 0 the empty string
  size_t manifestFileCount = 0;
  for (size_t groupIndex = 0; groupIndex < groupCount; groupIndex++) {
    arenaBytes += std::strlen(groupsArr[groupIndex]["label"] | "") + 1;
  }
  JsonDocument entry;
  const auto readFamily = [&] {
    err = reader.nextFamily(entry, filter);
    if (err) {
      LOG_ERR("FONT", "Manifest family parse error: %s", err.c_str());
      errorMessage_ = err == DeserializationError::NoMemory ? tr(STR_MEMORY_ERROR) : tr(STR_INVALID_FONT_MANIFEST);
    }
    return !err && !entry.isNull();
  };
  while (readFamily()) {
    JsonObject fObj = entry.as<JsonObject>();
    // List actions carry a signed 16-bit row index, including the two bulk actions.
    if (++familyCount > INT16_MAX - 1) {
      LOG_ERR("FONT", "Too many manifest families");
      errorMessage_ = tr(STR_INVALID_FONT_MANIFEST);
      return false;
    }
    arenaBytes += std::strlen(fObj["name"] | "") + 1;
    arenaBytes += std::strlen(fObj["description"] | "") + 1;
    for (JsonObject fileObj : fObj["files"].as<JsonArray>()) {
      arenaBytes += std::strlen(fileObj["name"] | "") + 1;
      manifestFileCount++;
    }
  }
  if (err) return false;
  stringArena_ = makeUniqueNoThrow<char[]>(arenaBytes);
  if (!stringArena_) {
    LOG_ERR("FONT", "OOM: %zu byte string arena", arenaBytes);
    errorMessage_ = tr(STR_MEMORY_ERROR);
    return false;
  }
  stringArena_[0] = '\0';
  arenaUsed_ = 1;
  arenaCapacity_ = static_cast<uint32_t>(arenaBytes);
  files_ = makeUniqueNoThrow<ManifestFile[]>(manifestFileCount);
  if (!files_) {
    LOG_ERR("FONT", "OOM: %zu manifest file entries", manifestFileCount);
    errorMessage_ = tr(STR_MEMORY_ERROR);
    return false;
  }

  // With exceptions disabled, vector::reserve aborts on OOM. Check each block
  // against the heap left by the preceding reservations.
  const auto reserveRows = [this](auto& rows, size_t count) {
    if (count <= rows.capacity()) return true;
    const size_t bytes = count * sizeof(rows[0]);
    if (HalMemory::getDefaultHeap().largestBlockBytes < bytes) {
      LOG_ERR("FONT", "OOM: %zu byte manifest table", bytes);
      errorMessage_ = tr(STR_MEMORY_ERROR);
      return false;
    }
    rows.reserve(count);
    return true;
  };
  if (!reserveRows(scriptGroupLabels_, groupCount)) return false;
  if (groupsArr.size() > MAX_SCRIPT_GROUPS) {
    LOG_ERR("FONT", "Manifest declares more than %zu script groups; extra groups ignored", MAX_SCRIPT_GROUPS);
  }
  for (size_t groupIndex = 0; groupIndex < groupCount; groupIndex++) {
    JsonObject groupObj = groupsArr[groupIndex].as<JsonObject>();
    const char* tag = groupObj["tag"] | "";
    const char* label = groupObj["label"] | "";
    if (*tag == '\0' || *label == '\0') {
      LOG_ERR("FONT", "Malformed script group at index %zu", groupIndex);
      errorMessage_ = tr(STR_INVALID_FONT_MANIFEST);
      return false;
    }
    StrRef labelRef = 0;
    if (!internString(label, labelRef)) {
      errorMessage_ = tr(STR_INVALID_FONT_MANIFEST);
      return false;
    }
    scriptGroupLabels_.push_back(labelRef);
  }

  if (!reserveRows(families_, familyCount) || !reserveRows(filteredIndices_, familyCount)) return false;

  if (!reader.rewindFamilies()) {
    LOG_ERR("FONT", "Cannot rewind manifest families");
    errorMessage_ = tr(STR_INVALID_FONT_MANIFEST);
    return false;
  }
  while (readFamily()) {
    JsonObject fObj = entry.as<JsonObject>();
    if (families_.size() == familyCount) {
      LOG_ERR("FONT", "Manifest family count changed while reading");
      errorMessage_ = tr(STR_INVALID_FONT_MANIFEST);
      return false;
    }
    ManifestFamily family;
    if (!internString(fObj["name"] | "", family.name) || !FontInstaller::isValidFamilyName(str(family.name)) ||
        !internString(fObj["description"] | "", family.description)) {
      errorMessage_ = tr(STR_INVALID_FONT_MANIFEST);
      return false;
    }

    for (JsonVariant script : fObj["scripts"].as<JsonArray>()) {
      const char* familyTag = script.as<const char*>();
      if (!familyTag) continue;
      for (size_t groupIndex = 0; groupIndex < scriptGroupLabels_.size(); groupIndex++) {
        JsonObject groupObj = groupsArr[groupIndex].as<JsonObject>();
        const char* groupTag = groupObj["tag"] | "";
        if (std::strcmp(familyTag, groupTag) == 0) {
          family.scriptMask |= uint32_t{1} << groupIndex;
          break;
        }
      }
    }

    family.fileStart = fileEntryCount_;
    // A bitmap size has one staged file. Reject duplicate destinations before download.
    uint8_t bitmapSizes[32] = {};
    for (JsonObject fileObj : fObj["files"].as<JsonArray>()) {
      ManifestFile file;
      if (!internString(fileObj["name"] | "", file.name) || !FontInstaller::isValidFontFilename(str(file.name))) {
        errorMessage_ = tr(STR_INVALID_FONT_MANIFEST);
        return false;
      }
      if (const uint8_t size = SdCardFontRegistry::cpfontPointSize(str(file.name))) {
        const uint8_t bit = 1u << (size % 8);
        if (bitmapSizes[size / 8] & bit) {
          errorMessage_ = tr(STR_INVALID_FONT_MANIFEST);
          return false;
        }
        bitmapSizes[size / 8] |= bit;
      } else {
        const auto familyLength = std::strlen(str(family.name));
        if (fObj["files"].size() != 1 || std::strncmp(str(file.name), str(family.name), familyLength) ||
            std::strcmp(str(file.name) + familyLength, ".inkpack")) {
          errorMessage_ = tr(STR_INVALID_FONT_MANIFEST);
          return false;
        }
      }
      file.size = fileObj["size"] | 0u;

      if (!fileObj["crc32"].is<uint32_t>()) {
        LOG_ERR("FONT", "Malformed manifest file entry: missing or invalid crc32 for %s", str(file.name));
        errorMessage_ = tr(STR_INVALID_FONT_MANIFEST);
        return false;
      }
      file.crc32 = fileObj["crc32"].as<uint32_t>();

      family.totalSize += file.size;
      if (fileEntryCount_ >= manifestFileCount) {
        LOG_ERR("FONT", "Manifest file count changed while reading");
        errorMessage_ = tr(STR_INVALID_FONT_MANIFEST);
        return false;
      }
      files_[fileEntryCount_++] = file;
    }
    family.fileCount = fileEntryCount_ - family.fileStart;
    if (!family.fileCount) {
      errorMessage_ = tr(STR_INVALID_FONT_MANIFEST);
      return false;
    }

    const auto* localFamily = fontInstaller_.findFamily(str(family.name));
    family.installed = localFamily != nullptr;
    family.loose = localFamily && localFamily->loose && !SdCardFontRegistry::findFamilyRoot(str(family.name));

    // Detect updates by comparing manifest file sizes with files on disk.
    // Not a checksum, but a size mismatch reliably indicates a rebuild in practice.
    // A same-named family in another format is a separate install.
    const bool neural = FontInstaller::isInkPackFilename(str(files_[family.fileStart].name));
    if (localFamily && !localFamily->vector && localFamily->neural == neural) {
      for (uint32_t i = 0; i < family.fileCount; i++) {
        const ManifestFile& file = files_[family.fileStart + i];
        char path[SdCardFontFamilyInfo::PATH_BUFFER_SIZE];
        if (!FontInstaller::buildFontPath(str(family.name), str(file.name), path, sizeof(path))) {
          errorMessage_ = tr(STR_INVALID_FONT_MANIFEST);
          return false;
        }
        HalFile f;
        if (Storage.openFileForRead("FONT", path, f)) {
          size_t actual = f.fileSize();
          f.close();
          if (actual != file.size) {
            family.hasUpdate = true;
            break;
          }
        } else {
          // File missing on disk but family dir exists — treat as update
          family.hasUpdate = true;
          break;
        }
      }
    }

    families_.push_back(family);
  }

  if (err) return false;

  const size_t rowCapacity = std::max(families_.size() + 2, scriptGroupLabels_.size() + 1);
  if (!reserveRows(rowLabels_, rowCapacity) || !reserveRows(rowItems_, rowCapacity)) return false;

  LOG_DBG("FONT", "Manifest loaded: %zu families, %zu script groups", families_.size(), scriptGroupLabels_.size());
  return true;
}

// --- Download ---

void FontDownloadActivity::downloadAll() {
  cancelRequested_ = false;
  for (const int familyIndex : filteredIndices_) {
    if (families_[familyIndex].installed) continue;
    downloadFamily(families_[familyIndex]);
    if (state_ == ERROR || cancelRequested_) return;
  }

  {
    RenderLock lock(*this);
    state_ = COMPLETE;
  }
}

void FontDownloadActivity::updateAll() {
  cancelRequested_ = false;
  for (const int familyIndex : filteredIndices_) {
    if (!families_[familyIndex].hasUpdate) continue;
    downloadFamily(families_[familyIndex]);
    if (state_ == ERROR || cancelRequested_) return;
  }

  {
    RenderLock lock(*this);
    state_ = COMPLETE;
  }
}

bool FontDownloadActivity::showDownloadAllRow() const {
  for (const int familyIndex : filteredIndices_) {
    if (!families_[familyIndex].installed) return true;
  }
  return false;
}

bool FontDownloadActivity::showUpdateAllRow() const {
  for (const int familyIndex : filteredIndices_) {
    if (families_[familyIndex].hasUpdate) return true;
  }
  return false;
}

int FontDownloadActivity::specialRowCount() const {
  return (showDownloadAllRow() ? 1 : 0) + (showUpdateAllRow() ? 1 : 0);
}

bool FontDownloadActivity::isDownloadAllRow(int index) const { return showDownloadAllRow() && index == 0; }

bool FontDownloadActivity::isUpdateAllRow(int index) const {
  return showUpdateAllRow() && index == (showDownloadAllRow() ? 1 : 0);
}

int FontDownloadActivity::listItemCount() const {
  return filteredIndices_.empty() ? 0 : static_cast<int>(filteredIndices_.size()) + specialRowCount();
}

int FontDownloadActivity::listCount() const {
  switch (state_) {
    case GROUP_LIST:
      return groupListItemCount();
    case FAMILY_LIST:
      return listItemCount();
    case WIFI_SELECTION:
    case LOADING_MANIFEST:
    case DOWNLOADING:
    case COMPLETE:
    case ERROR:
      return 0;
  }
  return 0;
}

int FontDownloadActivity::familyIndexFromList(const int listIndex) const {
  const int filteredIndex = listIndex - specialRowCount();
  if (filteredIndex < 0 || filteredIndex >= static_cast<int>(filteredIndices_.size())) return -1;
  return filteredIndices_[filteredIndex];
}

int FontDownloadActivity::groupMemberCount(const int scriptGroupIndex) const {
  if (scriptGroupIndex < 0 || scriptGroupIndex >= static_cast<int>(scriptGroupLabels_.size())) return 0;
  const uint32_t groupBit = uint32_t{1} << scriptGroupIndex;
  int count = 0;
  for (const auto& family : families_) {
    if (family.scriptMask & groupBit) count++;
  }
  return count;
}

void FontDownloadActivity::buildFilteredIndices(const int groupListIndex) {
  filteredIndices_.clear();
  filteredIndices_.reserve(families_.size());
  if (groupListIndex <= 0) {
    for (int familyIndex = 0; familyIndex < static_cast<int>(families_.size()); familyIndex++) {
      filteredIndices_.push_back(familyIndex);
    }
    return;
  }

  const uint32_t groupBit = uint32_t{1} << (groupListIndex - 1);
  for (int familyIndex = 0; familyIndex < static_cast<int>(families_.size()); familyIndex++) {
    if (families_[familyIndex].scriptMask & groupBit) filteredIndices_.push_back(familyIndex);
  }
}

void FontDownloadActivity::enterGroup(const int groupListIndex) {
  closeRouting();
  buildFilteredIndices(groupListIndex);
  {
    RenderLock lock(*this);
    nav.reset();
    state_ = FAMILY_LIST;
    rowsDirty_ = true;
  }
}

size_t FontDownloadActivity::totalDownloadSize() const {
  size_t total = 0;
  for (const int familyIndex : filteredIndices_) {
    if (!families_[familyIndex].installed) total += families_[familyIndex].totalSize;
  }
  return total;
}

size_t FontDownloadActivity::totalUpdateSize() const {
  size_t total = 0;
  for (const int familyIndex : filteredIndices_) {
    if (families_[familyIndex].hasUpdate) total += families_[familyIndex].totalSize;
  }
  return total;
}

// Standard CRC32 matching zlib/Python zlib.crc32().
bool FontDownloadActivity::computeFileCrc32(const char* path, uint32_t& outCrc) {
  HalFile f;
  if (!Storage.openFileForRead("FONT", path, f)) {
    return false;
  }
  constexpr size_t BUF_SIZE = 128;
  uint8_t buf[BUF_SIZE];
  uint32_t crc = 0;
  while (f.available()) {
    const int n = f.read(buf, BUF_SIZE);
    if (n <= 0) break;
    crc = esp_rom_crc32_le(crc, buf, static_cast<uint32_t>(n));
  }
  outCrc = crc;
  return true;
}

void FontDownloadActivity::suspendFontsForMutation(const char* familyName) {
  if (fontsSuspended_ || (strcasecmp(familyName, SETTINGS.uiFontFamilyName) != 0 &&
                          strcasecmp(familyName, SETTINGS.sdFontFamilyName) != 0))
    return;
  RenderLock lock(*this);
  sdFontSystem.releaseForStorage(renderer);
  fontsSuspended_ = true;
}

void FontDownloadActivity::downloadFamily(ManifestFamily& family) {
  {
    RenderLock lock(*this);
    state_ = DOWNLOADING;
    downloadingFamilyIndex_ = static_cast<int>(&family - families_.data());
    fileProgress_ = 0;
    fileTotal_ = 0;
    cancelRequested_ = false;
    goHomeRequested_ = false;
  }
  requestUpdateAndWait();

  // Rebuildable SD-font caches (glyph/kern arenas, CJK fallback tables) can
  // hold tens of KB the TLS session needs; release them up front rather than
  // starving the transfer. They repopulate on demand after the download.
  if (auto* fcm = renderer.getFontCacheManager()) {
    RenderLock lock(*this);
    fcm->releaseSdFontCaches();
    LOG_DBG("FONT", "Free heap after SD font cache release: %d bytes", ESP.getFreeHeap());
  }
  suspendFontsForMutation(str(family.name));

  // Check before touching the family directory so a failed update leaves the
  // installed family unchanged.
  if (ESP.getFreeHeap() < HttpDownloader::MIN_TLS_FREE_HEAP ||
      ESP.getMaxAllocHeap() < HttpDownloader::MIN_TLS_MAX_ALLOC) {
    LOG_ERR("FONT", "Low heap for download (%u free, %u max block)", ESP.getFreeHeap(), ESP.getMaxAllocHeap());
    RenderLock lock(*this);
    state_ = ERROR;
    errorMessage_ = tr(STR_MEMORY_ERROR);
    return;
  }

  if (!fontInstaller_.ensureFamilyDir(str(family.name))) {
    RenderLock lock(*this);
    state_ = ERROR;
    errorMessage_ = "Failed to create font directory";
    return;
  }

  // Keep the installed family intact through cancellation and download errors.
  const uint32_t staged = stageFamilyFiles(family);
  bool installing = staged == family.fileCount;
  uint32_t installed = 0;
  for (uint32_t i = 0; i < staged; ++i) {
    const char* name = str(files_[family.fileStart + i].name);
    char dest[SdCardFontFamilyInfo::PATH_BUFFER_SIZE];
    if (!FontInstaller::buildFontPath(str(family.name), name, dest, sizeof(dest))) {
      LOG_ERR("FONT", "Lost destination for %s", name);
      installing = false;
      continue;
    }
    char temporary[sizeof(dest) + sizeof(".part")];
    snprintf(temporary, sizeof(temporary), "%s.part", dest);
    if (installing && Storage.replaceFile(temporary, dest)) {
      ++installed;
      continue;
    }
    if (installing) {
      LOG_ERR("FONT", "Cannot replace %s", dest);
      installing = false;
    }
    Storage.remove(temporary);
  }

  if (installed) {
    sdFontSystem.refreshRegistry();
    RenderLock lock(*this);
    family.installed = true;
    family.hasUpdate = installed != family.fileCount;
    rowsDirty_ = true;
  }
  if (goHomeRequested_) {
    onGoHome();
    return;
  }
  if (staged < family.fileCount) return;  // Staging set the error or cancellation state.

  RenderLock lock(*this);
  if (installing) {
    state_ = COMPLETE;
  } else {
    state_ = ERROR;
    errorMessage_ = str(family.name);
  }
}

uint32_t FontDownloadActivity::stageFamilyFiles(const ManifestFamily& family) {
  for (uint32_t i = 0; i < family.fileCount; i++) {
    const ManifestFile& file = files_[family.fileStart + i];

    {
      RenderLock lock(*this);
      fileProgress_ = 0;
      fileTotal_ = file.size;
    }
    requestUpdateAndWait();

    char destPath[SdCardFontFamilyInfo::PATH_BUFFER_SIZE];
    if (!FontInstaller::buildFontPath(str(family.name), str(file.name), destPath, sizeof(destPath))) {
      RenderLock lock(*this);
      state_ = ERROR;
      errorMessage_ = tr(STR_INVALID_FONT_MANIFEST);
      return i;
    }
    char temporary[sizeof(destPath) + sizeof(".part")];
    snprintf(temporary, sizeof(temporary), "%s.part", destPath);

    downloadUrl_.assign(baseUrl_).append(str(file.name));

    auto result = HttpDownloader::downloadToFile(
        downloadUrl_, temporary,
        [this](size_t downloaded, size_t total) {
          fileProgress_ = downloaded;
          fileTotal_ = total;
          mappedInput.update(true);
          if (mappedInput.isPressed(MappedInputManager::Button::Back) ||
              mappedInput.wasPressed(MappedInputManager::Button::Back)) {
            cancelRequested_ = true;
          }
          // Home cancels immediately; other configured actions are deferred to
          // the next main-loop pass by the transfer input pump.
          if (mappedInput.wasHomeGesture()) {
            cancelRequested_ = true;
            goHomeRequested_ = true;
          }
          // Progress arrives on every chunk, and each fast repaint drives the
          // screen's black pixels again; repaint at most every 5 s.
          if (millis() - lastProgressRepaintMs_ >= 5000) {
            lastProgressRepaintMs_ = millis();
            requestUpdate(true);
          }
        },
        // Bulk font transfers follow GitHub's release-asset redirect over plain
        // HTTP: the CRC check below (manifest fetched over TLS) covers
        // integrity, and skipping the second TLS session keeps the C3 heap out
        // of MEMORY_E territory.
        &cancelRequested_, "", "", /*headers=*/{}, /*downgradeRedirectsToHttp=*/true);

    if (result == HttpDownloader::ABORTED || cancelRequested_) {
      Storage.remove(temporary);
      if (goHomeRequested_) return i;
      {
        RenderLock lock(*this);
        state_ = FAMILY_LIST;
        rowsDirty_ = true;
      }
      return i;
    }

    if (result != HttpDownloader::OK) {
      LOG_ERR("FONT", "Download failed: %s (%d)", str(file.name), result);
      Storage.remove(temporary);
      RenderLock lock(*this);
      state_ = ERROR;
      errorMessage_ = std::string("Download failed: ") + str(file.name);
      return i;
    }

    uint32_t actualCrc = 0;
    if (!computeFileCrc32(temporary, actualCrc)) {
      LOG_ERR("FONT", "Failed to open file for CRC check: %s", destPath);
      Storage.remove(temporary);
      RenderLock lock(*this);
      state_ = ERROR;
      errorMessage_ = std::string("Failed to compute checksum: ") + str(file.name);
      return i;
    }
    if (actualCrc != file.crc32) {
      LOG_ERR("FONT", "CRC32 mismatch for %s: got %08x expected %08x", str(file.name), actualCrc, file.crc32);
      Storage.remove(temporary);
      RenderLock lock(*this);
      state_ = ERROR;
      errorMessage_ = std::string("Checksum mismatch: ") + str(file.name);
      return i;
    }
    LOG_DBG("FONT", "Downloaded %s (size=%u crc32=%08x)", str(file.name), file.size, actualCrc);

    if (!FontInstaller::supportsFile(temporary, destPath)) {
      LOG_ERR("FONT", "Cannot install font: %s", destPath);
      Storage.remove(temporary);
      RenderLock lock(*this);
      state_ = ERROR;
      errorMessage_ = str(file.name);
      return i;
    }
    ++currentFileIndex_;
  }

  return family.fileCount;
}

void FontDownloadActivity::promptDeleteSelectedFamily() {
  const int pendingDeleteFamilyIndex = familyIndexFromList(nav.selected);
  if (pendingDeleteFamilyIndex < 0 || pendingDeleteFamilyIndex >= static_cast<int>(families_.size())) {
    return;
  }

  std::string heading = tr(STR_DELETE);
  const auto& family = families_[pendingDeleteFamilyIndex];
  std::string body = str(family.name);
  startActivityForResult(std::make_unique<ConfirmationActivity>(renderer, mappedInput, heading, body),
                         [this](const ActivityResult& result) { onDeleteConfirmationResult(result); });
}

void FontDownloadActivity::onDeleteConfirmationResult(const ActivityResult& result) {
  if (result.isCancelled) {
    requestUpdate();
    return;
  }

  const int familyIndex = familyIndexFromList(nav.selected);
  if (familyIndex < 0) {
    requestUpdate();
    return;
  }
  auto& family = families_[familyIndex];

  suspendFontsForMutation(str(family.name));
  if (fontInstaller_.deleteFamily(str(family.name)) != FontInstaller::Error::OK) {
    RenderLock lock(*this);
    state_ = ERROR;
    errorMessage_ = "Failed to delete font";
    downloadingFamilyIndex_ = -1;  // Retry reloads the list instead of downloading
  } else {
    sdFontSystem.refreshRegistry();
    // A loose TTF/OTF file with the same name can remain after the folder is gone.
    const auto* remaining = fontInstaller_.findFamily(str(family.name));
    family.installed = remaining != nullptr;
    family.loose = remaining && remaining->loose;
    family.hasUpdate = false;
    // Unlike the other family_ mutations, this one stays in FAMILY_LIST (no
    // state_ transition to hang the rebuild off), so it must set the flag
    // directly.
    rowsDirty_ = true;
  }

  requestUpdate();
}

bool FontDownloadActivity::isSelectedFamilyDeletable() const {
  if (isDownloadAllRow(nav.selected) || isUpdateAllRow(nav.selected)) return false;
  if (nav.selected < specialRowCount() || nav.selected >= listItemCount()) return false;
  const auto& family = families_[familyIndexFromList(nav.selected)];
  return family.installed && !family.hasUpdate && !family.loose;
}

void FontDownloadActivity::activateSelected() {
  if (filteredIndices_.empty()) return;
  if (isDownloadAllRow(nav.selected)) {
    currentFileIndex_ = 0;
    currentFileTotal_ = 0;
    for (const int familyIndex : filteredIndices_) {
      if (!families_[familyIndex].installed) currentFileTotal_ += families_[familyIndex].fileCount;
    }
    downloadAll();
  } else if (isUpdateAllRow(nav.selected)) {
    currentFileIndex_ = 0;
    currentFileTotal_ = 0;
    for (const int familyIndex : filteredIndices_) {
      if (families_[familyIndex].hasUpdate) currentFileTotal_ += families_[familyIndex].fileCount;
    }
    updateAll();
  } else {
    // The special rows disappear when a download starts, so a stale selection
    // can map past the family table.
    const int familyIndex = familyIndexFromList(nav.selected);
    if (familyIndex < 0 || familyIndex >= static_cast<int>(families_.size())) return;
    auto& family = families_[familyIndex];
    if (!family.installed || family.hasUpdate) {
      currentFileIndex_ = 0;
      currentFileTotal_ = family.fileCount;
      downloadFamily(family);
    } else if (!family.loose) {
      promptDeleteSelectedFamily();
      return;
    }
  }
  requestUpdateAndWait();
}

void FontDownloadActivity::buildScreen(UiScreen& screen) {
  screen.setContentMarginFromScreen(fullWidthContentMargin());

  if (state_ == FAMILY_LIST && filteredIndices_.empty()) {
    screen.centeredText(tr(STR_NO_FONTS_AVAILABLE), screen.theme().bodyText);
    return;
  }

  if (rowsDirty_) {
    rebuildRowItems();
    rowsDirty_ = false;
  }

  fui::ListProps props = makeListProps();
  props.items = rowItems_.data();
  props.count = static_cast<uint16_t>(rowItems_.size());
  props.action = ACTION_ROW;
  props.valueInset = 8;  // air between the status and the row edge
  syncListViewport(screen, props);
  screen.list(props);
}

void FontDownloadActivity::rebuildRowItems() {
  switch (state_) {
    case GROUP_LIST:
      rebuildGroupRowItems();
      return;
    case FAMILY_LIST:
      rebuildFamilyRowItems();
      return;
    case WIFI_SELECTION:
    case LOADING_MANIFEST:
    case DOWNLOADING:
    case COMPLETE:
    case ERROR:
      rowLabels_.clear();
      rowItems_.clear();
      return;
  }
}

void FontDownloadActivity::rebuildGroupRowItems() {
  const int listSize = groupListItemCount();
  rowLabels_.assign(listSize, std::string());
  rowItems_.clear();
  rowItems_.reserve(listSize);
  for (int rowIndex = 0; rowIndex < listSize; rowIndex++) {
    fui::ListItem item;
    item.label = rowIndex == 0 ? tr(STR_ALL_FONTS) : str(scriptGroupLabels_[rowIndex - 1]);
    const int memberCount = rowIndex == 0 ? static_cast<int>(families_.size()) : groupMemberCount(rowIndex - 1);
    rowLabels_[rowIndex] = std::to_string(memberCount);
    item.value = rowLabels_[rowIndex].c_str();
    item.actionValue = static_cast<int16_t>(rowIndex);
    rowItems_.push_back(item);
  }
}

void FontDownloadActivity::rebuildFamilyRowItems() {
  const int listSize = listItemCount();
  rowLabels_.assign(listSize, std::string());
  rowItems_.clear();
  rowItems_.reserve(listSize);
  for (int i = 0; i < listSize; i++) {
    fui::ListItem item;
    if (isDownloadAllRow(i)) {
      rowLabels_[i] = std::string(tr(STR_DOWNLOAD_ALL)) + " (" + formatSize(totalDownloadSize()) + ")";
      item.label = rowLabels_[i].c_str();
    } else if (isUpdateAllRow(i)) {
      rowLabels_[i] = std::string(tr(STR_UPDATE_ALL)) + " (" + formatSize(totalUpdateSize()) + ")";
      item.label = rowLabels_[i].c_str();
    } else {
      const auto& family = families_[familyIndexFromList(i)];
      item.label = str(family.name);
      if (family.description != 0) item.subtitle = str(family.description);
      if (family.hasUpdate) {
        item.value = tr(STR_UPDATE_AVAILABLE);
      } else if (family.installed) {
        item.value = tr(STR_INSTALLED);
      }
    }
    item.actionValue = static_cast<int16_t>(i);
    rowItems_.push_back(item);
  }
}

// --- Input handling ---

bool FontDownloadActivity::handleCustomInput() {
  if (state_ == GROUP_LIST || state_ == FAMILY_LIST) {
    // The base list protocol (Back/Confirm, touch routing, swipe scroll,
    // button navigation) handles both list states.
    return false;
  }

  if (state_ == COMPLETE) {
    int x = 0;
    int y = 0;
    if (mappedInput.wasReleased(MappedInputManager::Button::Back) ||
        mappedInput.wasReleased(MappedInputManager::Button::Confirm) || mappedInput.wasScreenTapped(x, y)) {
      {
        RenderLock lock(*this);
        state_ = FAMILY_LIST;
        rowsDirty_ = true;  // the completed download changed installed/hasUpdate
      }
      requestUpdate();
    }
  } else if (state_ == ERROR) {
    if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
      {
        RenderLock lock(*this);
        state_ = FAMILY_LIST;
        rowsDirty_ = true;  // the failed download reset installed/hasUpdate
      }
      requestUpdate();
    } else {
      int x = 0;
      int y = 0;
      if (mappedInput.wasReleased(MappedInputManager::Button::Confirm) || mappedInput.wasScreenTapped(x, y)) {
        if (downloadingFamilyIndex_ >= 0 && downloadingFamilyIndex_ < static_cast<int>(families_.size())) {
          currentFileIndex_ = 0;
          currentFileTotal_ = families_[downloadingFamilyIndex_].fileCount;
          downloadFamily(families_[downloadingFamilyIndex_]);
          requestUpdateAndWait();
          return true;
        }
        onWifiSelectionComplete(true);
        requestUpdate();
      }
    }
  }

  return true;
}

// --- Rendering ---

std::string FontDownloadActivity::formatSize(size_t bytes) {
  char buf[32];
  if (bytes >= 1024 * 1024) {
    snprintf(buf, sizeof(buf), "%.1f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
  } else if (bytes >= 1024) {
    snprintf(buf, sizeof(buf), "%.0f KB", static_cast<double>(bytes) / 1024.0);
  } else {
    snprintf(buf, sizeof(buf), "%zu B", bytes);
  }
  return buf;
}

void FontDownloadActivity::drawChrome() {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const auto pageWidth = renderer.getScreenWidth();

  const char* headerSubtitle = nullptr;
  if (state_ == FAMILY_LIST && hasGroupScreen()) {
    const int scriptGroupIndex = groupNav_.selected - 1;
    headerSubtitle = scriptGroupIndex >= 0 && scriptGroupIndex < static_cast<int>(scriptGroupLabels_.size())
                         ? str(scriptGroupLabels_[scriptGroupIndex])
                         : tr(STR_ALL_FONTS);
  }
  GUI.drawHeader(renderer, Rect{0, metrics.topPadding, pageWidth, metrics.headerHeight}, tr(STR_FONT_BROWSER),
                 headerSubtitle);
}

void FontDownloadActivity::drawFooter() {
  if (state_ == GROUP_LIST) {
    const auto labels = mappedInput.mapLabels(tr(STR_BACK), tr(STR_OPEN), tr(STR_DIR_UP), tr(STR_DIR_DOWN));
    GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  } else if (state_ == FAMILY_LIST) {
    const bool hasVisibleFamilies = !filteredIndices_.empty();
    const int familyIndex = familyIndexFromList(nav.selected);
    const bool looseRow = familyIndex >= 0 && families_[familyIndex].loose;
    const char* confirmLabel = !hasVisibleFamilies || looseRow ? ""
                               : isSelectedFamilyDeletable()   ? tr(STR_DELETE)
                               : isUpdateAllRow(nav.selected)  ? tr(STR_UPDATE)
                                                               : tr(STR_DOWNLOAD);
    const auto labels = mappedInput.mapLabels(tr(STR_BACK), confirmLabel, hasVisibleFamilies ? tr(STR_DIR_UP) : "",
                                              hasVisibleFamilies ? tr(STR_DIR_DOWN) : "");
    GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  }
}

void FontDownloadActivity::render(RenderLock&& lock) {
  if (state_ == GROUP_LIST || state_ == FAMILY_LIST) {
    UiListActivity::render(std::move(lock));
    return;
  }

  const auto& metrics = UITheme::getInstance().getMetrics();
  const auto pageWidth = renderer.getScreenWidth();
  const auto pageHeight = renderer.getScreenHeight();
  const auto lineHeight = renderer.getLineHeight(UI_10_FONT_ID);
  const auto centerY = (pageHeight - lineHeight) / 2;
  // Each file starts with a synchronous zero-progress frame containing its name and controls.
  const bool progressOnly = state_ == DOWNLOADING && fileProgress_ > 0;
  const int barY = centerY + metrics.verticalSpacing;
  const int barHeight = metrics.progressBarHeight + BaseTheme::PROGRESS_LABEL_GAP + lineHeight;
  if (progressOnly) {
    renderer.fillRect(0, barY, pageWidth, barHeight, false);
  } else {
    renderer.clearScreen();
    drawChrome();
  }

  if (state_ == LOADING_MANIFEST) {
    renderer.drawCenteredText(UI_10_FONT_ID, centerY, tr(STR_LOADING_FONT_LIST));
  } else if (state_ == DOWNLOADING) {
    if (!progressOnly) {
      const auto& family = families_[downloadingFamilyIndex_];

      std::string statusText = std::string(tr(STR_DOWNLOADING)) + " " + str(family.name) + " (" +
                               std::to_string(std::min(currentFileIndex_ + 1, currentFileTotal_)) + "/" +
                               std::to_string(currentFileTotal_) + ")";
      renderer.drawCenteredText(UI_10_FONT_ID, centerY - lineHeight, statusText.c_str());
    }

    float progress = 0;
    if (fileTotal_ > 0) {
      progress = static_cast<float>(fileProgress_) / static_cast<float>(fileTotal_);
    }

    GUI.drawProgressBar(
        renderer,
        Rect{metrics.contentSidePadding, barY, pageWidth - metrics.contentSidePadding * 2, metrics.progressBarHeight},
        static_cast<int>(progress * 100), 100);
    if (progressOnly) {
      renderer.displayWindow(0, barY, pageWidth, barHeight);
      return;
    }

    const auto labels = mappedInput.mapLabels(tr(STR_CANCEL), "", "", "");
    GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  } else if (state_ == COMPLETE) {
    renderer.drawCenteredText(UI_10_FONT_ID, centerY, tr(STR_FONT_INSTALLED), true, EpdFontFamily::BOLD);
    const auto labels = mappedInput.mapLabels(tr(STR_BACK), "", "", "");
    GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  } else if (state_ == ERROR) {
    renderer.drawCenteredText(UI_10_FONT_ID, centerY - lineHeight, tr(STR_FONT_INSTALL_FAILED), true,
                              EpdFontFamily::BOLD);
    if (!errorMessage_.empty()) {
      renderer.drawCenteredText(UI_10_FONT_ID, centerY + metrics.verticalSpacing, errorMessage_.c_str());
    }
    const auto labels = mappedInput.mapLabels(tr(STR_BACK), tr(STR_RETRY), "", "");
    GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  }

  renderer.displayBuffer();
}
