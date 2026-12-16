#include "SdTranslation.h"

#include <HalStorage.h>
#include <Logging.h>
#include <esp_heap_caps.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include <algorithm>

#include "I18nKeys.h"

namespace sdtranslation {
namespace {

constexpr uint16_t kMissing = 0xFFFF;
constexpr uint16_t kMaxOffset = kMissing - 1;

char* arena = nullptr;
uint16_t* offsets = nullptr;
bool arenaInPsram = false;
Language loadedLang = Language::EN;
bool tableActive = false;

void releaseArena(char* ptr, const bool inPsram) {
  if (ptr == nullptr) return;
  if (inPsram) {
    heap_caps_free(ptr);
  } else {
    free(ptr);
  }
}

void releaseTable() {
  releaseArena(arena, arenaInPsram);
  free(offsets);
  arena = nullptr;
  offsets = nullptr;
  arenaInPsram = false;
  tableActive = false;
  I18N.clearExternalStrings();
}

char* allocateArena(const size_t bytes, bool& inPsram) {
  if (heap_caps_get_total_size(MALLOC_CAP_SPIRAM) > 0) {
    if (char* psram = static_cast<char*>(heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT))) {
      inPsram = true;
      return psram;
    }
  }
  inPsram = false;
  return static_cast<char*>(malloc(bytes));
}

// The pack uses the YAML escape set, so a translator can copy the value
// straight out of a translation file. Writes at most `length` bytes and returns
// how many it wrote; the caller terminates the string.
size_t unescape(const char* src, const size_t length, char* dst) {
  size_t written = 0;
  for (size_t i = 0; i < length; ++i) {
    if (src[i] != '\\') {
      dst[written++] = src[i];
      continue;
    }
    if (i + 1 >= length) {
      dst[written++] = '\\';
      break;
    }
    const char next = src[++i];
    switch (next) {
      case 'n':
        dst[written++] = '\n';
        break;
      case 't':
        dst[written++] = '\t';
        break;
      case '"':
        dst[written++] = '"';
        break;
      case '\\':
        dst[written++] = '\\';
        break;
      default:
        // Unknown escape: keep it verbatim so the text is not silently mangled.
        dst[written++] = '\\';
        dst[written++] = next;
        break;
    }
  }
  return written;
}

std::string packPath(const Language lang) {
  const auto index = static_cast<size_t>(lang);
  std::string path(kDirectory);
  path += '/';
  path += LANGUAGE_CODES[index];
  path += ".txt";
  return path;
}

}  // namespace

bool isAvailable(const Language lang) {
  if (lang >= Language::_COUNT) return false;
  return Storage.exists(packPath(lang).c_str());
}

bool isCompiled(const Language lang) {
  const auto code = static_cast<uint8_t>(lang);
  return std::find(std::begin(SORTED_LANGUAGE_INDICES), std::end(SORTED_LANGUAGE_INDICES), code) !=
         std::end(SORTED_LANGUAGE_INDICES);
}

void unload() { releaseTable(); }

bool ensureLoaded(const Language lang) {
  if (lang >= Language::_COUNT) return false;
  if (tableActive && loadedLang == lang) return true;

  releaseTable();

  const std::string path = packPath(lang);
  std::string raw;
  if (!Storage.readFileToString("I18N", path, kMaxPackBytes, raw)) {
    LOG_ERR("I18N", "Language pack unavailable: %s", path.c_str());
    return false;
  }

  // The values are matched to StrId by position, so a pack built for another
  // key set would label every string wrongly. Refuse it instead.
  size_t lineStart = 0;
  {
    const size_t headerEnd = raw.find('\n');
    const std::string header = raw.substr(0, headerEnd);
    unsigned headerCount = 0;
    unsigned headerHash = 0;
    if (sscanf(header.c_str(), "# i18n-key-set %u %x", &headerCount, &headerHash) != 2 ||
        headerCount != I18N_KEY_COUNT || headerHash != I18N_KEY_SET_HASH) {
      LOG_ERR("I18N", "Language pack %s does not match this build's key set; ignored", path.c_str());
      return false;
    }
    if (headerEnd == std::string::npos) return false;
    lineStart = headerEnd + 1;
  }

  const size_t keys = static_cast<size_t>(StrId::_COUNT);
  uint16_t* newOffsets = static_cast<uint16_t*>(calloc(keys, sizeof(uint16_t)));
  if (newOffsets == nullptr) {
    LOG_ERR("I18N", "No memory for language pack offsets");
    return false;
  }
  std::fill(newOffsets, newOffsets + keys, kMissing);

  bool inPsram = false;
  char* newArena = allocateArena(raw.size() + 1, inPsram);
  if (newArena == nullptr) {
    LOG_ERR("I18N", "No memory for language pack (%u bytes)", static_cast<unsigned>(raw.size()));
    free(newOffsets);
    return false;
  }

  size_t key = 0;
  size_t writePos = 0;
  while (lineStart <= raw.size() && key < keys) {
    size_t lineEnd = raw.find('\n', lineStart);
    if (lineEnd == std::string::npos) lineEnd = raw.size();
    size_t length = lineEnd - lineStart;
    if (length > 0 && raw[lineStart + length - 1] == '\r') --length;

    if (length > 0) {
      char* value = newArena + writePos;
      const size_t valueLength = unescape(raw.data() + lineStart, length, value);
      if (valueLength > 0) {
        if (writePos > kMaxOffset) {
          LOG_ERR("I18N", "Language pack exceeds the 64 KB offset limit: %s", path.c_str());
          releaseArena(newArena, inPsram);
          free(newOffsets);
          return false;
        }
        value[valueLength] = '\0';
        newOffsets[key] = static_cast<uint16_t>(writePos);
        writePos += valueLength + 1;
      }
    }
    ++key;
    lineStart = lineEnd + 1;
  }

  if (key != keys) {
    LOG_ERR("I18N", "Language pack %s has %u of %u entries; ignored", path.c_str(), static_cast<unsigned>(key),
            static_cast<unsigned>(keys));
    releaseArena(newArena, inPsram);
    free(newOffsets);
    return false;
  }

  arena = newArena;
  offsets = newOffsets;
  arenaInPsram = inPsram;
  loadedLang = lang;
  tableActive = true;
  I18N.setExternalStrings(lang, arena, offsets);
  LOG_INF("I18N", "Loaded language pack %s (%u keys, %u bytes%s)", path.c_str(), static_cast<unsigned>(keys),
          static_cast<unsigned>(writePos), inPsram ? ", PSRAM" : "");
  return true;
}

bool refreshForCurrentLanguage() {
  const Language lang = I18N.getLanguage();
  if (isCompiled(lang)) {
    releaseTable();
    return true;
  }
  // A compiled language never needs the card; anything else does.
  return ensureLoaded(lang);
}

}  // namespace sdtranslation
