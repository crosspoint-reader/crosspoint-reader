#include "Dictionary.h"

#include <Arduino.h>
#include <Logging.h>
#include <Memory.h>
#include <Utf8.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <string_view>

#include "../../lib/Epub/Epub/CjkBreaks.h"
#include "DictZip.h"
#include "DictionaryRegistry.h"
#include "StringUtils.h"
#include "TxtToHtml.h"

namespace {

// Shared temp file for entries lazily extracted from .dict.dz.
constexpr const char* DICT_TMP_FILE = "/.crosspoint/dict.tmp";

// Slack required above a definition buffer before we commit to reading it, so a
// request that would only just fit is refused rather than left to abort mid-read.
constexpr uint32_t DEFINITION_HEAP_HEADROOM_BYTES = 8 * 1024;

// Sampled-offset sidecar header, shared by the .qidx (over .idx) and .sidx
// (over .syn) sidecars: magic, version, sample interval, sample count, the
// source file size the sidecar was built from (staleness check), and the total
// entry count (bounds-checks the ordinal lookups a .syn hit resolves through).
constexpr uint32_t QIDX_MAGIC = 0x58444951;  // "QIDX" little-endian
constexpr uint32_t SIDX_MAGIC = 0x58444953;  // "SIDX" little-endian
constexpr uint32_t SIDECAR_VERSION = 2;      // bumped from 1: added entryCount
constexpr size_t SIDECAR_HEADER_BYTES = 6 * sizeof(uint32_t);

struct SidecarHeader {
  uint32_t sampleCount = 0;
  uint32_t sourceFileSize = 0;
  uint32_t entryCount = 0;
  bool valid = false;
};

SidecarHeader readSidecarHeader(HalFile& file, uint32_t magic, uint32_t sampleInterval) {
  SidecarHeader header;
  uint32_t raw[6];
  if (!file.seekSet(0) || file.read(raw, sizeof(raw)) != static_cast<int>(sizeof(raw))) return header;
  if (raw[0] != magic || raw[1] != SIDECAR_VERSION || raw[2] != sampleInterval) return header;
  header.sampleCount = raw[3];
  header.sourceFileSize = raw[4];
  header.entryCount = raw[5];
  header.valid = true;
  return header;
}

bool readSampleOffset(HalFile& file, uint32_t sampleIndex, uint32_t* out) {
  if (!file.seekSet(SIDECAR_HEADER_BYTES + static_cast<size_t>(sampleIndex) * sizeof(uint32_t))) return false;
  return file.read(out, sizeof(*out)) == static_cast<int>(sizeof(*out));
}

// A dictionary's .idx is kept in PSRAM up to this size; larger ones are searched on the card.
constexpr uint32_t MAX_RESIDENT_IDX_BYTES = 2 * 1024 * 1024;

// Copies the NUL-terminated headword at `at` into buf the way readWordInto() does (truncated to
// fit), and returns the offset just past its NUL, or 0 when it runs past the end.
size_t residentWordInto(const uint8_t* idx, const size_t size, const size_t at, char* buf, const size_t bufSize) {
  const auto* nul = static_cast<const uint8_t*>(std::memchr(idx + at, 0, size - at));
  if (!nul) return 0;
  const size_t len = static_cast<size_t>(nul - (idx + at));
  const size_t copy = std::min(len, bufSize - 1);
  std::memcpy(buf, idx + at, copy);
  buf[copy] = '\0';
  return at + len + 1;
}

uint32_t readBe32(const uint8_t* p) {
  return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
         (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

// Word characters for cleaning: ASCII alphanumerics plus any UTF-8
// continuation/lead byte, so accented words keep their edges.
bool isWordByte(unsigned char c) { return c >= 0x80 || std::isalnum(c) != 0; }

// Babylon's Duden conversion appends a comma to most index headwords
// ("Intelligenz,"). It is metadata punctuation, not part of the lookup key.
void normalizeIndexHeadword(char* word) {
  const size_t len = strlen(word);
  if (len > 0 && word[len - 1] == ',') word[len - 1] = '\0';
}

// Facts read from the .ifo at open time. Only the first 2KB is scanned — .ifo
// headers are tiny and both keys always appear early when present.
struct IfoFacts {
  bool offsets64 = false;        // idxoffsetbits=64 (unsupported)
  bool htmlDefinitions = false;  // sametypesequence=h or x (HTML or XDXF)
  std::string bookName;          // bookname=, shown in the definition panel's footer
  bool inlineTypes = false;      // no sametypesequence: each field carries its own type byte
};

IfoFacts readIfoFacts(const std::string& ifoPath) {
  IfoFacts facts;
  HalFile ifo;
  if (!Storage.openFileForRead("DICT", ifoPath, ifo)) return facts;
  char buf[2048];
  const int n = ifo.read(buf, sizeof(buf) - 1);
  if (n <= 0) return facts;
  buf[n] = '\0';
  const char* line = strstr(buf, "idxoffsetbits");
  const char* eq = line ? strchr(line, '=') : nullptr;
  facts.offsets64 = eq && strtol(eq + 1, nullptr, 10) == 64;
  line = strstr(buf, "sametypesequence");
  eq = line ? strchr(line, '=') : nullptr;
  facts.inlineTypes = !eq;
  if (eq) {
    // HTML and XDXF share the styled renderer; multi-type entries stay plain text.
    facts.htmlDefinitions = (eq[1] == 'h' || eq[1] == 'x') && (eq[2] == '\0' || eq[2] == '\r' || eq[2] == '\n');
  }
  // bookname= is the dictionary's own title; the folder name is the fallback at the call site.
  line = strstr(buf, "bookname");
  eq = line ? strchr(line, '=') : nullptr;
  if (eq) {
    const char* end = eq + 1;
    while (*end != '\0' && *end != '\r' && *end != '\n') end++;
    facts.bookName.assign(eq + 1, static_cast<size_t>(end - (eq + 1)));
  }
  return facts;
}

bool readInlineField(std::string_view& input, char& type, std::string_view& field, bool truncated) {
  type = input.front();
  input.remove_prefix(1);
  if (type >= 'A' && type <= 'Z') {
    if (input.size() < 4) return false;
    const size_t size = readBe32(reinterpret_cast<const uint8_t*>(input.data()));
    input.remove_prefix(4);
    if (size > input.size()) return false;
    input.remove_prefix(size);
    field = {};
    return true;
  }
  if (type < 'a' || type > 'z') return false;
  const size_t end = input.find('\0');
  if (end == std::string_view::npos && !truncated) return false;
  field = input.substr(0, end);
  input.remove_prefix(end == std::string_view::npos ? input.size() : end + 1);
  return true;
}

Dictionary::LookupResult decodeInlineFields(std::string& text, size_t start, bool truncated, bool* exceedsLimit) {
  const auto source = std::string_view(text).substr(start);
  size_t decodedSize = start;
  bool onlyMarkup = true;
  std::string decoded;
  for (int pass = 0; pass < 2; ++pass) {
    auto input = source;
    while (!input.empty()) {
      char type;
      std::string_view field;
      if (!readInlineField(input, type, field, truncated)) {
        LOG_ERR("DICT", "Invalid inline definition field");
        return Dictionary::LookupResult::ReadError;
      }
      if (field.empty()) continue;
      const bool markup = type == 'h' || type == 'x';
      if (pass == 0) {
        onlyMarkup = onlyMarkup && markup;
        decodedSize += markup ? field.size() : sizeof("<pre></pre>") - 1 + TxtToHtml::escapedHtmlSize(field);
        // Escaping plus <pre> wrappers expands bounded raw input by less than six times.
        const size_t limit = Dictionary::MAX_DEFINITION_BYTES * (exceedsLimit ? 1 : 6);
        if (decodedSize > limit) {
          if (exceedsLimit) *exceedsLimit = true;
          LOG_INF("DICT", "Decoded definition exceeds byte limit");
          return Dictionary::LookupResult::ReadError;
        }
      } else if (markup) {
        decoded.append(field);
      } else {
        decoded += "<pre>";
        TxtToHtml::appendEscapedHtml(decoded, field);
        decoded += "</pre>";
      }
    }
    if (pass == 0) {
      if (decodedSize == start) return Dictionary::LookupResult::NotFound;
      // Markup only shrinks, so remove its framing without another text buffer.
      if (onlyMarkup) {
        auto fields = source;
        size_t written = start;
        while (!fields.empty()) {
          char type;
          std::string_view field;
          if (!readInlineField(fields, type, field, truncated)) return Dictionary::LookupResult::ReadError;
          if (field.empty()) continue;
          memmove(text.data() + written, field.data(), field.size());
          written += field.size();
        }
        text.resize(written);
        return Dictionary::LookupResult::Found;
      }
      if (ESP.getMaxAllocHeap() < decodedSize + 1 + DEFINITION_HEAP_HEADROOM_BYTES) {
        LOG_ERR("DICT", "Low heap for %u byte decoded definition", static_cast<unsigned>(decodedSize));
        return Dictionary::LookupResult::LowMemory;
      }
      decoded.reserve(decodedSize);
      decoded.append(text.data(), start);
    }
  }
  text.swap(decoded);
  return Dictionary::LookupResult::Found;
}

}  // namespace

bool Dictionary::open(const char* folderName, const char* languageTag) {
  basePath.clear();
  hasSyn = false;
  htmlDefinitions = false;
  bookName.clear();
  language = InflectionRules::Language::Generic;
  std::string resolved;
  if (!DictionaryRegistry::resolveBasePath(folderName, resolved)) {
    LOG_ERR("DICT", "No dictionary found in folder '%s'", folderName ? folderName : "");
    return false;
  }

  if (!Storage.exists((resolved + ".idx").c_str())) {
    LOG_ERR("DICT", "%s.idx missing (compressed .idx.gz is not supported)", resolved.c_str());
    return false;
  }
  hasPlainDict = Storage.exists((resolved + ".dict").c_str());
  if (!hasPlainDict && !Storage.exists((resolved + ".dict.dz").c_str())) {
    LOG_ERR("DICT", "%s has no .dict or .dict.dz", resolved.c_str());
    return false;
  }
  const IfoFacts ifo = readIfoFacts(resolved + ".ifo");
  if (ifo.offsets64) {
    LOG_ERR("DICT", "%s uses 64-bit index offsets (unsupported)", resolved.c_str());
    return false;
  }
  // Checked once here so buildPath() can never fail on the lookup path.
  if (resolved.size() + LONGEST_SUFFIX_LEN + 1 > PATH_BUF_BYTES) {
    LOG_ERR("DICT", "Dictionary path too long (%u chars, max %u)", static_cast<unsigned>(resolved.size()),
            static_cast<unsigned>(PATH_BUF_BYTES - LONGEST_SUFFIX_LEN - 1));
    return false;
  }
  hasSyn = Storage.exists((resolved + ".syn").c_str());
  inlineTypes = ifo.inlineTypes;
  // Decoded inline fields come out as markup (plain fields wrapped in <pre>).
  htmlDefinitions = ifo.htmlDefinitions || inlineTypes;
  bookName = ifo.bookName.empty() ? (folderName ? folderName : "") : ifo.bookName;

  // The book's own tag wins; an untagged book falls back to the language folder
  // the dictionary lives in ("fr/<name>"), which languageFromCode reads as the
  // primary subtag up to the '/'.
  language = InflectionRules::languageFromCode(languageTag);
  if (language == InflectionRules::Language::Generic) language = InflectionRules::languageFromCode(folderName);

  basePath = std::move(resolved);
  return true;
}

bool Dictionary::buildPath(char* buf, size_t bufSize, const char* suffix) const {
  const int n = snprintf(buf, bufSize, "%s%s", basePath.c_str(), suffix);
  if (n < 0 || static_cast<size_t>(n) >= bufSize) {
    LOG_ERR("DICT", "Path too long: %s%s", basePath.c_str(), suffix);
    return false;
  }
  return true;
}

// A sidecar is stale when it is missing, unreadable, the wrong version, or built
// from a different source size. Missing source returns false (not stale): the
// dictionary is unusable without its .idx, and a vanished .syn degrades to no
// synonyms — neither is fixable by re-indexing here. This is the same rule
// openSession() applies to .qidx (a successful build always writes at least
// entry 0, so sampleCount == 0 means absent, stale or corrupt), expressed over a
// path so it can cover the .syn/.sidx pair too.
bool Dictionary::sidecarIsStale(const std::string& sourcePath, const std::string& sidecarPath, uint32_t magic) {
  HalFile src;
  if (!Storage.openFileForRead("DICT", sourcePath, src)) return false;
  const uint32_t srcSize = static_cast<uint32_t>(src.fileSize());

  HalFile sidecar;
  if (!Storage.openFileForRead("DICT", sidecarPath, sidecar)) return true;
  const SidecarHeader header = readSidecarHeader(sidecar, magic, SAMPLE_INTERVAL);
  return !header.valid || header.sourceFileSize != srcSize;
}

bool Dictionary::needsIndex() {
  if (!isOpen()) return false;
  if (sidecarIsStale(basePath + ".idx", basePath + ".qidx", QIDX_MAGIC)) return true;
  return hasSyn && sidecarIsStale(basePath + ".syn", basePath + ".sidx", SIDX_MAGIC);
}

bool Dictionary::buildIndex(void (*yieldFn)(void*), void* ctx, IndexResult* outResult) {
  const auto fail = [outResult](IndexResult r) {
    if (outResult) *outResult = r;
    return false;
  };
  if (outResult) *outResult = IndexResult::Ok;
  if (!isOpen()) return fail(IndexResult::ReadError);

  // The .idx sidecar is mandatory — lookups binary-search it. Rebuild only when
  // stale so a .syn-only change doesn't force a needless rescan of the (much
  // larger) .idx, and vice versa.
  if (sidecarIsStale(basePath + ".idx", basePath + ".qidx", QIDX_MAGIC) &&
      !buildSidecar(basePath + ".idx", basePath + ".qidx", QIDX_MAGIC, 8, yieldFn, ctx, outResult)) {
    return false;
  }

  // The synonym sidecar is best-effort: a failure here (e.g. transient OOM)
  // leaves synonym lookups disabled but the dictionary otherwise usable, so it
  // does not fail the build or overwrite *outResult. hasSyn is left alone — it
  // means "a .syn file exists", so needsIndex() keeps reporting the sidecar
  // stale and a later build retries. openSynonyms() is what declines the
  // synonym path while the sidecar is unusable.
  if (hasSyn && sidecarIsStale(basePath + ".syn", basePath + ".sidx", SIDX_MAGIC) &&
      !buildSidecar(basePath + ".syn", basePath + ".sidx", SIDX_MAGIC, 4, yieldFn, ctx, nullptr)) {
    LOG_ERR("DICT", "Synonym index build failed; synonyms disabled for %s", basePath.c_str());
  }
  return true;
}

// A sidecar scan that can stop after any chunk: the lookup runs it to the end, a reader runs it a
// few chunks at a time while idle. Each source entry is a NUL-terminated word followed by
// suffixBytes fixed bytes (8 for .idx: offset+size; 4 for .syn: ordinal).
struct Dictionary::SidecarScan {
  HalFile src;
  HalFile out;
  std::unique_ptr<uint8_t[]> buf;
  size_t chunkBytes = 0;
  std::string sourcePath;
  std::string sidecarPath;
  uint32_t magic = 0;
  uint32_t suffixBytes = 0;
  uint32_t srcSize = 0;
  uint32_t pos = 0;
  uint32_t suffixLeft = 0;  // 0 while scanning a word, else suffix bytes remaining
  uint32_t entryCount = 0;
  uint32_t sampleCount = 0;
  unsigned long startMs = 0;
  bool finished = false;

  ~SidecarScan() { abandon(); }

  // An unfinished sidecar has a zeroed header, which readSidecarHeader already rejects; removing it
  // keeps a half-written file from sitting on the card.
  void abandon() {
    if (finished) return;
    finished = true;
    if (out) {
      out.close();  // close before remove of the same path
      Storage.remove(sidecarPath.c_str());
    }
  }

  IndexResult begin(const std::string& source, const std::string& sidecar, const uint32_t sidecarMagic,
                    const uint32_t suffix, const size_t maxChunkBytes) {
    sourcePath = source;
    sidecarPath = sidecar;
    magic = sidecarMagic;
    suffixBytes = suffix;
    if (!Storage.openFileForRead("DICT", sourcePath, src)) return IndexResult::ReadError;
    srcSize = static_cast<uint32_t>(src.fileSize());
    // Large reads let SdFat fetch many sectors per transaction; the small one is the low-heap fallback.
    chunkBytes = maxChunkBytes;
    buf = makeUniqueNoThrow<uint8_t[]>(chunkBytes);
    if (!buf && chunkBytes > SMALL_CHUNK_BYTES) {
      chunkBytes = SMALL_CHUNK_BYTES;
      buf = makeUniqueNoThrow<uint8_t[]>(chunkBytes);
    }
    if (!buf) {
      LOG_ERR("DICT", "OOM: %u byte index scan buffer", static_cast<unsigned>(chunkBytes));
      return IndexResult::LowMemory;
    }
    // Sample offsets stream straight to the sidecar: a large source would otherwise cost tens of KB
    // of vector heap. The header slot stays zeroed until the scan succeeds.
    if (!Storage.openFileForWrite("DICT", sidecarPath, out)) return IndexResult::ReadError;
    const uint32_t placeholder[6] = {};
    const uint32_t firstEntry = 0;  // entry 0 always starts at byte 0
    if (out.write(placeholder, sizeof(placeholder)) != sizeof(placeholder) ||
        out.write(&firstEntry, sizeof(firstEntry)) != sizeof(firstEntry)) {
      return IndexResult::ReadError;
    }
    sampleCount = 1;
    startMs = millis();
    return IndexResult::Ok;
  }

  // Scans one chunk. Returns Running until the source is done, then writes the header.
  IndexStep step() {
    if (pos >= srcSize) return finish();
    const int n = src.read(buf.get(), chunkBytes);
    if (n <= 0) {
      LOG_ERR("DICT", "Index scan read failed at %lu", static_cast<unsigned long>(pos));
      return IndexStep::Failed;
    }
    int i = 0;
    while (i < n) {
      if (suffixLeft == 0) {
        const auto* nul = static_cast<const uint8_t*>(memchr(buf.get() + i, 0, n - i));
        if (!nul) break;
        i = static_cast<int>(nul - buf.get()) + 1;
        suffixLeft = suffixBytes;
        continue;
      }
      const uint32_t take = std::min<uint32_t>(suffixLeft, static_cast<uint32_t>(n - i));
      suffixLeft -= take;
      i += static_cast<int>(take);
      if (suffixLeft == 0) {
        entryCount++;
        const uint32_t nextEntryStart = pos + i;
        if (entryCount % SAMPLE_INTERVAL == 0 && nextEntryStart < srcSize) {
          if (out.write(&nextEntryStart, sizeof(nextEntryStart)) != sizeof(nextEntryStart)) {
            return IndexStep::Failed;
          }
          sampleCount++;
        }
      }
    }
    pos += n;
    return pos >= srcSize ? finish() : IndexStep::Running;
  }

  IndexStep finish() {
    const uint32_t header[6] = {magic, SIDECAR_VERSION, SAMPLE_INTERVAL, sampleCount, srcSize, entryCount};
    if (!out.seekSet(0) || out.write(header, sizeof(header)) != sizeof(header)) return IndexStep::Failed;
    out.close();
    finished = true;
    LOG_INF("DICT", "Indexed %lu entries (%lu samples) from %s in %lu ms (%u B reads)",
            static_cast<unsigned long>(entryCount), static_cast<unsigned long>(sampleCount), sourcePath.c_str(),
            millis() - startMs, static_cast<unsigned>(chunkBytes));
    return IndexStep::Done;
  }
};

bool Dictionary::buildSidecar(const std::string& sourcePath, const std::string& sidecarPath, uint32_t magic,
                              uint32_t suffixBytes, void (*yieldFn)(void*), void* ctx, IndexResult* outResult) {
  const auto fail = [outResult](IndexResult r) {
    if (outResult) *outResult = r;
    return false;
  };
  // A reader may be building this sidecar while idle: finish its scan rather than start over, and
  // never have two writers on one file.
  if (backgroundScan && backgroundScan->sidecarPath == sidecarPath) {
    IndexStep step = IndexStep::Running;
    for (uint32_t chunks = 1; step == IndexStep::Running; chunks++) {
      step = backgroundScan->step();
      if (yieldFn && chunks % 16 == 0) yieldFn(ctx);
    }
    if (step != IndexStep::Done) backgroundScan->abandon();  // before this build writes the same path
    backgroundScan = nullptr;                                // its owner frees it
    if (step == IndexStep::Done) return true;
    LOG_ERR("DICT", "Background index build of %s failed; rebuilding", sidecarPath.c_str());
  }

  SidecarScan scan;
  const IndexResult started = scan.begin(sourcePath, sidecarPath, magic, suffixBytes, LARGE_CHUNK_BYTES);
  if (started != IndexResult::Ok) return fail(started);
  uint32_t sinceYield = 0;
  IndexStep step = IndexStep::Running;
  while (step == IndexStep::Running) {
    step = scan.step();
    sinceYield += scan.chunkBytes;
    if (yieldFn && sinceYield >= 64 * 1024) {
      sinceYield = 0;
      yieldFn(ctx);
    }
  }
  if (step != IndexStep::Done) {
    LOG_ERR("DICT", "Index build failed, removing %s", sidecarPath.c_str());
    return fail(IndexResult::ReadError);  // the scan's destructor removes the partial sidecar
  }
  return true;
}

Dictionary::SidecarScan* Dictionary::backgroundScan = nullptr;

Dictionary::IndexBuilder::IndexBuilder() = default;

Dictionary::IndexBuilder::~IndexBuilder() {
  if (Dictionary::backgroundScan == scan.get()) Dictionary::backgroundScan = nullptr;
}

bool Dictionary::IndexBuilder::start(const char* folder) {
  if (!dict.open(folder) || !dict.needsIndex()) return false;
  return startNext();
}

bool Dictionary::IndexBuilder::startNext() {
  if (Dictionary::backgroundScan == scan.get()) Dictionary::backgroundScan = nullptr;
  scan.reset();
  const std::string& base = dict.basePath;
  const bool qidx = sidecarIsStale(base + ".idx", base + ".qidx", QIDX_MAGIC);
  if (!qidx && !(dict.hasSyn && sidecarIsStale(base + ".syn", base + ".sidx", SIDX_MAGIC))) return false;
  scan = makeUniqueNoThrow<SidecarScan>();
  if (!scan) return false;
  const IndexResult started = qidx ? scan->begin(base + ".idx", base + ".qidx", QIDX_MAGIC, 8, SMALL_CHUNK_BYTES)
                                   : scan->begin(base + ".syn", base + ".sidx", SIDX_MAGIC, 4, SMALL_CHUNK_BYTES);
  if (started != IndexResult::Ok) {
    scan.reset();
    return false;
  }
  Dictionary::backgroundScan = scan.get();
  return true;
}

Dictionary::IndexStep Dictionary::IndexBuilder::step(const uint32_t budgetMs) {
  if (!scan || Dictionary::backgroundScan != scan.get()) {
    // A lookup took the scan over and finished it (or it was never started): check what is left.
    return startNext() ? IndexStep::Running : IndexStep::Done;
  }
  const unsigned long start = millis();
  IndexStep result = IndexStep::Running;
  while (result == IndexStep::Running && millis() - start < budgetMs) result = scan->step();
  if (result == IndexStep::Failed) {
    Dictionary::backgroundScan = nullptr;
    scan.reset();
    return IndexStep::Failed;
  }
  if (result == IndexStep::Done) return startNext() ? IndexStep::Running : IndexStep::Done;
  return IndexStep::Running;
}

int Dictionary::readWordInto(HalFile& file, char* buf, size_t bufSize) {
  size_t i = 0;
  while (i < bufSize - 1) {
    const int ch = file.read();
    if (ch < 0) return -1;  // EOF or I/O error
    if (ch == 0) {
      buf[i] = '\0';
      return static_cast<int>(i);
    }
    buf[i++] = static_cast<char>(ch);
  }
  // Word too long for buffer — consume remaining bytes to stay in sync
  buf[bufSize - 1] = '\0';
  int ch;
  do {
    ch = file.read();
  } while (ch > 0);
  return static_cast<int>(bufSize - 1);
}

bool Dictionary::openSession(LookupSession& session) {
  if (!isOpen()) return false;

  // One buffer reused for both paths — no transient heap on the lookup path.
  char path[PATH_BUF_BYTES];
  if (!buildPath(path, sizeof(path), ".idx")) return false;
  if (!Storage.openFileForRead("DICT", path, session.idx)) return false;
  session.idxSize = static_cast<uint32_t>(session.idx.fileSize());

  // The sidecar is optional and its header only has to be validated once per
  // lookup; without a usable one locate() scans from byte 0.
  if (!buildPath(path, sizeof(path), ".qidx")) return true;
  if (Storage.openFileForRead("DICT", path, session.qidx)) {
    const SidecarHeader header = readSidecarHeader(session.qidx, QIDX_MAGIC, SAMPLE_INTERVAL);
    // The samples must fit in the file: a damaged count would otherwise index past the PSRAM copy.
    const size_t qidxSize = session.qidx.fileSize();
    if (header.valid && header.sourceFileSize == session.idxSize && header.sampleCount > 0 &&
        qidxSize >= SIDECAR_HEADER_BYTES &&
        header.sampleCount <= (qidxSize - SIDECAR_HEADER_BYTES) / sizeof(uint32_t)) {
      session.sampleCount = header.sampleCount;
      session.entryCount = header.entryCount;
      if (ResidentFiles::kAvailable && session.idxSize <= MAX_RESIDENT_IDX_BYTES) {
        // Samples first: they are small, and loading them second could evict the index just loaded.
        const std::string samplesKey = basePath + ".qidx";
        const std::string idxKey = basePath + ".idx";
        session.residentSamples =
            ResidentFiles::acquire(samplesKey.c_str(), session.sampleCount, session.qidx, SIDECAR_HEADER_BYTES,
                                   static_cast<size_t>(session.sampleCount) * sizeof(uint32_t));
        if (session.residentSamples) {
          session.residentIdx =
              ResidentFiles::acquire(idxKey.c_str(), session.idxSize, session.idx, 0, session.idxSize);
        }
      }
    }
  }
  return true;
}

bool Dictionary::openSynonyms(LookupSession& session) {
  if (session.synOpened) return session.synSize > 0;
  session.synOpened = true;
  if (!hasSyn) return false;

  char path[PATH_BUF_BYTES];
  if (!buildPath(path, sizeof(path), ".syn") || !Storage.openFileForRead("DICT", path, session.syn)) {
    // A .syn exists but won't open: the synonym probe never reached a verdict, so
    // flag it the way openSession() flags an unopenable .idx rather than let
    // lookup() report a genuine miss for a word the .syn does carry.
    session.synFailed = true;
    return false;
  }
  session.synSize = static_cast<uint32_t>(session.syn.fileSize());

  if (buildPath(path, sizeof(path), ".sidx") && Storage.openFileForRead("DICT", path, session.sidx)) {
    const SidecarHeader header = readSidecarHeader(session.sidx, SIDX_MAGIC, SAMPLE_INTERVAL);
    if (header.valid && header.sourceFileSize == session.synSize) session.synSampleCount = header.sampleCount;
  }

  // Unlike .qidx, whose absence only costs locate() a bounded-cost scan of an
  // already-open file, an unusable .sidx would make every miss read the whole
  // .syn a byte at a time under the storage mutex. Decline the synonym path
  // instead and release both handles; needsIndex() still reports .sidx stale, so
  // the next index pass rebuilds it.
  if (session.synSampleCount == 0) {
    LOG_ERR("DICT", "Synonym index unusable for %s; synonyms skipped", basePath.c_str());
    session.synFailed = true;
    session.synSize = 0;
    session.sidx.close();
    session.syn.close();
    return false;
  }
  return true;
}

// Shared by locate() (.qidx over .idx) and locateSynonym() (.sidx over .syn):
// both sidecars have the same layout and both sources are sorted word-first, so
// the descent is identical and only the file pair differs.
uint32_t Dictionary::bisectSamples(HalFile& sidecar, HalFile& source, uint32_t sampleCount, const char* target) {
  uint32_t startByte = 0;
  if (sampleCount == 0) return startByte;  // no usable sidecar: scan from the start

  uint32_t lo = 0;
  uint32_t hi = sampleCount - 1;
  while (lo < hi) {
    const uint32_t mid = (lo + hi + 1) / 2;
    uint32_t offset = 0;
    if (!readSampleOffset(sidecar, mid, &offset) || !source.seekSet(offset) ||
        readWordInto(source, wordBuf, sizeof(wordBuf)) < 0) {
      lo = 0;  // unreadable sample: abandon the descent and scan from the start
      break;
    }
    // The linear scan below normalizes every headword it reads; the bisect must use the same
    // key or it descends on "Intelligenz," while the scan looks for "Intelligenz" and lands on
    // the wrong offset (Babylon's Duden conversion, see normalizeIndexHeadword).
    normalizeIndexHeadword(wordBuf);
    // Strictly below: a headword listed several times may start before the last sample equal to
    // it, and the scan has to see the whole run.
    if (StringUtils::asciiCaseCmp(wordBuf, target) < 0) {
      lo = mid;
    } else {
      hi = mid - 1;
    }
  }
  readSampleOffset(sidecar, lo, &startByte);
  return startByte;
}

// Both files stay open across the stem-variant probes; every read below seeks
// absolutely first, so a shared handle carries no position state between calls.
DictLocation Dictionary::locate(LookupSession& session, const char* target, std::string* matchedHeadwordOut) {
  DictLocation result;
  sameHeadwordCount = 0;

  // One .idx entry (headword, BE32 offset, BE32 size) against the target; false once past it.
  const auto take = [&](const uint8_t* suffix) {
    normalizeIndexHeadword(wordBuf);
    const int cmp = StringUtils::asciiCaseCmp(wordBuf, target);
    if (cmp == 0 && !result.found) {
      result.offset = readBe32(suffix);
      result.size = readBe32(suffix + 4);
      result.found = true;
      if (matchedHeadwordOut) *matchedHeadwordOut = wordBuf;
    } else if (cmp == 0) {
      // Every further entry of the same headword (homographs) is a definition of its own.
      if (sameHeadwordCount == MAX_SAME_HEADWORD - 1) return false;
      DictLocation& more = sameHeadword[sameHeadwordCount++];
      more = DictLocation{readBe32(suffix), readBe32(suffix + 4), true, false};
    }
    return cmp <= 0;
  };

  const uint8_t* idx = ResidentFiles::data(session.residentIdx);
  const auto* samples = reinterpret_cast<const uint32_t*>(ResidentFiles::data(session.residentSamples));
  if (idx && samples) {
    // The same bisect and scan as below, over the copy in PSRAM.
    const size_t size = session.idxSize;
    uint32_t lo = 0;
    uint32_t hi = session.sampleCount - 1;
    while (lo < hi) {
      const uint32_t mid = (lo + hi + 1) / 2;
      if (samples[mid] >= size || residentWordInto(idx, size, samples[mid], wordBuf, sizeof(wordBuf)) == 0) {
        lo = 0;
        break;
      }
      normalizeIndexHeadword(wordBuf);
      if (StringUtils::asciiCaseCmp(wordBuf, target) < 0) {
        lo = mid;
      } else {
        hi = mid - 1;
      }
    }
    size_t at = samples[lo];
    if (at >= size) {
      result.readError = true;  // as a failed seek on the card
      return result;
    }
    while (at < size) {
      const size_t next = residentWordInto(idx, size, at, wordBuf, sizeof(wordBuf));
      if (next == 0 || next + 8 > size) break;
      if (!take(idx + next)) break;
      at = next + 8;
    }
    return result;
  }

  // Bisect the sampled offsets to the last sample whose headword < target.
  const uint32_t startByte = bisectSamples(session.qidx, session.idx, session.sampleCount, target);

  // Linear scan of at most SAMPLE_INTERVAL entries: headword NUL, BE32 offset,
  // BE32 size. The index is sorted, so stop at the first headword > target.
  if (!session.idx.seekSet(startByte)) {
    LOG_ERR("DICT", "Index seek to %lu failed", static_cast<unsigned long>(startByte));
    result.readError = true;
    return result;
  }
  while (static_cast<uint32_t>(session.idx.position()) < session.idxSize) {
    // Not flagged as readError: readWordInto returns -1 for EOF and IO error
    // alike, so a short tail can't be told from a truncated .idx. Treat it as
    // the end of the index rather than risk reporting a read failure for what
    // is really a miss.
    if (readWordInto(session.idx, wordBuf, sizeof(wordBuf)) < 0) break;
    uint8_t suffix[8];
    if (session.idx.read(suffix, 8) != 8) break;
    if (!take(suffix)) break;
  }
  return result;
}

DictLocation Dictionary::locateByOrdinal(LookupSession& session, uint32_t ordinal, std::string* matchedHeadwordOut) {
  DictLocation result;

  // The .qidx samples are taken at fixed entry-count boundaries (every
  // SAMPLE_INTERVAL entries), so sample (ordinal / SAMPLE_INTERVAL) lands on
  // entry (ordinal / SAMPLE_INTERVAL) * SAMPLE_INTERVAL; scan forward the
  // remainder. Without a usable sidecar, count entries from byte 0.
  uint32_t startByte = 0;
  uint32_t startOrdinal = 0;
  if (session.sampleCount > 0) {
    if (session.entryCount != 0 && ordinal >= session.entryCount) return result;  // out of range
    uint32_t sampleIndex = ordinal / SAMPLE_INTERVAL;
    if (sampleIndex >= session.sampleCount) sampleIndex = session.sampleCount - 1;
    if (readSampleOffset(session.qidx, sampleIndex, &startByte)) {
      startOrdinal = sampleIndex * SAMPLE_INTERVAL;
    } else {
      startByte = 0;
    }
  }

  // Each entry is headword NUL + BE32 offset + BE32 size. Skip to the target,
  // guarding against EOF for a malformed .syn ordinal past the last entry.
  if (!session.idx.seekSet(startByte)) {
    LOG_ERR("DICT", "Index seek to %lu failed", static_cast<unsigned long>(startByte));
    result.readError = true;
    return result;
  }
  uint8_t suffix[8];
  for (uint32_t e = startOrdinal; e < ordinal; e++) {
    if (readWordInto(session.idx, wordBuf, sizeof(wordBuf)) < 0 || session.idx.read(suffix, 8) != 8) return result;
    if (static_cast<uint32_t>(session.idx.position()) >= session.idxSize) return result;  // ordinal past last entry
  }
  if (static_cast<uint32_t>(session.idx.position()) >= session.idxSize) return result;
  if (readWordInto(session.idx, wordBuf, sizeof(wordBuf)) < 0 || session.idx.read(suffix, 8) != 8) return result;
  result.offset = readBe32(suffix);
  result.size = readBe32(suffix + 4);
  result.found = true;
  if (matchedHeadwordOut) *matchedHeadwordOut = wordBuf;
  return result;
}

DictLocation Dictionary::locateSynonym(LookupSession& session, const char* target, std::string* matchedHeadwordOut) {
  DictLocation result;
  if (!openSynonyms(session)) {
    result.readError = session.synFailed;  // false when there is simply no .syn
    return result;
  }

  // Bisect the sampled offsets to the last synonym <= target, same descent
  // locate() runs over .qidx/.idx.
  const uint32_t startByte = bisectSamples(session.sidx, session.syn, session.synSampleCount, target);

  // Linear scan of at most SAMPLE_INTERVAL entries: synonym NUL, BE32 ordinal.
  // Sorted, so stop at the first synonym > target. Reading the ordinal before
  // calling locateByOrdinal() (which reuses wordBuf) avoids any aliasing.
  std::string firstHeadword;
  if (!session.syn.seekSet(startByte)) {
    LOG_ERR("DICT", "Synonym seek to %lu failed", static_cast<unsigned long>(startByte));
    result.readError = true;
    return result;
  }
  while (static_cast<uint32_t>(session.syn.position()) < session.synSize) {
    if (readWordInto(session.syn, wordBuf, sizeof(wordBuf)) < 0) break;
    uint8_t ordBytes[4];
    if (session.syn.read(ordBytes, 4) != 4) break;

    const int cmp = StringUtils::asciiCaseCmp(wordBuf, target);
    if (cmp > 0) break;
    if (cmp != 0) continue;
    // Every entry for this synonym, adjacent in the sorted .syn. The scan position is kept across
    // locateByOrdinal(), which reads .idx/.qidx only.
    std::string headword;
    const DictLocation hit = locateByOrdinal(session, readBe32(ordBytes), &headword);
    result.readError = result.readError || hit.readError;
    if (!hit.found) continue;
    if (!result.found) {
      result = hit;
      if (matchedHeadwordOut) *matchedHeadwordOut = headword;
      firstHeadword = std::move(headword);
      continue;
    }
    bool repeated = StringUtils::asciiCaseCmp(firstHeadword.c_str(), headword.c_str()) == 0;
    for (uint8_t i = 0; i < synonymMoreCount && !repeated; i++) {
      repeated = StringUtils::asciiCaseCmp(synonymMoreHeadword[i].c_str(), headword.c_str()) == 0;
    }
    if (repeated) continue;
    if (synonymMoreCount == MAX_SAME_HEADWORD - 1) break;
    synonymMore[synonymMoreCount] = hit;
    synonymMoreHeadword[synonymMoreCount] = std::move(headword);
    synonymMoreCount++;
  }
  return result;
}

bool Dictionary::readDefinition(const DictLocation& location, std::string& out, LookupResult* outResult) {
  const auto fail = [outResult](LookupResult r) {
    if (outResult) *outResult = r;
    return false;
  };
  if (!location.found) return fail(LookupResult::NotFound);
  const uint32_t size = std::min(location.size, MAX_DEFINITION_BYTES);
  if (size == 0) {
    LOG_ERR("DICT", "Zero-length definition entry");
    return fail(LookupResult::ReadError);
  }

  // Refuse before touching the heap or the SD: std::string growth aborts on OOM
  // (-fno-exceptions), and the extraction below transiently holds a chunk buffer
  // plus a 32KB inflate window we'd rather not commit to a doomed lookup.
  if (ESP.getMaxAllocHeap() < size + DEFINITION_HEAP_HEADROOM_BYTES) {
    LOG_ERR("DICT", "Low heap for %lu byte definition", static_cast<unsigned long>(size));
    return fail(LookupResult::LowMemory);
  }

  char pathBuf[PATH_BUF_BYTES];
  const char* path = pathBuf;
  uint32_t offset = 0;
  if (hasPlainDict) {
    if (!buildPath(pathBuf, sizeof(pathBuf), ".dict")) return fail(LookupResult::ReadError);
    offset = location.offset;
  } else {
    if (!buildPath(pathBuf, sizeof(pathBuf), ".dict.dz")) return fail(LookupResult::ReadError);
    HalFile tmp = Storage.open(DICT_TMP_FILE, O_WRITE | O_CREAT | O_TRUNC);
    if (!tmp) {
      LOG_ERR("DICT", "Failed to open %s", DICT_TMP_FILE);
      return fail(LookupResult::ReadError);
    }
    DictZip::ExtractError xerr = DictZip::ExtractError::None;
    if (!DictZip::extractEntry(pathBuf, location.offset, size, tmp, &xerr)) {
      // Map the specific extraction cause to the lookup result: allocation
      // failure (heap fragmentation) vs corrupt/truncated .dz vs an IO error.
      LOG_ERR("DICT", "dictzip extraction failed for %s (error %d)", basePath.c_str(), static_cast<int>(xerr));
      switch (xerr) {
        case DictZip::ExtractError::LowMemory:
          return fail(LookupResult::LowMemory);
        case DictZip::ExtractError::ReadError:
          return fail(LookupResult::ReadError);
        case DictZip::ExtractError::Decompress:
        default:
          return fail(LookupResult::Decompress);
      }
    }
    tmp.close();  // close before reopening the same path for read
    path = DICT_TMP_FILE;
  }

  HalFile dict;
  if (!Storage.openFileForRead("DICT", path, dict)) return fail(LookupResult::ReadError);
  const uint32_t dictSize = static_cast<uint32_t>(dict.fileSize());
  if (offset > dictSize || size > dictSize - offset) {
    LOG_ERR("DICT", "Definition out of bounds (%lu+%lu > %lu)", static_cast<unsigned long>(offset),
            static_cast<unsigned long>(size), static_cast<unsigned long>(dictSize));
    return fail(LookupResult::ReadError);
  }

  if (!dict.seekSet(offset)) {
    LOG_ERR("DICT", "Seek to %lu failed", static_cast<unsigned long>(offset));
    return fail(LookupResult::ReadError);
  }
  out.assign(size, '\0');
  // The bounds check above guarantees the bytes exist, so a short read is an IO
  // failure — surface it instead of returning a silently truncated definition.
  if (dict.read(&out[0], size) != static_cast<int>(size)) {
    out.clear();
    return fail(LookupResult::ReadError);
  }
  if (inlineTypes) {
    const auto result = decodeInlineFields(out, 0, location.size > size, nullptr);
    if (result != LookupResult::Found) {
      out.clear();
      return fail(result);
    }
  }
  // Keep room for the viewer's plain-text fallback while retaining the input.
  if (htmlDefinitions && ESP.getMaxAllocHeap() < out.size() + DEFINITION_HEAP_HEADROOM_BYTES) {
    LOG_ERR("DICT", "Low heap for %lu byte definition fallback", static_cast<unsigned long>(out.size()));
    return fail(LookupResult::LowMemory);
  }
  return true;
}

std::string Dictionary::cleanWord(const char* word) {
  if (!word) return "";
  std::string result(word);
  // Remove marks before trimming so they cannot hide edge punctuation.
  const auto* read = reinterpret_cast<const unsigned char*>(result.c_str());
  size_t written = 0;
  while (*read) {
    const auto* charStart = read;
    const uint32_t cp = utf8NextCodepoint(&read);
    if (isHebrewMark(cp) || isArabicVowelMark(cp)) {
      continue;
    }
    const size_t bytes = static_cast<size_t>(read - charStart);
    memmove(result.data() + written, charStart, bytes);
    written += bytes;
  }
  result.resize(written);
  const auto* b = reinterpret_cast<const unsigned char*>(result.c_str());
  size_t start = 0;
  size_t end = result.size();
  // Curly quotes and dashes (General Punctuation U+2000-U+206F = E2 80/81 xx)
  // are all >= 0x80, so isWordByte keeps them; strip those 3-byte codepoints
  // from the edges too, or EPUB text like garage.” never matches a headword.
  while (start < end) {
    if (!isWordByte(b[start]))
      start++;
    else if (end - start >= 3 && b[start] == 0xE2 && (b[start + 1] == 0x80 || b[start + 1] == 0x81))
      start += 3;
    else {
      const unsigned char* p = b + start;
      const uint32_t cp = utf8NextCodepoint(&p);

      if (CjkBreaks::isNoBreakAfterCjkPunctuation(cp)) {
        start += static_cast<size_t>(p - (b + start));
      } else {
        break;
      }
    }
  }
  while (end > start) {
    if (!isWordByte(b[end - 1]))
      end--;
    else if (end - start >= 3 && b[end - 3] == 0xE2 && (b[end - 2] == 0x80 || b[end - 2] == 0x81))
      end -= 3;
    else {
      size_t lastCharStart = end - 1;
      while (lastCharStart > start && (b[lastCharStart] & 0xC0) == 0x80) {
        lastCharStart--;
      }
      const unsigned char* p = b + lastCharStart;
      const uint32_t cp = utf8NextCodepoint(&p);
      if (CjkBreaks::isNoBreakBeforeCjkPunctuation(cp)) {
        end = lastCharStart;
      } else {
        break;
      }
    }
  }
  if (start >= end) return "";

  result.resize(end);
  result.erase(0, start);
  std::transform(result.begin(), result.end(), result.begin(),
                 [](unsigned char c) { return c >= 0x80 ? c : static_cast<unsigned char>(std::tolower(c)); });
  return result;
}

bool Dictionary::lookup(const char* word, std::string& definitionOut, std::string& matchedHeadwordOut,
                        LookupResult* outResult) {
  const auto setResult = [outResult](LookupResult r) {
    if (outResult) *outResult = r;
  };
  setResult(LookupResult::NotFound);
  for (uint8_t i = 0; i < synonymMoreCount; i++) synonymMoreHeadword[i].clear();
  synonymMoreCount = 0;
  const std::string cleaned = cleanWord(word);
  if (cleaned.empty() || !isOpen()) return false;

  // One set of open handles for the exact-match probe, the synonym probe and
  // every stem variant, scoped so .idx/.qidx (and .syn/.sidx) close before
  // readDefinition() opens the data file.
  DictLocation location;
  bool searchFailed = false;
  {
    LookupSession session;
    // Couldn't open .idx: the search never reached a verdict, so this is a read
    // failure, not a miss.
    if (!openSession(session)) {
      setResult(LookupResult::ReadError);
      return false;
    }

    location = locate(session, cleaned.c_str(), &matchedHeadwordOut);
    searchFailed = location.readError;

    // Dictionary-authored synonyms (alternate spellings, irregular forms) take
    // precedence over the rule-based variants: they are exact, language-agnostic
    // and cost one probe, where the rules cost one probe each.
    if (!location.found && hasSyn) {
      location = locateSynonym(session, cleaned.c_str(), &matchedHeadwordOut);
      searchFailed = searchFailed || location.readError;
    }

    if (!location.found) {
      std::vector<std::string> variants;
      InflectionRules::variants(language, cleaned, variants);
      for (const auto& variant : variants) {
        location = locate(session, variant.c_str(), &matchedHeadwordOut);
        searchFailed = searchFailed || location.readError;
        if (location.found) break;
      }
    }
  }
  if (!location.found) {
    // A search that never reached a verdict (couldn't open or seek .idx) is a
    // read failure, not a miss — reporting "Not found" is the bug this PR exists
    // for. Otherwise the word is genuinely not in the dictionary.
    if (searchFailed) setResult(LookupResult::ReadError);
    return false;
  }

  // Found in the index — propagate the precise failure reason from readDefinition
  // (decompression / low memory / read error) so the caller can name it.
  if (!readDefinition(location, definitionOut, outResult)) return false;
  // The other entries of the same headword follow, separated like sections. Appending can move the
  // whole text, so the joined size must stay within the definition cap and fit one free block; an
  // entry that does not, or cannot be read, ends the list there and the first definition stands.
  std::string more;
  for (uint8_t i = 0; i < sameHeadwordCount; i++) {
    const size_t joined = definitionOut.size() + 5 + sameHeadword[i].size;
    if (joined > MAX_DEFINITION_BYTES || ESP.getMaxAllocHeap() < joined + DEFINITION_HEAP_HEADROOM_BYTES) break;
    if (!readDefinition(sameHeadword[i], more)) break;
    definitionOut += htmlDefinitions ? "<hr/>" : "\n\n";
    definitionOut += more;
  }
  setResult(LookupResult::Found);
  return true;
}

bool Dictionary::readSynonymMatch(const uint8_t index, std::string& definitionOut, std::string& headwordOut,
                                  LookupResult* outResult) {
  if (index >= synonymMoreCount) {
    if (outResult) *outResult = LookupResult::NotFound;
    return false;
  }
  if (!readDefinition(synonymMore[index], definitionOut, outResult)) return false;
  headwordOut = synonymMoreHeadword[index];
  if (outResult) *outResult = LookupResult::Found;
  return true;
}
