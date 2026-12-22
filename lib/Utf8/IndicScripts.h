#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>

// The scripts CrossPoint shapes: the Indic scripts, and the Brahmic scripts
// of Southeast Asia (Thai, Lao, Myanmar, Khmer), which write words without
// spaces between them. What the shaper, line breaking, font probes and the
// unshaped fallback need to know about each one.
//
// Mirrored by SCRIPTS in lib/EpdFont/scripts/shaping_blob.py, which builds the
// layout tables .cpfont files carry for these scripts.
namespace indic {

struct CodepointRange {
  uint32_t first;
  uint32_t last;
};

struct ScriptInfo {
  const char* name;
  // The script's Unicode blocks; unused entries are {0, 0}.
  CodepointRange blocks[3];
  uint32_t isoTag;  // ISO 15924 code packed big-endian, as hb_script_from_iso15924_tag() takes it
  uint32_t probe;   // letter KA: a font that maps it draws the script
  bool spaceless;   // words are written without spaces between them (lines break between syllables)

  constexpr bool contains(const uint32_t cp) const {
    return std::any_of(std::begin(blocks), std::end(blocks),
                       [cp](const CodepointRange& b) { return b.last != 0 && cp >= b.first && cp <= b.last; });
  }
};

constexpr uint32_t isoTag(const char (&code)[5]) {
  return (static_cast<uint32_t>(code[0]) << 24) | (static_cast<uint32_t>(code[1]) << 16) |
         (static_cast<uint32_t>(code[2]) << 8) | static_cast<uint32_t>(code[3]);
}

// The first twelve are consecutive 128-codepoint blocks from U+0900, so
// scriptOf() indexes them; Myanmar and Khmer follow.
inline constexpr ScriptInfo SCRIPTS[] = {
    {"Devanagari", {{0x0900, 0x097F}}, isoTag("Deva"), 0x0915, false},  // Hindi, Marathi, Nepali, Sanskrit
    {"Bengali", {{0x0980, 0x09FF}}, isoTag("Beng"), 0x0995, false},     // Bengali, Assamese
    {"Gurmukhi", {{0x0A00, 0x0A7F}}, isoTag("Guru"), 0x0A15, false},    // Punjabi
    {"Gujarati", {{0x0A80, 0x0AFF}}, isoTag("Gujr"), 0x0A95, false},    // Gujarati
    {"Oriya", {{0x0B00, 0x0B7F}}, isoTag("Orya"), 0x0B15, false},       // Odia
    {"Tamil", {{0x0B80, 0x0BFF}}, isoTag("Taml"), 0x0B95, false},       // Tamil
    {"Telugu", {{0x0C00, 0x0C7F}}, isoTag("Telu"), 0x0C15, false},      // Telugu
    {"Kannada", {{0x0C80, 0x0CFF}}, isoTag("Knda"), 0x0C95, false},     // Kannada
    {"Malayalam", {{0x0D00, 0x0D7F}}, isoTag("Mlym"), 0x0D15, false},   // Malayalam
    {"Sinhala", {{0x0D80, 0x0DFF}}, isoTag("Sinh"), 0x0D9A, false},     // Sinhala
    {"Thai", {{0x0E00, 0x0E7F}}, isoTag("Thai"), 0x0E01, true},         // Thai
    {"Lao", {{0x0E80, 0x0EFF}}, isoTag("Laoo"), 0x0E81, true},          // Lao
    // Burmese, Shan, Mon, Karen, Pali; the extended blocks serve Khamti Shan, Aiton, Phake,
    // Tai Laing, Shan Pali, Pa'o Karen tones and Palaung.
    {"Myanmar", {{0x1000, 0x109F}, {0xA9E0, 0xA9FF}, {0xAA60, 0xAA7F}}, isoTag("Mymr"), 0x1000, true},
    {"Khmer", {{0x1780, 0x17FF}}, isoTag("Khmr"), 0x1780, true},  // Khmer
};
inline constexpr size_t SCRIPT_COUNT = sizeof(SCRIPTS) / sizeof(SCRIPTS[0]);
inline constexpr size_t BLOCK_INDEXED_COUNT = 12;  // Devanagari .. Lao
inline constexpr size_t THAI = 10;
inline constexpr size_t LAO = 11;
inline constexpr size_t MYANMAR = 12;
inline constexpr size_t KHMER = 13;
inline constexpr uint32_t FIRST_CODEPOINT = 0x0900;
inline constexpr uint32_t LAST_CODEPOINT = 0xAA7F;

constexpr bool scriptsAreConsecutiveBlocks() {
  for (size_t i = 0; i < BLOCK_INDEXED_COUNT; i++) {
    const uint32_t first = FIRST_CODEPOINT + 0x80 * static_cast<uint32_t>(i);
    if (SCRIPTS[i].blocks[0].first != first || SCRIPTS[i].blocks[0].last != first + 0x7F ||
        SCRIPTS[i].blocks[1].last != 0) {
      return false;
    }
  }
  return true;
}
static_assert(scriptsAreConsecutiveBlocks(), "scriptOf() indexes SCRIPTS by block");
static_assert(SCRIPTS[THAI].probe == 0x0E01 && SCRIPTS[LAO].probe == 0x0E81 && SCRIPTS[MYANMAR].probe == 0x1000 &&
                  SCRIPTS[KHMER].probe == 0x1780 && SCRIPT_COUNT == KHMER + 1,
              "THAI, LAO, MYANMAR and KHMER index SCRIPTS");

constexpr uint32_t ZWNJ = 0x200C;
constexpr uint32_t ZWJ = 0x200D;
constexpr uint32_t DOTTED_CIRCLE = 0x25CC;
// Written before the consonant whose syllable it belongs to.
constexpr uint32_t MALAYALAM_DOT_REPH = 0x0D4E;

// Codepoints every Indic script uses, which belong to the script of the text
// around them: the Vedic stress signs and dandas (encoded in the Devanagari
// block), the joiners that steer conjunct formation, and the dotted circle
// that stands in for a missing base.
constexpr bool isShared(const uint32_t cp) {
  return (cp >= 0x0951 && cp <= 0x0954) || cp == 0x0964 || cp == 0x0965 || cp == ZWNJ || cp == ZWJ ||
         cp == DOTTED_CIRCLE;
}

// The script `cp` is written in, or nullptr for shared and other codepoints.
constexpr const ScriptInfo* scriptOf(const uint32_t cp) {
  if (cp < FIRST_CODEPOINT || cp > LAST_CODEPOINT || isShared(cp)) return nullptr;
  if (cp < FIRST_CODEPOINT + 0x80 * BLOCK_INDEXED_COUNT) return &SCRIPTS[(cp - FIRST_CODEPOINT) >> 7];
  for (size_t i = BLOCK_INDEXED_COUNT; i < SCRIPT_COUNT; i++) {
    if (SCRIPTS[i].contains(cp)) return &SCRIPTS[i];
  }
  return nullptr;
}

constexpr size_t indexOf(const ScriptInfo& script) { return static_cast<size_t>(&script - SCRIPTS); }

// True when the UTF-8 at `p` starts a codepoint of a shaped script's block:
//   U+0900-U+0EFF  E0 A4 xx .. E0 BB xx  (Indic, Thai, Lao)
//   U+1000-U+109F  E1 80 xx .. E1 82 9F  (Myanmar)
//   U+1780-U+17FF  E1 9E xx .. E1 9F xx  (Khmer)
//   U+A9E0-U+A9FF  EA A7 A0 .. EA A7 BF  (Myanmar Extended-B)
//   U+AA60-U+AA7F  EA A9 A0 .. EA A9 BF  (Myanmar Extended-A)
// Reads p[2] only after a non-NUL p[1], so a NUL-terminated string is safe.
inline bool startsIndic(const unsigned char* p) {
  switch (p[0]) {
    case 0xE0:
      return p[1] >= 0xA4 && p[1] <= 0xBB;
    case 0xE1:
      return p[1] == 0x80 || p[1] == 0x81 || (p[1] == 0x82 && p[2] <= 0x9F) || p[1] == 0x9E || p[1] == 0x9F;
    case 0xEA:
      return (p[1] == 0xA7 || p[1] == 0xA9) && p[2] >= 0xA0 && p[2] <= 0xBF;
    default:
      return false;
  }
}

// True when `utf8` contains any codepoint of a shaped script's block. A byte scan.
inline bool containsIndic(const char* utf8) {
  if (utf8 == nullptr) return false;
  for (const auto* p = reinterpret_cast<const unsigned char*>(utf8); *p; ++p) {
    if (startsIndic(p)) return true;
  }
  return false;
}

// Viramas (Unicode canonical combining class 9): they kill a consonant's
// inherent vowel and, in most scripts, bind the next consonant into a conjunct.
// Myanmar's invisible stacker and Khmer's coeng only bind; the visible
// killers (Myanmar asat, Thai phinthu) end a syllable and are not listed.
inline constexpr uint32_t VIRAMAS[] = {0x094D, 0x09CD, 0x0A4D, 0x0ACD, 0x0B4D, 0x0BCD, 0x0C4D,
                                       0x0CCD, 0x0D3B, 0x0D3C, 0x0D4D, 0x0DCA, 0x1039, 0x17D2};
// Nuktas (combining class 7): a dot below that makes a new consonant.
inline constexpr uint32_t NUKTAS[] = {0x093C, 0x09BC, 0x0A3C, 0x0ABC, 0x0B3C, 0x0C3C, 0x0CBC};

constexpr bool isVirama(const uint32_t cp) {
  return std::any_of(std::begin(VIRAMAS), std::end(VIRAMAS), [cp](const uint32_t v) { return v == cp; });
}

constexpr bool isNukta(const uint32_t cp) {
  return std::any_of(std::begin(NUKTAS), std::end(NUKTAS), [cp](const uint32_t n) { return n == cp; });
}

// Every combining sign of the shaped blocks: Unicode general categories Mn
// and Mc (vowel signs, nuktas, viramas, candrabindu, anusvara, visarga, tone,
// stress and length marks), as HarfBuzz's tables (lib/OtShaper/OtUnicodeData.h)
// classify them. Sorted.
inline constexpr CodepointRange DEPENDENT_SIGNS[] = {
    // Devanagari
    {0x0900, 0x0903},
    {0x093A, 0x093C},
    {0x093E, 0x094F},
    {0x0951, 0x0957},
    {0x0962, 0x0963},
    // Bengali
    {0x0981, 0x0983},
    {0x09BC, 0x09BC},
    {0x09BE, 0x09C4},
    {0x09C7, 0x09C8},
    {0x09CB, 0x09CD},
    {0x09D7, 0x09D7},
    {0x09E2, 0x09E3},
    {0x09FE, 0x09FE},
    // Gurmukhi
    {0x0A01, 0x0A03},
    {0x0A3C, 0x0A3C},
    {0x0A3E, 0x0A42},
    {0x0A47, 0x0A48},
    {0x0A4B, 0x0A4D},
    {0x0A51, 0x0A51},
    {0x0A70, 0x0A71},
    {0x0A75, 0x0A75},
    // Gujarati
    {0x0A81, 0x0A83},
    {0x0ABC, 0x0ABC},
    {0x0ABE, 0x0AC5},
    {0x0AC7, 0x0AC9},
    {0x0ACB, 0x0ACD},
    {0x0AE2, 0x0AE3},
    {0x0AFA, 0x0AFF},
    // Oriya
    {0x0B01, 0x0B03},
    {0x0B3C, 0x0B3C},
    {0x0B3E, 0x0B44},
    {0x0B47, 0x0B48},
    {0x0B4B, 0x0B4D},
    {0x0B55, 0x0B57},
    {0x0B62, 0x0B63},
    // Tamil
    {0x0B82, 0x0B82},
    {0x0BBE, 0x0BC2},
    {0x0BC6, 0x0BC8},
    {0x0BCA, 0x0BCD},
    {0x0BD7, 0x0BD7},
    // Telugu
    {0x0C00, 0x0C04},
    {0x0C3C, 0x0C3C},
    {0x0C3E, 0x0C44},
    {0x0C46, 0x0C48},
    {0x0C4A, 0x0C4D},
    {0x0C55, 0x0C56},
    {0x0C62, 0x0C63},
    // Kannada
    {0x0C81, 0x0C83},
    {0x0CBC, 0x0CBC},
    {0x0CBE, 0x0CC4},
    {0x0CC6, 0x0CC8},
    {0x0CCA, 0x0CCD},
    {0x0CD5, 0x0CD6},
    {0x0CE2, 0x0CE3},
    {0x0CF3, 0x0CF3},
    // Malayalam
    {0x0D00, 0x0D03},
    {0x0D3B, 0x0D3C},
    {0x0D3E, 0x0D44},
    {0x0D46, 0x0D48},
    {0x0D4A, 0x0D4D},
    {0x0D57, 0x0D57},
    {0x0D62, 0x0D63},
    // Sinhala
    {0x0D81, 0x0D83},
    {0x0DCA, 0x0DCA},
    {0x0DCF, 0x0DD4},
    {0x0DD6, 0x0DD6},
    {0x0DD8, 0x0DDF},
    {0x0DF2, 0x0DF3},
    // Thai
    {0x0E31, 0x0E31},
    {0x0E34, 0x0E3A},
    {0x0E47, 0x0E4E},
    // Lao
    {0x0EB1, 0x0EB1},
    {0x0EB4, 0x0EBC},
    {0x0EC8, 0x0ECE},
    // Myanmar
    {0x102B, 0x103E},
    {0x1056, 0x1059},
    {0x105E, 0x1060},
    {0x1062, 0x1064},
    {0x1067, 0x106D},
    {0x1071, 0x1074},
    {0x1082, 0x108D},
    {0x108F, 0x108F},
    {0x109A, 0x109D},
    // Khmer
    {0x17B4, 0x17D3},
    {0x17DD, 0x17DD},
    // Myanmar Extended-B
    {0xA9E5, 0xA9E5},
    // Myanmar Extended-A
    {0xAA7B, 0xAA7D},
};

constexpr bool isDependentSign(const uint32_t cp) {
  if (cp < FIRST_CODEPOINT || cp > LAST_CODEPOINT) return false;
  size_t lo = 0;
  size_t hi = sizeof(DEPENDENT_SIGNS) / sizeof(DEPENDENT_SIGNS[0]);
  while (lo < hi) {
    const size_t mid = (lo + hi) / 2;
    if (cp < DEPENDENT_SIGNS[mid].first) {
      hi = mid;
    } else if (cp > DEPENDENT_SIGNS[mid].last) {
      lo = mid + 1;
    } else {
      return true;
    }
  }
  return false;
}

// Thai and Lao write these vowels before the consonant they follow in speech.
constexpr bool isLeadingVowel(const uint32_t cp) {
  return (cp >= 0x0E40 && cp <= 0x0E44) || (cp >= 0x0EC0 && cp <= 0x0EC4);
}

// Thai and Lao letters that close the cluster before them: the spacing
// vowels SARA A, SARA AA, SARA AM (which the shaper splits into a mark on
// that cluster) and LAKKHANGYAO, and the repetition and abbreviation signs.
constexpr bool attachesToPreviousCluster(const uint32_t cp) {
  if (cp < 0x0E00 || cp > 0x0EFF) return false;
  const uint32_t thai = cp & ~0x0080u;  // Lao is Thai + 0x80
  return thai == 0x0E30 || thai == 0x0E32 || thai == 0x0E33 || thai == 0x0E45 || thai == 0x0E46 || thai == 0x0E2F;
}

// False when a line break between `prev` and `cur` would split a syllable
// or cluster: before a dependent sign, after a virama or dot reph, at a
// joiner inside shaped text (after a letter it steers, or before the
// consonant a ZWJ binds), or in Thai and Lao after a leading vowel or before
// a letter that closes a cluster.
// Each half of a split syllable would shape on its own. Joiners in other
// text, such as Persian ZWNJ or emoji ZWJ sequences, never block a break.
constexpr bool syllableBreakAllowed(const uint32_t prev, const uint32_t cur) {
  if (isDependentSign(cur) || isVirama(prev) || prev == MALAYALAM_DOT_REPH) return false;
  if (isLeadingVowel(prev) || attachesToPreviousCluster(cur)) return false;
  if ((cur == ZWNJ || cur == ZWJ) && scriptOf(prev) != nullptr) return false;
  return !(prev == ZWJ && scriptOf(cur) != nullptr);
}

}  // namespace indic
