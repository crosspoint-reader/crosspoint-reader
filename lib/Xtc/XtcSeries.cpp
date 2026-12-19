#include "XtcSeries.h"

#include <FsHelpers.h>
#include <Logging.h>

#include <algorithm>
#include <cstring>
#include <functional>

#include "../Memory/Memory.h"

namespace series = xtc::series;

namespace {

// Copies at most cap-1 bytes without splitting a UTF-8 sequence.
void copyTruncated(char* out, const size_t cap, std::string_view in) {
  size_t n = in.size() < cap - 1 ? in.size() : cap - 1;
  if (n < in.size()) {
    while (n > 0 && (static_cast<unsigned char>(in[n]) & 0xC0) == 0x80) --n;
  }
  memcpy(out, in.data(), n);
  out[n] = '\0';
}

// Checked allocation for buildIndex(): nullptr on OOM behind the plain
// function pointer the pure code takes. indexRelease is its matching free:
// a successful block moves into lineOffsets (free deleter), failures never
// reach it because buildIndex released them through indexRelease.
void* indexAllocate(void*, const size_t bytes) { return malloc(bytes); }
void indexRelease(void*, void* ptr) { free(ptr); }

struct FileReader {
  HalFile* file;
  bool error = false;
};

int indexRead(void* ctx, char* const out, const size_t cap) {
  auto* reader = static_cast<FileReader*>(ctx);
  const int n = reader->file->read(out, cap);
  if (n < 0) reader->error = true;
  return n;
}

}  // namespace

XtcSeries::XtcSeries(std::string indexPath, const std::string& cacheDir) : indexPath(std::move(indexPath)), lineBuf{} {
  folder = FsHelpers::extractFolderPath(this->indexPath);
  const size_t slash = folder.find_last_of('/');
  title = slash == std::string::npos ? folder : folder.substr(slash + 1);
  if (title.empty()) title = folder.empty() ? "/" : folder;  // root-level series.idx
  cachePath = cachePathFor(this->indexPath, cacheDir);
  listPath = this->indexPath;
}

std::string XtcSeries::cachePathFor(const std::string& indexPath, const std::string& cacheDir) {
  return cacheDir + "/xtcs_" + std::to_string(std::hash<std::string>{}(indexPath));
}

void XtcSeries::setupCacheDir() const {
  if (!Storage.exists(cachePath.c_str())) Storage.mkdir(cachePath.c_str());
}

bool XtcSeries::indexList(HalFile& file, bool& headerOnly) {
  FileReader reader{&file};
  series::IndexTable table;
  switch (series::buildIndex(&indexRead, &reader, &indexAllocate, &indexRelease, nullptr, table)) {
    case series::IndexResult::Ok:
      break;
    case series::IndexResult::OOM:
      LOG_ERR("XTS", "OOM: idx index");
      return false;
    case series::IndexResult::ReadError:
      // SdFat: -1 is an I/O error, 0 is EOF. Accepting a prefix here would
      // silently drop the chapters after the error.
      LOG_ERR("XTS", "idx read failed: %s", listPath.c_str());
      return false;
    case series::IndexResult::NotAnIndex:
      LOG_ERR("XTS", "Not a series index: %s", listPath.c_str());
      return false;
  }
  if (table.skipped > 0) LOG_ERR("XTS", "Skipped %lu invalid idx lines", static_cast<unsigned long>(table.skipped));
  lineOffsets.reset(table.block);
  lineOffsetTable = table.offsets;
  lineOffsetCount = table.count;
  headerOnly = table.headerOnly;
  return true;
}

