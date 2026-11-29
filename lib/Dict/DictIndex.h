#pragma once

#include <HalStorage.h>

#include <cstdint>
#include <string>

// On-disk format for dictionary index records.
// Index file is a sorted array of these; binary search by headword.
// Dat file contains the variable-length definition text that offset/length point into.
struct DictIndexRecord {
  static constexpr size_t HEADWORD_SIZE = 32;

  // Part-of-speech flags (posFlags field). Written by tools/dict_convert/convert_jmdict.py from
  // JMdict partOfSpeech tags / Yomitan rules; used to validate deinflection candidates (a candidate
  // produced by a godan rule must resolve to an entry that IS a godan verb -- prevents だとい
  // matching 妥当 via the い→う masu-stem rule). 0 means "no POS data" (pre-flags dict files have a
  // zero pad byte here) and accepts every candidate, so old dictionaries keep today's behaviour.
  static constexpr uint8_t POS_V1 = 0x01;     // ichidan verb
  static constexpr uint8_t POS_V5 = 0x02;     // godan verb
  static constexpr uint8_t POS_VS = 0x04;     // suru verb
  static constexpr uint8_t POS_VK = 0x08;     // kuru verb
  static constexpr uint8_t POS_ADJ_I = 0x10;  // i-adjective
  static constexpr uint8_t POS_OTHER = 0x20;  // tagged, but none of the above (noun, particle, ...)
  // Kana READING record of an entry whose headwords are kanji (品柄→しながら). Set by the
  // converter; kana-only lemmas stay unflagged. Hiragana segmentation suppresses uncommon
  // flagged matches -- text that equals a rare kanji word's reading is morphology, not the word.
  static constexpr uint8_t POS_READING = 0x40;

  char headword[HEADWORD_SIZE]{};
  uint32_t offset{};
  uint16_t length{};
  uint8_t priority{};
  uint8_t posFlags{};
} __attribute__((packed));

static_assert(sizeof(DictIndexRecord) == 40, "DictIndexRecord must be 40 bytes");

struct DictEntry {
  std::string headword;
  std::string definition;
  uint8_t priority{};
  uint8_t sourceDict = 0;  // DictIndex::DICT_* constant of the dictionary that answered (0 = unset)
  uint8_t posFlags = 0;    // DictIndexRecord::POS_* flags of the best matched record (0 = none/unset)
};

// Opens vocab.idx / vocab.dat (legacy: jmdict.idx / jmdict.dat) from the SD card and provides
// O(log n) lookup by headword via binary search over the sorted index file.
// No full-file load — each search step reads one 40-byte record.
class DictIndex {
 public:
  // Check whether the dictionary files exist on the SD card.
  static bool isAvailable();
  // isAvailable() for another language folder ("jp", "zh", "yue"), for a status display. Switches
  // the folder and back, which drops the lookup caches: not for use during a lookup session.
  static bool isInstalled(const char* folder);

  // Select the language folder the files are read from: "jp" (default) or "zh". The reader sets
  // it when a book opens. Switching releases every cache, so call it between lookup sessions.
  static void setLanguageFolder(const char* folder);
  // The folder a book should read: `folder`, except a Cantonese book without the yue dictionary
  // reads the Mandarin one, which covers most of its words. Probes the card; call on book open.
  static const char* installedFolderFor(const char* folder);
  static const char* languageFolder();

  // Display name of a dictionary slot (DICT_JMDICT, DICT_NAMES, DICT_GRAMMAR or DICT_KANJI), from
  // the <folder>/vocab.title, names.title, grammar.title or kanji.title (hanzi.title, hanja.title) the converter wrote.
  // Empty when absent; the caller then falls back to a name of its own.
  static const char* slotTitle(uint8_t dict);

