#include "SoutheastAsianBreaks.h"

#include <IndicScripts.h>
#include <Utf8.h>

namespace SoutheastAsianBreaks {

namespace {

using Cursor = const unsigned char*;

// One cluster: codepoints no syllable break may separate.
struct Cluster {
  size_t start = 0;  // byte offset in the text
  const indic::ScriptInfo* script = nullptr;
  uint32_t base = 0;       // first codepoint; for Lao, its Thai counterpart
  bool letter = false;     // starts with a letter (not a digit, sign or punctuation)
  bool vowel = false;      // carries a vowel (Thai, Lao, Khmer)
  bool leading = false;    // starts with a Thai or Lao leading vowel
  bool closed = false;     // its vowel ends the syllable: no final consonant follows
  bool finalMark = false;  // marked as closing a syllable (Thai, Lao, Khmer) or killed (Myanmar)
  bool maiHan = false;     // Thai MAI HAN-AKAT or Lao MAI KON: ัว / ົວ spell a vowel with WO
  bool saraIi = false;     // Thai SARA II or SARA UEE: เ-ีย spells a vowel with YO
  uint8_t coengs = 0;      // Khmer: coeng subscripts in the cluster
  uint32_t subscript = 0;  // Khmer: the consonant after the first coeng
};

bool isSoutheastAsian(const indic::ScriptInfo* script) { return script != nullptr && script->spaceless; }

// --- Thai and Lao (Lao is Thai + 0x80) -----------------------------------

constexpr uint32_t THAI_YO = 0x0E22, THAI_WO = 0x0E27, THAI_O = 0x0E2D;

uint32_t thaiEquivalent(const indic::ScriptInfo& script, const uint32_t cp) {
  return indic::indexOf(script) == indic::LAO ? cp - 0x80 : cp;
}

// Consonants, and Lao's semivowel NYO, HO NO, HO MO, KHMU GO and KHMU NYO,
// which have no Thai counterpart.
bool isThaiLetter(const uint32_t t) {
  return (t >= 0x0E01 && t <= 0x0E2E) || t == 0x0E3D || (t >= 0x0E5C && t <= 0x0E5F);
}

bool isThaiVowel(const uint32_t t) {
  return t == 0x0E24 || t == 0x0E26 ||                                  // RU and LU, letters that are vowels
         t == 0x0E30 || t == 0x0E31 || (t >= 0x0E32 && t <= 0x0E39) ||  // following and above/below vowels
         (t >= 0x0E40 && t <= 0x0E45) || t == 0x0E47 || t == 0x0E4D ||  // leading vowels, lakkhangyao,
                                                                        // maitaikhu, nikhahit
         t == 0x0E3B;                                                   // Lao mai kon (0EBB)
}

// SARA A and SARA AM end a syllable, and so does SARA AI MAIMUAN.
bool isThaiClosing(const uint32_t t) { return t == 0x0E30 || t == 0x0E33 || t == 0x0E43; }

// Thanthakhat (Lao cancellation mark) silences the consonant it sits on;
// yamakkan marks a consonant that closes a syllable.
bool isThaiFinalMark(const uint32_t t) { return t == 0x0E4C || t == 0x0E4E; }

// --- Khmer ----------------------------------------------------------------

bool isKhmerLetter(const uint32_t cp) { return (cp >= 0x1780 && cp <= 0x17B3) || cp == 0x17DC; }

bool isKhmerVowel(const uint32_t cp) {
  return (cp >= 0x17A3 && cp <= 0x17B3) ||  // independent vowels
         (cp >= 0x17B6 && cp <= 0x17C8);    // dependent vowels, nikahit, reahmuk, yuukaleapintu
}

// Nikahit, reahmuk and yuukaleapintu end the syllable they sound in.
bool isKhmerClosing(const uint32_t cp) { return cp >= 0x17C6 && cp <= 0x17C8; }

// Bantoc, toandakhiat and viriam close a syllable on the consonant they mark.
bool isKhmerFinalMark(const uint32_t cp) { return cp == 0x17CB || cp == 0x17CD || cp == 0x17D1; }

// --- Myanmar --------------------------------------------------------------

// Letters, and the abbreviation signs that stand for whole words (၌ ၍ ၎ ၏).
// Digits, punctuation and the reduplication marks stay with what they follow.
bool isMyanmarLetter(const uint32_t cp) {
  const bool notLetter = (cp >= 0x1040 && cp <= 0x104B) || (cp >= 0x1090 && cp <= 0x1099) || cp == 0x109E ||
                         cp == 0x109F || (cp >= 0xA9F0 && cp <= 0xA9F9) || cp == 0xA9E6 || cp == 0xAA70;
  return !notLetter && !indic::isDependentSign(cp);
}

// Asat and the stacker kill the consonant they follow (past medial Ya or
// Ha), so it closes the syllable before it. A dot below there comes before
// that asat (င့်: normalization orders it first), so it marks one too.
bool isMyanmarKiller(const uint32_t cp) { return cp == 0x1037 || cp == 0x1039 || cp == 0x103A; }

// Reads the cluster starting at `p`; returns its end.
Cursor readCluster(Cursor p, const Cursor end, const Cursor base, Cluster& c) {
  c = Cluster{};
  c.start = static_cast<size_t>(p - base);
  uint32_t prev = utf8NextCodepoint(&p);
  c.script = indic::scriptOf(prev);
  const indic::ScriptInfo* script = c.script;
  const size_t index = script ? indic::indexOf(*script) : 0;
  const bool thaiLao = script != nullptr && (index == indic::THAI || index == indic::LAO);
  const bool myanmar = script != nullptr && index == indic::MYANMAR;
  const bool khmer = script != nullptr && index == indic::KHMER;
  c.base = thaiLao ? thaiEquivalent(*script, prev) : prev;
  const auto note = [&](const uint32_t cp) {
    if (thaiLao) {
      const uint32_t t = thaiEquivalent(*script, cp);
      c.vowel = c.vowel || isThaiVowel(t);
      c.closed = c.closed || isThaiClosing(t);
      c.finalMark = c.finalMark || isThaiFinalMark(t);
      c.maiHan = c.maiHan || t == 0x0E31 || t == 0x0E3B;
      c.saraIi = c.saraIi || t == 0x0E35 || t == 0x0E37;
    } else if (khmer) {
      c.vowel = c.vowel || isKhmerVowel(cp);
      c.closed = c.closed || isKhmerClosing(cp);
      c.finalMark = c.finalMark || isKhmerFinalMark(cp);
    }
  };
  if (thaiLao) {
    c.leading = c.base >= 0x0E40 && c.base <= 0x0E44;
    c.letter = isThaiLetter(c.base) || c.leading;
  } else if (khmer) {
    c.letter = isKhmerLetter(prev);
  } else if (myanmar) {
    c.letter = isMyanmarLetter(prev);
  }
  note(prev);
  // Myanmar: the codepoint after the base, past medial Ya and Ha.
  bool afterMedials = true;
  while (p < end && *p) {
    Cursor q = p;
    const uint32_t cur = utf8NextCodepoint(&q);
    if (indic::syllableBreakAllowed(prev, cur)) break;
    note(cur);
    if (khmer && prev == 0x17D2) {
      if (c.coengs == 0) c.subscript = cur;
      c.coengs++;
    }
    if (myanmar && afterMedials) {
      if (isMyanmarKiller(cur)) {
        c.finalMark = true;
        afterMedials = false;
      } else if (cur != 0x103B && cur != 0x103E) {
        afterMedials = false;
      }
    }
    prev = cur;
    p = q;
  }
  return p;
}

// What a Thai, Lao or Khmer cluster is to its syllable.
enum class Role : uint8_t { Start, Onset, Vowel, Final, Other };

bool isThaiLao(const Cluster& c) {
  return c.script != nullptr && (indic::indexOf(*c.script) == indic::THAI || indic::indexOf(*c.script) == indic::LAO);
}

// A bare O, or a YO or WO after the vowel signs they complete, spells the
// vowel of the syllable already open: -อ, เ-ีย, -ัว, and -ว- between two
// consonants (ด้วย, สวน). Lao: -ອ, -ຽ-, -ົວ, -ວ-. Lao writes the open ia
// with NYO, which has no Thai YO counterpart here.
bool spellsVowel(const Cluster& cur, const Cluster& prev, const Cluster& next, const bool hasNext, const Role role) {
  if (!isThaiLao(cur) || cur.vowel) return false;
  if (cur.base == THAI_O || cur.base == 0x0E3D) return role == Role::Onset || role == Role::Vowel;
  if (cur.base == THAI_WO && role == Role::Onset) {
    return hasNext && next.script == cur.script && next.letter && !next.vowel && !next.leading;
  }
  if (role != Role::Vowel) return false;
  return (cur.base == THAI_WO && prev.maiHan) || (cur.base == THAI_YO && prev.leading && prev.saraIi);
}

// Whether a bare consonant opens a syllable: the cluster after it carries
// the syllable's vowel (or is the O that spells it).
bool opensSyllable(const Cluster& cur, const Cluster& next, const bool hasNext) {
  if (!hasNext || next.script != cur.script || !next.letter || next.leading) return false;
  return next.vowel || (isThaiLao(next) && next.base == THAI_O);
}

// A bare Khmer consonant with one subscript before a vowel is an onset
// cluster (នៃ|ប្រទេស). A doubled letter (មិត្ត), the silent subscript YO
// (ពេទ្យ) or a longer stack belongs to the syllable before it.
bool khmerOnsetCluster(const Cluster& cur, const Cluster& next, const bool hasNext) {
  return cur.coengs == 1 && cur.subscript != cur.base && cur.subscript != 0x1799 && opensSyllable(cur, next, hasNext);
}

// Calls `onBreak(ctx, offset)` for each break between syllables in `text`.
void forEachBreak(const std::string_view text, void (*onBreak)(void* ctx, size_t offset), void* ctx) {
  const auto* base = reinterpret_cast<Cursor>(text.data());
  const Cursor end = base + text.size();
  Cluster prev, cur, next;
  Cursor p = base;
  if (p >= end) return;
  p = readCluster(p, end, base, cur);
  bool hasNext = p < end && *p;
  if (hasNext) p = readCluster(p, end, base, next);
  Role role = Role::Start;
  bool first = true;
  while (true) {
    // The role of `cur`, and whether a break falls before it.
    bool breakBefore = false;
    const bool runStart = first || prev.script != cur.script;  // a new run of one script
    if (runStart) role = Role::Start;
    if (!isSoutheastAsian(cur.script)) {
      role = Role::Start;
    } else if (indic::indexOf(*cur.script) == indic::MYANMAR) {
      breakBefore = !runStart && cur.letter && !cur.finalMark;
      role = cur.letter ? Role::Onset : Role::Other;
    } else if (!cur.letter) {
      role = Role::Other;  // digits, signs and punctuation stay with what they follow
    } else if (cur.finalMark) {
      role = Role::Final;
    } else if (cur.leading) {
      breakBefore = role != Role::Start;
      role = cur.closed ? Role::Final : Role::Vowel;
    } else if (cur.vowel) {
      breakBefore = role == Role::Vowel || role == Role::Final || role == Role::Other;
      role = cur.closed ? Role::Final : Role::Vowel;
    } else if (spellsVowel(cur, prev, next, hasNext, role)) {
      role = Role::Vowel;
    } else if (khmerOnsetCluster(cur, next, hasNext)) {
      breakBefore = role == Role::Vowel || role == Role::Final || role == Role::Other;
      role = Role::Onset;
    } else if (role == Role::Vowel || role == Role::Onset) {
      role = Role::Final;  // a bare consonant closes the open syllable
    } else if (role == Role::Final) {
      // After a closed syllable a bare consonant opens the next one when a
      // vowel follows it; otherwise it is a second final (or a cluster that
      // cannot be told apart from one).
      breakBefore = opensSyllable(cur, next, hasNext);
      role = breakBefore ? Role::Onset : Role::Final;
    } else {
      breakBefore = role == Role::Other;
      role = Role::Onset;
    }
    if (breakBefore) onBreak(ctx, cur.start);
    if (!hasNext) return;
    prev = cur;
    cur = next;
    first = false;
    hasNext = p < end && *p;
    if (hasNext) p = readCluster(p, end, base, next);
  }
}

}  // namespace

bool contains(const std::string_view text) {
  // Thai and Lao E0 B8-BB, Myanmar E1 80-82 and EA A7/A9 A0-BF, Khmer E1 9E-9F.
  const auto* p = reinterpret_cast<Cursor>(text.data());
  const Cursor end = p + text.size();
  for (; p + 2 < end; ++p) {
    if ((p[0] == 0xE0 && p[1] >= 0xB8 && p[1] <= 0xBB) ||
        (p[0] == 0xE1 &&
         (p[1] == 0x80 || p[1] == 0x81 || (p[1] == 0x82 && p[2] <= 0x9F) || p[1] == 0x9E || p[1] == 0x9F)) ||
        (p[0] == 0xEA && (p[1] == 0xA7 || p[1] == 0xA9) && p[2] >= 0xA0)) {
      return true;
    }
  }
  return false;
}

std::vector<size_t> breakByteOffsets(const std::string_view text) {
  std::vector<size_t> offsets;
  if (!contains(text)) return offsets;
  offsets.reserve(text.size() / 3);  // at most one break per 3-byte codepoint
  forEachBreak(
      text, [](void* ctx, const size_t offset) { static_cast<std::vector<size_t>*>(ctx)->push_back(offset); },
      &offsets);
  return offsets;
}

size_t lastBreakByteOffset(const std::string_view text) {
  size_t last = 0;
  if (contains(text)) {
    forEachBreak(text, [](void* ctx, const size_t offset) { *static_cast<size_t*>(ctx) = offset; }, &last);
  }
  return last;
}

std::vector<size_t> clusterByteOffsets(const std::string_view text) {
  std::vector<size_t> offsets;
  if (!contains(text)) return offsets;
  offsets.reserve(text.size() / 3);
  const auto* base = reinterpret_cast<Cursor>(text.data());
  const Cursor end = base + text.size();
  Cluster prev, cur;
  Cursor p = readCluster(base, end, base, prev);
  while (p < end && *p) {
    p = readCluster(p, end, base, cur);
    if (isSoutheastAsian(cur.script) && prev.script == cur.script && cur.letter) offsets.push_back(cur.start);
    prev = cur;
  }
  return offsets;
}

}  // namespace SoutheastAsianBreaks