bool XtcSeries::writeNaturalOrderList() {
  auto dir = Storage.open(folder.empty() ? "/" : folder.c_str());
  if (!dir || !dir.isDirectory()) {
    LOG_ERR("XTS", "Cannot open series folder: %s", folder.c_str());
    return false;
  }

  // Count matching files first so the name pool is sized (and checked) exactly.
  // Names are needed together only to sort them; freed before reading starts.
  // A checked pool + index sort replaces vector<string>: string growth would
  // abort on OOM under -fno-exceptions instead of failing the load.
  size_t candidates = 0;
  for (auto file = dir.openNextFile(); file; file = dir.openNextFile()) {
    file.getName(lineBuf, sizeof(lineBuf));
    if (file.isDirectory() || lineBuf[0] == '.' || !FsHelpers::hasXtcExtension(std::string_view(lineBuf))) continue;
    if (strlen(lineBuf) < FILE_NAME_BYTES) ++candidates;
  }
  dir.rewindDirectory();
  if (candidates > series::MAX_FALLBACK_FILES) candidates = series::MAX_FALLBACK_FILES;

  auto pool = makeUniqueNoThrow<char[]>(candidates * FILE_NAME_BYTES);
  auto order = makeUniqueNoThrow<uint16_t[]>(candidates);
  if (!pool || !order) {
    LOG_ERR("XTS", "OOM: natural order names");
    return false;
  }
  size_t orderCount = 0;
  for (auto file = dir.openNextFile(); file && orderCount < candidates; file = dir.openNextFile()) {
    file.getName(lineBuf, sizeof(lineBuf));
    if (file.isDirectory() || lineBuf[0] == '.' || !FsHelpers::hasXtcExtension(std::string_view(lineBuf))) continue;
    const size_t len = strlen(lineBuf);
    if (len >= FILE_NAME_BYTES) continue;
    memcpy(pool.get() + orderCount * FILE_NAME_BYTES, lineBuf, len + 1);
    order[orderCount] = static_cast<uint16_t>(orderCount);
    ++orderCount;
  }
  dir.close();
  std::sort(order.get(), order.get() + orderCount, [&pool](const uint16_t a, const uint16_t b) {
    return FsHelpers::naturalLess(std::string_view(pool.get() + a * FILE_NAME_BYTES),
                                  std::string_view(pool.get() + b * FILE_NAME_BYTES));
  });

  setupCacheDir();
  const std::string generated = cachePath + "/order.idx";
  HalFile out;
  if (!Storage.openFileForWrite("XTS", generated, out)) return false;
  out.write(series::HEADER.data(), series::HEADER.size());
  out.write("\n", 1);
  for (size_t i = 0; i < orderCount; ++i) {
    const std::string_view name(pool.get() + order[i] * FILE_NAME_BYTES);
    // Empty title: readEntry derives the stem, and repeating it here would
    // overflow the line buffer for long filenames (silently dropping chapters).
    const size_t n = series::formatEntry(lineBuf, sizeof(lineBuf), name, 0, {});
    if (n == 0 || out.write(lineBuf, n) != n) {
      LOG_ERR("XTS", "Cannot write chapter %s to generated list", name.data());
      return false;
    }
  }
  // The destructor closes too, but discards the result; pending data and
  // directory writes happen at close, so only report success after it.
  if (!out.close()) {
    LOG_ERR("XTS", "Close failed: %s", generated.c_str());
    return false;
  }
  listPath = generated;
  LOG_DBG("XTS", "Natural order list: %u files", static_cast<unsigned>(orderCount));
  return true;
}

bool XtcSeries::load() {
  listPath = indexPath;
  bool headerOnly = false;
  {
    HalFile file;
    if (!Storage.openFileForRead("XTS", indexPath, file) || !indexList(file, headerOnly)) return false;
  }

  if (headerOnly) {
    // The header-only table holds no offsets and nothing reads it before the
    // fallback replaces it; release it first so the fallback pool and the
    // second table never coexist with it.
    lineOffsets.reset();
    lineOffsetTable = nullptr;
    lineOffsetCount = 0;
    HalFile file;
    if (!writeNaturalOrderList() || !Storage.openFileForRead("XTS", listPath, file) || !indexList(file, headerOnly)) {
      return false;
    }
  }

  LOG_DBG("XTS", "Loaded series %s: %lu chapters", title.c_str(), static_cast<unsigned long>(chapterCount()));
  return chapterCount() > 0;
}

bool XtcSeries::openList(HalFile& file) const { return Storage.openFileForRead("XTS", listPath, file); }