  // Preferred filenames. The vocab/names dictionaries also accept the pre-rename legacy
  // filenames (jmdict/jmnedict) -- resolved at runtime by the accessors below, so existing SD
  // cards keep working without any re-conversion or renaming.
  static constexpr const char* VOCAB_IDX_PATH = "/dictionaries/jp/vocab.idx";
  static constexpr const char* VOCAB_DAT_PATH = "/dictionaries/jp/vocab.dat";
  static constexpr const char* NAMES_IDX_PATH = "/dictionaries/jp/names.idx";
  static constexpr const char* NAMES_DAT_PATH = "/dictionaries/jp/names.dat";
  // Yomitan files moved into /dictionaries/jp may still retain the original
  // converter basenames. Keep those names working without a re-conversion.
  static constexpr const char* JP_LEGACY_VOCAB_IDX_PATH = "/dictionaries/jp/jmdict.idx";
  static constexpr const char* JP_LEGACY_VOCAB_DAT_PATH = "/dictionaries/jp/jmdict.dat";
  static constexpr const char* JP_LEGACY_NAMES_IDX_PATH = "/dictionaries/jp/jmnedict.idx";
  static constexpr const char* JP_LEGACY_NAMES_DAT_PATH = "/dictionaries/jp/jmnedict.dat";
  static constexpr const char* OLD_VOCAB_IDX_PATH = "/dict/vocab.idx";
  static constexpr const char* OLD_VOCAB_DAT_PATH = "/dict/vocab.dat";
  static constexpr const char* OLD_NAMES_IDX_PATH = "/dict/names.idx";
  static constexpr const char* OLD_NAMES_DAT_PATH = "/dict/names.dat";
  static constexpr const char* LEGACY_VOCAB_IDX_PATH = "/dict/jmdict.idx";
  static constexpr const char* LEGACY_VOCAB_DAT_PATH = "/dict/jmdict.dat";
  static constexpr const char* LEGACY_NAMES_IDX_PATH = "/dict/jmnedict.idx";
  static constexpr const char* LEGACY_NAMES_DAT_PATH = "/dict/jmnedict.dat";
  static constexpr const char* GRAMMAR_IDX_PATH = "/dictionaries/jp/grammar.idx";
  static constexpr const char* GRAMMAR_DAT_PATH = "/dictionaries/jp/grammar.dat";
  static constexpr const char* OLD_GRAMMAR_IDX_PATH = "/dict/grammar.idx";
  static constexpr const char* OLD_GRAMMAR_DAT_PATH = "/dict/grammar.dat";
  // One entry per character (KANJIDIC, Wiktionary hanzi), shown after a word's own entries.
  static constexpr const char* KANJI_IDX_PATH = "/dictionaries/jp/kanji.idx";
  static constexpr const char* KANJI_DAT_PATH = "/dictionaries/jp/kanji.dat";
  // The same slot named for its script; read when kanji.idx is absent.
  static constexpr const char* HANZI_IDX_PATH = "/dictionaries/jp/hanzi.idx";
  static constexpr const char* HANJA_IDX_PATH = "/dictionaries/jp/hanja.idx";

  // Resolved paths for the vocab/names dictionaries: the preferred filename if it exists on the
  // SD card, else the legacy one. Probed lazily on first use and cached; releaseCaches() clears
  // the cache so files uploaded mid-session (web file transfer) are picked up by the next lookup
  // session. Always returns a stable pointer to one of the constants above.
  static const char* vocabIdxPath();
  static const char* vocabDatPath();
  static const char* namesIdxPath();
  static const char* namesDatPath();
  static const char* grammarIdxPath();
  static const char* grammarDatPath();
  static const char* kanjiIdxPath();
  static const char* kanjiDatPath();

  // Which dictionaries lookupExact() should consult. Each dict search is ~2 SD reads, so scoping
  // out dictionaries a candidate can't possibly be in is the main lever for Word Lookup speed:
  //  - deinflected (conjugated) candidates only live in the vocab dict (names/grammar aren't
  //    inflected);
  //  - the names dict holds proper names, which are kanji/katakana -- never pure hiragana;
  //  - grammar holds multi-char patterns -- never a single character.
  static constexpr uint8_t DICT_JMDICT = 1;
  static constexpr uint8_t DICT_GRAMMAR = 2;
  static constexpr uint8_t DICT_NAMES = 4;
  static constexpr uint8_t DICT_ALL = DICT_JMDICT | DICT_GRAMMAR | DICT_NAMES;
  // Not in DICT_ALL: a word scan never matches it. Looked up per character with lookupKanji().
  static constexpr uint8_t DICT_KANJI = 8;

