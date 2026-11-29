#pragma once

#include <HalStorage.h>
#include <ResidentFiles.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "InflectionRules.h"

// Result of an index search — file location of a definition without reading it.
struct DictLocation {
  uint32_t offset = 0;  // byte offset in .dict data
  uint32_t size = 0;    // byte length in .dict data
  bool found = false;
  // Set when the search was cut short by an .idx open or seek failure rather than
  // reaching a verdict, so a failed search isn't reported as a genuine miss.
  bool readError = false;
};

// Slim StarDict reader: exact-match lookup with a synonym and mini stemming
// fallback.
//
// Expects /dictionaries/<folder>/<stem>.idx (uncompressed) plus <stem>.dict or
// <stem>.dict.dz, and an optional <stem>.syn synonym index. Lookups
// binary-search a lazily built sampled-offset sidecar (<stem>.qidx, byte offset
// of every SAMPLE_INTERVAL-th .idx entry), then linear-scan at most
// SAMPLE_INTERVAL entries. A present .syn gets a parallel <stem>.sidx sidecar;
// its entries carry an ordinal (the N-th .idx entry) resolved back to a byte
// offset via the same fixed-interval .qidx samples. Everything streams from SD;
// no index is held in RAM.
class Dictionary {
 public:
  // Why a lookup did not return a definition — so the UI can tell a genuine
  // miss apart from a real failure, and name the failure.
  enum class LookupResult : uint8_t {
    Found,       // hit — definition filled
    NotFound,    // the word is genuinely not in the dictionary
    LowMemory,   // found, but an allocation failed: the ~32KB .dict.dz inflate
                 // window / chunk buffer, or the definition text buffer, couldn't
                 // be obtained from the fragmented heap. THIS is the "stopped
                 // finding words until restart" case — definitively memory.
    Decompress,  // found, but decompression genuinely failed (corrupt/truncated
                 // .dict.dz — a read/inflate error, not a memory shortage)
    ReadError,   // found, but a file open/bounds/IO error prevented reading it
  };

  // Resolve the dictionary folder and validate its files. Rejects
  // dictionaries with 64-bit index offsets (idxoffsetbits=64 in .ifo).
  //
  // languageTag is the book's EPUB language ("fr", "fr-FR"), and selects the
  // inflection rules a missed lookup retries. When it names no rule set the
  // folder's own language prefix is used instead, so a dictionary the user
  // picked as the global fallback still inflects for an untagged book
  // (/dictionaries/fr/<name> → French).
  bool open(const char* folderName, const char* languageTag = nullptr);
  bool isOpen() const { return !basePath.empty(); }

  // True when the .qidx sidecar (or the .sidx sidecar of a present .syn) is
  // missing or stale — call buildIndex() first so the UI can show an
  // "Indexing…" message for the slow first pass.

  // True when the .ifo declares sametypesequence=h or x (HTML or XDXF) and
  // the viewer may lay them out through the EPUB rendering pipeline.
  bool definitionsAreHtml() const { return htmlDefinitions; }

  // Title for the definition panel's footer: the .ifo's bookname when it has one,
  // otherwise the dictionary's folder name. Empty only when no dictionary is open.
  const std::string& getBookName() const { return bookName; }

  bool needsIndex();

  // Why an index build failed — the scan buffer is a heap allocation, so the
  // same fragmentation that breaks lookups can break indexing, and it deserves
  // the same "Not enough memory" rather than a generic error.
  enum class IndexResult : uint8_t {
    Ok,
    LowMemory,  // the scan buffer couldn't be allocated
    ReadError,  // source open/read or sidecar write failure
  };

  // One streaming pass over .idx writing the .qidx sidecar, plus a pass over
  // .syn writing the .sidx sidecar when a synonym file is present. Each sidecar
  // is rebuilt only when actually stale. yieldFn (optional) is called every
  // ~64KB consumed to feed the watchdog / repaint the UI. *outResult (if
  // provided) reports why a failed build failed; only the mandatory .idx pass
  // can fail the build (a failed .syn pass just disables synonyms).
  bool buildIndex(void (*yieldFn)(void*) = nullptr, void* ctx = nullptr, IndexResult* outResult = nullptr);

  enum class IndexStep : uint8_t { Running, Done, Failed };
  // Builds a dictionary's sidecars a few chunks at a time, so a reader can index while idle and the
  // first lookup does not wait for it. Declared below the class.
  class IndexBuilder;

