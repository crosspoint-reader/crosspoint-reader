#include "MarkdownFile.h"

#include <Arduino.h>
#include <FsHelpers.h>
#include <HalStorage.h>
#include <Logging.h>
#include <Memory.h>
#include <Utf8.h>
#include <esp_heap_caps.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>

#include "MarkdownToHtml.h"

namespace {

// md4c keeps the whole source plus per-line and per-block arrays in memory, a
// few times the source size at most. Files over the fixed cap are always shown
// as plain text, which streams in 8 KB pieces; under it, free memory decides.
#ifdef BOARD_HAS_PSRAM
constexpr size_t SIZE_CAP = 4u << 20;
#else
constexpr size_t SIZE_CAP = 48u << 10;
#endif

size_t memoryLimit() {
#ifdef BOARD_HAS_PSRAM
  // Allocations above 4 KB land in PSRAM on these boards (CONFIG_SPIRAM_USE_MALLOC).
  return heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 4;
#else
  return std::min<size_t>(ESP.getMaxAllocHeap() / 3, ESP.getFreeHeap() / 5);
#endif
}

struct Source {
  std::unique_ptr<char[]> data;
  size_t size = 0;
  std::string_view view() const { return {data.get(), size}; }
};

// Written after </html> when a document is worse than more memory would make
// it. Txt::validateCache asks shouldRetry() about it on later opens.
constexpr const char* RETRY_MARKER = "<!-- MD_RETRY_WHEN_FREE: ";

bool writeRetryMarker(Print& out, const size_t neededFree) {
  char buf[64];
  const int n = snprintf(buf, sizeof(buf), "%s%u -->\n", RETRY_MARKER, static_cast<unsigned>(neededFree));
  return out.write(reinterpret_cast<const uint8_t*>(buf), static_cast<size_t>(n)) == static_cast<size_t>(n);
}

// On LowMemory, `retryWhenFree` is the memoryLimit() that would have been enough.
MarkdownFile::StreamResult load(const std::string& path, Source& src, size_t& retryWhenFree) {
  using R = MarkdownFile::StreamResult;
  HalFile file;
  if (!Storage.openFileForRead("MD", path, file)) return R::Failed;
  const size_t size = file.size();
  if (size > SIZE_CAP) {
    LOG_INF("MD", "%s is %u bytes, over the %u-byte formatting cap; showing plain text", path.c_str(),
            static_cast<unsigned>(size), static_cast<unsigned>(SIZE_CAP));
    return R::TooLarge;
  }
  const size_t limit = memoryLimit();
  if (size > limit) {
    LOG_INF("MD", "%s is %u bytes, over the %u bytes free memory allows now; showing plain text", path.c_str(),
            static_cast<unsigned>(size), static_cast<unsigned>(limit));
    retryWhenFree = size;
    return R::LowMemory;
  }
  src.data = makeUniqueNoThrow<char[]>(size > 0 ? size : 1);
  if (!src.data) {
    LOG_ERR("MD", "OOM: %u-byte Markdown source", static_cast<unsigned>(size));
    retryWhenFree = limit + limit / 8 + 1;
    return R::LowMemory;
  }
  size_t got = 0;
  while (got < size) {
    const int n = file.read(src.data.get() + got, size - got);
    if (n <= 0) {
      LOG_ERR("MD", "Short read of %s", path.c_str());
      return R::Failed;
    }
    got += static_cast<size_t>(n);
  }
  src.size = size;
  return R::Formatted;
}

}  // namespace

namespace MarkdownFile {

StreamResult streamHtml(const std::string& path, Print& out, size_t* retryWhenFree) {
  Source src;
  size_t needed = 0;
  const StreamResult loaded = load(path, src, needed);
  if (retryWhenFree) *retryWhenFree = needed;
  // An unreadable file falls back too: the plain-text path reports the read error.
  // A read that failed only this once is retried on the next open.
  if (loaded == StreamResult::Failed) {
    if (retryWhenFree) *retryWhenFree = 1;
    return StreamResult::LowMemory;
  }
  if (loaded != StreamResult::Formatted) return loaded;
  // A retry after a failure here needs an eighth more memory than this attempt
  // had, so retries stay few however free memory drifts.
  const size_t limitNow = memoryLimit();
  const size_t retryAt = limitNow + limitNow / 8 + 1;
  const uint32_t t0 = millis();
  const std::string title = utf8ComposeNfc(FsHelpers::getFileNameWithoutExtension(path));
  const auto result = MarkdownToHtml::render(src.view(), title, FsHelpers::extractFolderPath(path), out);
  if (!result.started) {
    LOG_ERR("MD", "Not enough memory to format %s; showing plain text", path.c_str());
    if (retryWhenFree) *retryWhenFree = retryAt;
    return StreamResult::LowMemory;
  }
  if (!result.parsed) {
    // A truncated document (ending in "[...]") beats a book that cannot be opened.
    LOG_ERR("MD", "Formatting stopped early (out of memory); the end is missing: %s", path.c_str());
    // Without its marker, the cut-short document would be cached as final.
    if (!writeRetryMarker(out, retryAt)) return StreamResult::Failed;
  }
  LOG_DBG("MD", "Formatted %s (%u bytes) in %lu ms", path.c_str(), static_cast<unsigned>(src.size), millis() - t0);
  return result.written ? StreamResult::Formatted : StreamResult::Failed;
}

bool appendRetryMarker(Print& out, const size_t retryWhenFree) { return writeRetryMarker(out, retryWhenFree); }

bool shouldRetry(const std::string& htmlPath) {
  HalFile f;
  if (!Storage.openFileForRead("MD", htmlPath, f)) return false;
  const size_t size = f.size();
  char tail[64] = {};
  const size_t want = std::min(size, sizeof(tail) - 1);
  if (!f.seek(size - want) || f.read(tail, want) != static_cast<int>(want)) return false;
  const char* marker = strstr(tail, RETRY_MARKER);
  if (!marker) return false;
  const unsigned long needed = strtoul(marker + strlen(RETRY_MARKER), nullptr, 10);
  const size_t limit = memoryLimit();
  if (limit < needed) return false;
  LOG_INF("MD", "Free memory has grown to %u bytes (needed %lu); formatting again", static_cast<unsigned>(limit),
          needed);
  return true;
}

void forEachTocHeading(const std::string& path, const TocFn fn, void* ctx) {
  Source src;
  size_t unused = 0;
  if (load(path, src, unused) != StreamResult::Formatted) return;

  struct Levels {
    uint8_t min = 6;
  } levels;
  const bool scanned = MarkdownToHtml::forEachHeading(
      src.view(),
      [](void* c, const MarkdownToHtml::Heading& h) {
        auto* l = static_cast<Levels*>(c);
        l->min = std::min(l->min, h.level);
      },
      &levels);
  if (!scanned) return;

  // TOC levels start at 1 whatever heading level the document starts with.
  struct Emit {
    TocFn fn;
    void* ctx;
    uint8_t minLevel;
  } emit{fn, ctx, levels.min};
  MarkdownToHtml::forEachHeading(
      src.view(),
      [](void* c, const MarkdownToHtml::Heading& h) {
        const auto* e = static_cast<Emit*>(c);
        if (h.text.empty() || h.anchor.empty()) return;
        e->fn(e->ctx, utf8ComposeNfc(std::string(h.text)), std::string(h.anchor),
              static_cast<uint8_t>(h.level - e->minLevel + 1));
      },
      &emit);
}

}  // namespace MarkdownFile