  // The kanji dictionary's entry for one character (UTF-8). False when there is none or no
  // kanji dictionary is installed.
  static bool lookupKanji(const char* character, DictEntry& out);

  // Look up a headword in the index.  Returns true and fills `out` on hit.
  // Collects all readings from the requested dictionaries into a single definition.
  // needDefinition=false skips reading the definition payloads from the .dat file (out.definition
  // is left empty) and the adjacent-record collect walk -- existence, headword and matchLength are
  // still exact. The Word Lookup page scan uses this: it discards definitions for most positions,
  // and each avoided definition is 1-5 SD reads.
  // posMask (DictIndexRecord::POS_* bits): when nonzero, only records whose posFlags intersect the
  // mask (or records with posFlags==0, i.e. no POS data) count as hits. Used to validate
  // deinflection candidates against the entry's actual word class.
  static bool lookupExact(const char* headword, DictEntry& out, uint8_t dictMask = DICT_ALL, bool needDefinition = true,
                          uint8_t posMask = 0);

  // After a lookupExact() miss: false when no headword in the searched dictionaries starts with
  // the key, so no longer window can match either. True after a hit or when that is not known.
  static bool longerHeadwordMayExist();

  // Look up in a specific index/dat file pair. Collects ALL entries with
  // the same headword (scanning adjacent records) and merges definitions
  // (unless needDefinition=false; see lookupExact). posMask: see lookupExact.
  static bool lookupInFile(const char* headword, const char* idxPath, const char* datPath, DictEntry& out,
                           bool needDefinition = true, uint8_t posMask = 0);

  // Free all lookup caches (sparse-index tiers, record block caches) and close the dictionary
  // files, returning ~30KB to the heap pool. MUST be called when a Word Lookup activity exits:
  // heavy operations right after a lookup session (e.g. horizontal re-pagination needs one
  // contiguous 32KB block for the zip inflate dictionary) fail if this memory lingers. The next
  // lookup transparently rebuilds everything (~0.5s).
  // True when the most recent lookup found matching records but dropped one or more purely
  // because the heap could not hold them (see the guard in lookupInFile). Lets a caller free
  // memory and retry instead of presenting the empty result to the reader as "no definition".
  // Reading the flag clears it.
  static bool consumeHeapLimited();
  // Whether a block of `bytes` fits with the headroom lookups keep for the rest of the system.
  static bool fitsInHeap(size_t bytes);

  static void releaseCaches();

  // Builds missing or stale .spx sidecars on the device, a slice at a time. Without one, every
  // lookup binary-searches its .idx on the SD card and one page's scan takes tens of seconds.
  class SpxBuilder {
   public:
    SpxBuilder() = default;
    ~SpxBuilder();  // an unfinished sidecar is removed
    SpxBuilder(const SpxBuilder&) = delete;
    SpxBuilder& operator=(const SpxBuilder&) = delete;

    enum class Step : uint8_t { Running, Done, Failed };
    // Starts the next dictionary whose .spx is missing or stale. False when none is left.
    bool startNext();
    // Writes checkpoints for about budgetMs. Done when this dictionary's .spx is in place.
    Step step(uint32_t budgetMs);

   private:
    void abandon();
    HalFile idx;
    HalFile out;
    char idxPath[64] = {};
    char tmpPath[72] = {};
    uint32_t recordCount = 0;
    uint32_t fineCount = 0;
    uint32_t written = 0;
    uint8_t nextSlot = 0;
    bool active = false;
    unsigned long startMs = 0;
  };

  // Diagnostic: logs and resets the running lookupExact()/record-cache counters. Call with a
  // label (e.g. "buildSelectableGlyphs") right after a scan to see the real call volume instead
  // of guessing. Temporary instrumentation for the Word Lookup slowness investigation.
  static void logAndResetStats(const char* label);
};