bool XtcSeries::readEntry(HalFile& list, const uint32_t index, Entry& out) const {
  return readEntry(list, index, out, lineBuf, sizeof(lineBuf));
}

bool XtcSeries::readEntry(HalFile& list, const uint32_t index, Entry& out, char* const scratch,
                          const size_t scratchCap) const {
  if (index >= lineOffsetCount || !list.isOpen() || !list.seek(lineOffsetTable[index])) return false;
  const int n = list.read(scratch, scratchCap);
  if (n <= 0) return false;
  std::string_view line(scratch, static_cast<size_t>(n));
  const size_t newline = line.find('\n');
  if (newline != std::string_view::npos) line = line.substr(0, newline);

  series::EntryView entry;
  if (!series::parseEntry(line, entry) || entry.file.size() >= sizeof(out.file)) return false;
  copyTruncated(out.file, sizeof(out.file), entry.file);
  copyTruncated(out.title, sizeof(out.title), entry.title.empty() ? series::fileStem(entry.file) : entry.title);
  out.pages = entry.pages;
  return true;
}

bool XtcSeries::readEntry(const uint32_t index, Entry& out) const {
  HalFile list;
  return openList(list) && readEntry(list, index, out);
}

std::string XtcSeries::chapterPath(const char* file) const {
  return folder == "/" ? "/" + std::string(file) : folder + "/" + file;
}

bool XtcSeries::isAvailable(void* scan, const uint32_t index) {
  auto* s = static_cast<AvailabilityScan*>(scan);
  if (!s->entry) {
    s->entry = makeUniqueNoThrow<Entry>();
    s->scratch = makeUniqueNoThrow<char[]>(series::MAX_LINE_BYTES);
    if (!s->entry || !s->scratch || !s->series.openList(s->list)) return false;
  }
  return s->series.readEntry(s->list, index, *s->entry, s->scratch.get(), series::MAX_LINE_BYTES) &&
         Storage.exists(s->series.chapterPath(s->entry->file).c_str());
}

bool XtcSeries::isChapterAvailable(const uint32_t index) const {
  AvailabilityScan scan(*this);
  return isAvailable(&scan, index);
}

bool XtcSeries::loadProgress(uint32_t& chapter, uint32_t& page) const {
  if (chapterCount() == 0) return false;
  // Own scratch: this runs on the main task while the render task may be
  // reading entries through the shared member buffer.
  auto scratch = makeUniqueNoThrow<char[]>(series::MAX_LINE_BYTES);
  if (!scratch) return false;
  char savedFile[FILE_NAME_BYTES];
  series::Progress progress;
  {
    HalFile f;
    if (!Storage.openFileForRead("XTS", cachePath + "/progress.bin", f)) return false;
    static_assert(series::MAX_LINE_BYTES >= series::MAX_PROGRESS_BYTES, "progress must fit the scratch");
    auto* data = reinterpret_cast<uint8_t*>(scratch.get());
    const int n = f.read(data, series::MAX_PROGRESS_BYTES);
    if (n <= 0 || !series::decodeProgress(data, static_cast<size_t>(n), progress)) return false;
    if (progress.file.size() >= sizeof(savedFile)) return false;
    copyTruncated(savedFile, sizeof(savedFile), progress.file);
  }

  auto entry = makeUniqueNoThrow<Entry>();
  HalFile list;
  if (!entry || !openList(list)) return false;
  page = progress.page;
  if (progress.chapter < chapterCount() &&
      readEntry(list, progress.chapter, *entry, scratch.get(), series::MAX_LINE_BYTES) &&
      strcmp(entry->file, savedFile) == 0) {
    chapter = progress.chapter;
    return true;
  }
  // The idx was rewritten (chapters inserted or removed): find the file again.
  for (uint32_t i = 0; i < chapterCount(); ++i) {
    if (readEntry(list, i, *entry, scratch.get(), series::MAX_LINE_BYTES) && strcmp(entry->file, savedFile) == 0) {
      chapter = i;
      return true;
    }
  }
  chapter = progress.chapter < chapterCount() ? progress.chapter : chapterCount() - 1;
  page = 0;
  return true;
}