  // Clean the word, look it up, and on a miss retry dictionary-authored
  // synonyms then the open language's inflection variants. On a hit fills
  // the definition text (capped at MAX_DEFINITION_BYTES) and the headword as
  // stored in the index. Returns true on a hit. *outResult (if provided)
  // reports the precise outcome so the UI can distinguish a genuine miss from a
  // decompression / low-memory / read failure.
  bool lookup(const char* word, std::string& definitionOut, std::string& matchedHeadwordOut,
              LookupResult* outResult = nullptr);

  // A .syn entry can point at several headwords (よんで -> 読む and 呼ぶ). lookup() returns the
  // first; the others it found are read here, one entry each, until the next lookup().
  uint8_t moreSynonymMatches() const { return synonymMoreCount; }
  bool readSynonymMatch(uint8_t index, std::string& definitionOut, std::string& headwordOut,
                        LookupResult* outResult = nullptr);

  static std::string cleanWord(const char* word);

  static constexpr uint32_t MAX_DEFINITION_BYTES = 64 * 1024;

 private:
  static constexpr uint32_t SAMPLE_INTERVAL = 256;
  static constexpr size_t LARGE_CHUNK_BYTES = 32 * 1024;  // a lookup waiting on the build
  static constexpr size_t SMALL_CHUNK_BYTES = 4096;       // background slices and the low-heap fallback

  struct SidecarScan;
  // The scan an IndexBuilder is running, so a lookup's buildIndex() finishes it instead of opening a
  // second writer on the same sidecar. Main-loop only.
  static SidecarScan* backgroundScan;

  // Longest "<basePath><suffix>" the lookup path builds, rounded up. basePath is
  // "/dictionaries/<folder>/<stem>" (14 fixed chars) and the longest suffix is
  // ".dict.dz", leaving ~137 chars for folder + stem — far beyond any real
  // dictionary. open() rejects anything that would not fit, so the hot path
  // cannot fail on length. Kept under the 256-byte stack-local guideline.
  static constexpr size_t PATH_BUF_BYTES = 160;

  // Length of the longest suffix appended to basePath (".dict.dz"); used for
  // the open()-time length check.
  static constexpr size_t LONGEST_SUFFIX_LEN = sizeof(".dict.dz") - 1;

  // Compose "<basePath><suffix>" into a caller-supplied stack buffer. The
  // lookup path runs this instead of `basePath + suffix` so path construction
  // costs no transient heap — see LookupSession. (A lookup still allocates
  // elsewhere: cleanWord(), the inflection variants and the matched
  // headword.) False (and logs) when the path would not fit, which open() has
  // already ruled out.
  bool buildPath(char* buf, size_t bufSize, const char* suffix) const;

  // The .idx / .qidx handles shared by every locate() call in one lookup. A
  // lookup probes up to InflectionRules::MAX_VARIANTS candidates; opening the
  // two files per probe cost two SD opens and two std::string path temporaries
  // each, churning the same heap whose fragmentation makes lookups fail
  // mid-session. Opened once per lookup instead, with the paths built via
  // buildPath(). The .syn / .sidx handles are opened lazily by
  // locateSynonym() — only an exact miss consults them, so a hit never pays for
  // two extra SD opens.
  struct LookupSession {
    HalFile idx;
    HalFile qidx;
    HalFile syn;
    HalFile sidx;
    uint32_t idxSize = 0;
    uint32_t sampleCount = 0;  // 0 when the sidecar is absent, stale or empty
    uint32_t entryCount = 0;   // .idx entries the sidecar was built over; 0 = unknown
    uint32_t synSize = 0;
    uint32_t synSampleCount = 0;
    bool synOpened = false;  // openSynonyms() has run (success or failure)
    // A .syn exists but couldn't be searched (open failure, or no usable .sidx),
    // so a miss is an unfinished search rather than a verdict. Distinct from
    // "this dictionary has no .syn", which is a legitimate miss.
    bool synFailed = false;
    // The .idx and its sample offsets resident in PSRAM (PSRAM boards, ResidentFiles):
    // locate() then searches memory instead of the SD card. Invalid otherwise.
    ResidentFiles::Ref residentIdx;
    ResidentFiles::Ref residentSamples;
  };

  // Open .idx (required) and .qidx (optional — locate() falls back to a full
  // scan without it). False when the dictionary is closed or .idx won't open.
  bool openSession(LookupSession& session);

  // Open .syn / .sidx into the session on first use. Idempotent; returns false
  // when there is no usable synonym index — either because no .syn exists, or
  // because it couldn't be opened / its .sidx is unusable, which sets
  // session.synFailed and releases both handles (an unindexed .syn is never
  // scanned linearly).
  bool openSynonyms(LookupSession& session);

  // Bisect a sampled-offset sidecar (.qidx over .idx, .sidx over .syn) to the
  // byte offset of the last sampled entry whose word is <= target, so the caller
  // only has to linear-scan at most SAMPLE_INTERVAL entries from there. Returns
  // 0 — scan source from the start — when sampleCount is 0 or a sample is
  // unreadable. Clobbers wordBuf.
  uint32_t bisectSamples(HalFile& sidecar, HalFile& source, uint32_t sampleCount, const char* target);

  DictLocation locate(LookupSession& session, const char* target, std::string* matchedHeadwordOut);

  // Resolve an ordinal (the N-th .idx entry, 0-based) to its .dict location via
  // the .qidx samples. Used to follow a .syn synonym back to its headword.
  DictLocation locateByOrdinal(LookupSession& session, uint32_t ordinal, std::string* matchedHeadwordOut);

  // Bisect the .syn/.sidx synonym index for target; on a hit follow its ordinal
  // through locateByOrdinal(). Returns not-found when no .syn exists. Further
  // matches for the same synonym, other headwords than the first, are kept in
  // synonymMore.
  DictLocation locateSynonym(LookupSession& session, const char* target, std::string* matchedHeadwordOut);

  // One streaming pass over sourcePath writing a sampled-offset sidecar. Each
  // source entry is a NUL-terminated word followed by suffixBytes fixed bytes
  // (8 for .idx: offset+size; 4 for .syn: ordinal). magic tags the sidecar.
  // *outResult (if provided) reports why a failed pass failed.
  static bool buildSidecar(const std::string& sourcePath, const std::string& sidecarPath, uint32_t magic,
                           uint32_t suffixBytes, void (*yieldFn)(void*), void* ctx, IndexResult* outResult);

  // True when sidecarPath must be (re)built from sourcePath: missing/unreadable/
  // wrong-version sidecar, or a source-size mismatch. Shared by needsIndex() and
  // buildIndex() so each sidecar is rebuilt only when actually stale.
  static bool sidecarIsStale(const std::string& sourcePath, const std::string& sidecarPath, uint32_t magic);

  // Read the definition at location. On failure returns false and, if outResult
  // is given, sets it to the specific reason (Decompress / LowMemory / ReadError).
  bool readDefinition(const DictLocation& location, std::string& out, LookupResult* outResult = nullptr);

  // Read a null-terminated word from an open file into buf (max bufSize-1
  // chars). Returns the number of characters read (excluding null), or -1 on
  // EOF/error. Over-long words are truncated but the stream stays in sync.
  static int readWordInto(HalFile& file, char* buf, size_t bufSize);

  std::string basePath;  // "/dictionaries/<folder>/<stem>", empty when not open
  // Rule set the miss path retries, resolved once by open().
  InflectionRules::Language language = InflectionRules::Language::Generic;
  bool hasPlainDict = false;
  bool hasSyn = false;  // a <stem>.syn synonym index exists next to the .idx
  bool htmlDefinitions = false;
  bool inlineTypes = false;  // .ifo without sametypesequence (see decodeInlineFields)
  // The .ifo's bookname=, or the folder name when the .ifo does not declare one.
  std::string bookName;

  // Further .idx entries filed under the headword of the last locate() hit: a .idx may list a
  // headword once per part of speech, and the sorted index keeps them adjacent. Fixed, so a
  // lookup allocates no container; a longer run is cut short.
  static constexpr uint8_t MAX_SAME_HEADWORD = 8;
  DictLocation sameHeadword[MAX_SAME_HEADWORD - 1];
  uint8_t sameHeadwordCount = 0;

  // The headwords after the first that the last lookup's .syn match points at, in dictionary
  // order and without repeats. Fixed, so a lookup allocates no container; more are cut off.
  DictLocation synonymMore[MAX_SAME_HEADWORD - 1];
  std::string synonymMoreHeadword[MAX_SAME_HEADWORD - 1];
  uint8_t synonymMoreCount = 0;

  // Shared scan buffer: lookups are single-threaded and this avoids a
  // 256-byte array on the stack of every locate() call.
  char wordBuf[256] = {};
};

class Dictionary::IndexBuilder {
 public:
  IndexBuilder();
  ~IndexBuilder();  // an unfinished sidecar is removed
  IndexBuilder(const IndexBuilder&) = delete;
  IndexBuilder& operator=(const IndexBuilder&) = delete;

  // Opens the dictionary in folder and starts its first stale sidecar. False when nothing needs
  // building or the build could not start.
  bool start(const char* folder);
  // Scans for about budgetMs. Done once every sidecar is built.
  IndexStep step(uint32_t budgetMs);

 private:
  bool startNext();
  Dictionary dict;
  std::unique_ptr<SidecarScan> scan;
};
