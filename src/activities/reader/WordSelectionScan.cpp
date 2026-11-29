#include "WordSelectionScan.h"

#include <Arduino.h>
#include <CounterReading.h>
#include <DictIndex.h>
#include <GfxRenderer.h>
#include <HalStorage.h>
#include <Logging.h>
#include <Memory.h>
#include <Utf8.h>
#include <WordLookup.h>

#include <algorithm>
#include <cstring>
#include <iterator>
#include <numeric>

#include "Epub/Kinsoku.h"
#include "Epub/Page.h"
#include "VerticalClipCells.h"
#include "util/CjkScript.h"

namespace {

size_t utf8Len(const unsigned char lead) {
  return lead < 0x80 ? 1 : (lead & 0xE0) == 0xC0 ? 2 : (lead & 0xF0) == 0xE0 ? 3 : 4;
}

// First codepoint of a UTF-8 string (0 when empty or truncated).
uint32_t decodeFirst(const std::string_view s) {
  if (s.empty()) return 0;
  const auto c0 = static_cast<unsigned char>(s[0]);
  const size_t len = utf8Len(c0);
  if (s.size() < len) return 0;
  if (len == 1) return c0;
  const uint32_t lead = c0 & (len == 2 ? 0x1Fu : len == 3 ? 0x0Fu : 0x07u);
  return std::accumulate(
      s.begin() + 1, s.begin() + static_cast<std::ptrdiff_t>(len), lead,
      [](const uint32_t cp, const char c) { return (cp << 6) | (static_cast<unsigned char>(c) & 0x3Fu); });
}
// Bare vector growth (reserve()/push_back() past capacity) calls operator new, which aborts the
// whole device on OOM under -fno-exceptions instead of returning nullptr (see CLAUDE.md). Word
// Lookup can be opened right after a heap-starved chapter build (a furigana-dense CJK page can
// leave the heap down to ~15-20KB, confirmed on a real device: an unguarded reserve() here
// aborted with exactly that heap profile). Same doubling-then-linear-fallback guard as
// VerticalParsedText.cpp's pushGlyph()/canPushStreamChar() -- a dropped glyph here just means one
// character isn't selectable for lookup, a far better failure mode than crashing the reader.
constexpr uint32_t SMALL_ALLOC_MARGIN = 16 * 1024;
constexpr size_t LINEAR_GROWTH_STEP = 32;

// Headroom to leave behind an allocation of `bytes`, so serving it never consumes the last usable
// block. Scaled, not fixed: a flat 16KB reserve added to a 640-byte vector growth refused every
// growth below ~16.4KB maxAlloc, which left the scan with zero glyphs and an empty lookup panel
// (observed on device at maxAlloc=16372). Doubling a small request costs nothing and still refuses
// when the heap is genuinely gone; large requests keep the original 16KB reserve.
bool fitsWithMargin(const size_t bytes) {
  const size_t margin = bytes < SMALL_ALLOC_MARGIN ? bytes : SMALL_ALLOC_MARGIN;
  return ESP.getMaxAllocHeap() >= bytes + margin;
}
}  // namespace

// Returns true for any character that could be part of a Japanese word.
// Punctuation, whitespace, and formatting marks are excluded.
// No hiragana skip list — filtering happens at the output stage instead,
// so multi-char words starting with particles (から, ところ) are found.
bool WordSelectionScan::isLookupableChar(uint32_t cp) {
  if (cp < 0x30) return false;
  if (Kinsoku::needsVerticalRotation(cp)) return false;
  if (Kinsoku::verticalShiftType(cp) != 0) return false;
  // Small kana (っゃゅょ) are valid word characters — don't filter them.
  // They have special vertical positioning but are part of words like どっさり, ちゃん.
  if (cp == 0xFE45 || cp == 0xFE46) return false;
  if (cp == 0x30FC) return false;
  if (cp == 0x30FB) return false;
  if (cp >= 0xFE30 && cp <= 0xFE4F) return false;  // vertical presentation forms (﹁﹂ etc.)
  if (cp == 0x2026 || cp == 0x2025) return false;
  // cppcheck-suppress knownConditionTrueFalse ; kept explicit in case the early return above moves
  if (cp >= '0' && cp <= '9') return false;
  if (cp >= 0xFF10 && cp <= 0xFF19) return false;
  if (cp >= 0x3040 && cp <= 0x309F) return true;  // Hiragana
  if (cp >= 0x30A0 && cp <= 0x30FF) return true;  // Katakana
  if (cjk::isHan(cp)) return true;
  return cp >= 0x80;
}

bool WordSelectionScan::isKatakana(uint32_t cp) {
  return (cp >= 0x30A0 && cp <= 0x30FF) || cp == 0x30FC || (Kinsoku::isSmallKana(cp) && cp >= 0x30A0);
}

bool WordSelectionScan::isCJK(uint32_t cp) { return cjk::isHan(cp); }

bool WordSelectionScan::isDigitCp(uint32_t cp) { return (cp >= '0' && cp <= '9') || (cp >= 0xFF10 && cp <= 0xFF19); }

size_t WordSelectionScan::katakanaNameRunBeforeHonorific(const std::string& text) {
  // Decode the leading codepoints (a name+honorific never needs more than kMaxLookupChars).
  uint32_t cps[kMaxLookupChars];
  size_t n = 0;
  for (size_t b = 0; b < text.size() && n < kMaxLookupChars;) {
    const auto c = static_cast<unsigned char>(text[b]);
    if (c < 0x80) {
      cps[n++] = c;
      b += 1;
    } else if ((c & 0xE0) == 0xC0 && b + 1 < text.size()) {
      cps[n++] = ((c & 0x1F) << 6) | (static_cast<unsigned char>(text[b + 1]) & 0x3F);
      b += 2;
    } else if ((c & 0xF0) == 0xE0 && b + 2 < text.size()) {
      cps[n++] = ((c & 0x0F) << 12) | ((static_cast<unsigned char>(text[b + 1]) & 0x3F) << 6) |
                 (static_cast<unsigned char>(text[b + 2]) & 0x3F);
      b += 3;
    } else {
      break;
    }
  }

  // Leading katakana run (>=2 chars). Long-vowel ー is katakana here (ムーミン), 中黒 ・ is not.
  size_t run = 0;
  while (run < n && isKatakana(cps[run]) && cps[run] != 0x30FB) run++;
  if (run < 2) return 0;

  // Honorific immediately after the run.
  const auto at = [&](size_t idx) -> uint32_t { return idx < n ? cps[idx] : 0; };
  const size_t k = run;
  const bool honorific = (at(k) == 0x3055 && (at(k + 1) == 0x3093 || at(k + 1) == 0x307E)) ||  // さん / さま
                         (at(k) == 0x304F && at(k + 1) == 0x3093) ||                           // くん
                         (at(k) == 0x3061 && at(k + 1) == 0x3083 && at(k + 2) == 0x3093) ||    // ちゃん
                         at(k) == 0x69D8 || at(k) == 0x6C0F;                                   // 様 / 氏
  return honorific ? run : 0;
}

bool WordSelectionScan::stripTrailingParticle(const std::string& text, WordLookupResult& result,
                                              const bool needDefinition) {
  if (result.matchLength == 0) return false;
  size_t pos = 0, lastStart = 0;
  uint32_t lastCp = 0, prevCp = 0;
  int chars = 0;
  while (pos < result.matchLength && pos < text.size()) {
    prevCp = lastCp;
    lastStart = pos;
    auto c = static_cast<unsigned char>(text[pos]);
    if (c < 0x80) {
      lastCp = c;
      pos += 1;
    } else if ((c & 0xE0) == 0xC0) {
      lastCp = ((c & 0x1F) << 6) | (static_cast<unsigned char>(text[pos + 1]) & 0x3F);
      pos += 2;
    } else if ((c & 0xF0) == 0xE0) {
      lastCp = ((c & 0x0F) << 12) | ((static_cast<unsigned char>(text[pos + 1]) & 0x3F) << 6) |
               (static_cast<unsigned char>(text[pos + 2]) & 0x3F);
      pos += 3;
    } else {
      lastCp = 0;
      pos += 4;
    }
    chars++;
  }
  if (chars < 2) return false;

  // Trailing case/possessive particles: の は が を に へ も と
  const bool isParticle = lastCp == 0x306E || lastCp == 0x306F || lastCp == 0x304C || lastCp == 0x3092 ||
                          lastCp == 0x306B || lastCp == 0x3078 || lastCp == 0x3082 || lastCp == 0x3068;
  if (!isParticle) return false;
  // Only strip a trailing particle when the preceding char is a kanji (東の→東,
  // 私は→私). Kana stems are ambiguous — ちょっと's と is part of the word, not a
  // particle — so never strip after kana.
  if (!isCJK(prevCp)) return false;
  std::string stem = text.substr(0, lastStart);
  WordLookupResult sr;
  if (!WordLookup::lookup(stem, 0, sr, needDefinition) || sr.matchLength != stem.size()) return false;
  // An adverb the dictionary lists with its に (急に, 特に) keeps it when it is at least as common
  // as the bare word; 時に and 次に are rarer than 時 and 次, so その時に stays 時 + に. Only に:
  // 今日は and 彼の are headwords too, but in running text they are 今日 and 彼 before a particle.
  if (lastCp == 0x306B && !result.deinflected && result.entry.sourceDict == DictIndex::DICT_JMDICT &&
      result.entry.priority >= sr.entry.priority) {
    return false;
  }
  result = std::move(sr);
  return true;
}

bool WordSelectionScan::isCaseParticle(const uint32_t cp) {
  return cp == 0x306B || cp == 0x306E || cp == 0x3068 || cp == 0x304C || cp == 0x306F || cp == 0x3092 || cp == 0x3082 ||
         cp == 0x3067 || cp == 0x3078 || cp == 0x3084 || cp == 0x304B || cp == 0x306A || cp == 0x3093;
}

void WordSelectionScan::encodeUtf8(uint32_t cp, std::string& out) {
  if (cp < 0x80) {
    out.push_back(static_cast<char>(cp));
  } else if (cp < 0x800) {
    out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else if (cp < 0x10000) {
    out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else {
    out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  }
}

void WordSelectionScan::reserveGlyphsSafe(std::vector<GlyphRef>& vec, size_t count) {
  if (count <= vec.capacity()) return;
  const size_t requestBytes = count * sizeof(GlyphRef);
  if (!fitsWithMargin(requestBytes)) {
    LOG_ERR("WLKP", "Skipping glyph reserve (%u bytes doesn't fit, free=%u); growing incrementally",
            static_cast<unsigned>(requestBytes), ESP.getMaxAllocHeap());
    return;
  }
  vec.reserve(count);
}

bool WordSelectionScan::pushGlyphSafe(std::vector<GlyphRef>& vec, const GlyphRef& g) {
  if (vec.size() < vec.capacity()) {
    vec.push_back(g);
    return true;
  }
  const size_t doubledCapacity = vec.capacity() == 0 ? 8 : vec.capacity() * 2;
  const size_t doubledBytes = doubledCapacity * sizeof(GlyphRef);
  if (fitsWithMargin(doubledBytes)) {
    vec.reserve(doubledCapacity);
    vec.push_back(g);
    return true;
  }
  const size_t linearCapacity = vec.capacity() + LINEAR_GROWTH_STEP;
  const size_t linearBytes = linearCapacity * sizeof(GlyphRef);
  if (fitsWithMargin(linearBytes)) {
    vec.reserve(linearCapacity);
    vec.push_back(g);
    return true;
  }
  LOG_ERR("WLKP", "Low heap (%u bytes, need ~%u); dropping glyph", ESP.getMaxAllocHeap(),
          static_cast<unsigned>(linearBytes));
  return false;
}

// The page's furigana is short and sparse (a few dozen strings on a dense page); past the index
// space, or when the heap is tight, a glyph simply keeps no furigana and lookup ranks as before.
uint16_t WordSelectionScan::keepRuby(const std::string& ruby) {
  if (ruby.empty() || ruby.size() > kMaxRubyBytes || rubies_.size() >= kRubyCovered) return kNoRuby;
  // The grown vector and the copy coexist: budget both, then grow before copying.
  const size_t newCapacity = rubies_.size() < rubies_.capacity() ? rubies_.capacity() : rubies_.capacity() * 2 + 8;
  const size_t growBytes = newCapacity == rubies_.capacity() ? 0 : newCapacity * sizeof(std::string);
  if (!fitsWithMargin(growBytes + ruby.size() + 1)) return kNoRuby;
  rubies_.reserve(newCapacity);
  rubies_.push_back(ruby);
  return static_cast<uint16_t>(rubies_.size() - 1);
}

void WordSelectionScan::reset() {
  allGlyphs.clear();
  rubies_.clear();
  selectableGlyphs.clear();
  selectToAllIdx.clear();
  // Chinese and Cantonese both segment whole runs; Japanese keeps the deinflecting greedy scan.
  chineseMode_ =
      std::strcmp(DictIndex::languageFolder(), "zh") == 0 || std::strcmp(DictIndex::languageFolder(), "yue") == 0;
  phase = Phase::Scan;
  scanPos = 0;
  recordFrom = 0;
  scannedBits.clear();
  skipUntil = 0;
  scanTruncated = false;
  restoredCursorIndex = kNoRestoredCursor;
  contextStart = 0;
}

void WordSelectionScan::restartStepScan() {
  // Keep allGlyphs -- only the step-scan state is rewound. selectableGlyphs/selectToAllIdx are
  // rebuilt from scratch by the re-walk (they must stay in lockstep, so both clear together).
  selectableGlyphs.clear();
  selectToAllIdx.clear();
  phase = Phase::Scan;
  scanPos = 0;
  recordFrom = 0;
  // Every cell is unsegmented again: the re-walk rebuilds selectableGlyphs from scratch.
  std::fill(scannedBits.begin(), scannedBits.end(), 0);
  markContextScanned();
  skipUntil = 0;
  scanTruncated = false;
  restoredCursorIndex = kNoRestoredCursor;
}

void WordSelectionScan::initFromVerticalPage(const VerticalPage& page, const int cellPx) {
  reset();
  reserveGlyphsSafe(allGlyphs, page.glyphs.size());
  std::vector<int> columnX;
  verticalColumnXs(page, columnX);
  for (size_t i = 0; i < page.glyphs.size(); i++) {
    const auto& g = page.glyphs[i];
    const bool run = g.renderKind == VerticalGlyph::RotatedRun || g.renderKind == VerticalGlyph::UprightRun;
    // A number set as one upright or sideways run (21, 1582, 5km) is split back into its characters,
    // all in the run's cell, so it reads as digits plus counter. Other runs are not lookup text.
    const std::string& runText = page.glyphTextStr(g);
    const bool numberRun = run && !runText.empty() && isDigitCp(decodeFirst(runText));
    if (g.renderKind == VerticalGlyph::RotatedRun && !numberRun) continue;
    if (VerticalParsedText::isImageMarker(g.codepoint)) continue;  // an inline image, not text
    const int x = g.column < columnX.size() && columnX[g.column] >= 0 ? columnX[g.column] : g.x;
    const int y = std::max(0, verticalCellTop(page, i, cellPx));
    GlyphRef ref{static_cast<uint16_t>(x), static_cast<uint16_t>(y), g.column, g.row, g.codepoint, g.paragraphIndex, 0};
    ref.width = static_cast<uint8_t>(std::min(255, glyphCellPx(g, cellPx)));
    if (!run && g.textId != VerticalGlyph::NO_TEXT) {
      ref.ruby = keepRuby(page.glyphTextStr(g));
    } else if (!run && ((g.style & EpdFontFamily::RUBY_CONTINUE) ||
                        (i + 1 < page.glyphs.size() && (page.glyphs[i + 1].style & EpdFontFamily::RUBY_CONTINUE)))) {
      ref.ruby = kRubyCovered;  // a group glyph whose share of the reading is empty (百 of 百舌鳥/もず)
    }
    bool pushed = true;
    if (numberRun) {
      // A sideways run spans down to the next cell in its column; its characters are spread over
      // that extent so the highlight and the touch targets cover the whole run. An upright run
      // stays in one cell.
      size_t chars = 0;
      for (size_t b = 0; b < runText.size(); b += utf8Len(static_cast<unsigned char>(runText[b]))) chars++;
      int spread = 0;
      if (g.renderKind == VerticalGlyph::RotatedRun && chars > 1 && i + 1 < page.glyphs.size() &&
          page.glyphs[i + 1].column == g.column) {
        spread = std::max(0, verticalCellTop(page, i + 1, cellPx) - y - glyphCellPx(g, cellPx));
      }
      size_t k = 0;
      for (size_t b = 0; b < runText.size() && pushed; k++) {
        ref.codepoint = decodeFirst(std::string_view(runText).substr(b));
        ref.y = static_cast<uint16_t>(y + (chars > 1 ? spread * static_cast<int>(k) / static_cast<int>(chars - 1) : 0));
        b += utf8Len(static_cast<unsigned char>(runText[b]));
        pushed = pushGlyphSafe(allGlyphs, ref);
      }
    } else {
      pushed = pushGlyphSafe(allGlyphs, ref);
    }
    if (!pushed) {
      scanTruncated = true;
      break;
    }
  }
  // No upfront reserve for selectableGlyphs: only ~5% of positions become selectable, so
  // reserving allGlyphs.size() entries pinned ~15KB for a dense page across the whole lookup
  // lifetime -- exactly the margin the font decompressor needed while rendering definitions
  // (confirmed crash_report: FDC 16KB temp buffers failing). pushGlyphSafe grows the vector
  // with guarded doubling instead.
  contextStart = allGlyphs.size();
  allocScannedBits();
}

void WordSelectionScan::appendLookupContext(const std::string& utf8, const uint32_t paragraphIndex) {
  const bool hadBits = !scannedBits.empty();
  contextStart = allGlyphs.size();
  int added = 0;
  for (size_t i = 0; i < utf8.size() && added < kLookupContextChars;) {
    const auto lead = static_cast<unsigned char>(utf8[i]);
    size_t len = 1;
    uint32_t cp = lead;
    if ((lead & 0xE0) == 0xC0) {
      len = 2;
      cp = lead & 0x1F;
    } else if ((lead & 0xF0) == 0xE0) {
      len = 3;
      cp = lead & 0x0F;
    } else if ((lead & 0xF8) == 0xF0) {
      len = 4;
      cp = lead & 0x07;
    }
    if (i + len > utf8.size()) break;  // truncated trailing sequence
    for (size_t k = 1; k < len; k++) cp = (cp << 6) | (static_cast<unsigned char>(utf8[i + k]) & 0x3F);
    // Zero position: these are never drawn and never selectable, so there is nothing to place --
    // every consumer of a glyph's geometry stops at onPageGlyphCount().
    // NOT scanTruncated on failure: the context is optional and the on-page glyph stream is
    // intact, so the scan result is still complete and still worth caching.
    if (!pushGlyphSafe(allGlyphs, GlyphRef{0, 0, 0, 0, cp, paragraphIndex, 0})) break;
    i += len;
    added++;
  }
  if (allGlyphs.size() == contextStart) return;  // nothing appended: leave the bitmap alone
  // The bitmap is sized from allGlyphs, so it has to be re-sized to cover the appended cells even
  // though the walk never records them -- isGlyphMapped() is consulted by index.
  allocScannedBits();
  if (hadBits && scannedBits.empty()) {
    // The longer bitmap did not fit. It is worth more than the optional context -- without it the
    // walk drops to a strictly sequential pass and select mode loses its column jumps -- so drop
    // the context and go back to the size that already fitted.
    allGlyphs.resize(contextStart);
    allocScannedBits();
    return;
  }
  markContextScanned();
}

namespace {
// Bytes of the UTF-8 sequence starting at `lead`, clamped to what is left of the word.
size_t utf8SequenceLength(const unsigned char lead, const size_t remaining) {
  const size_t length = lead < 0x80 ? 1 : (lead & 0xE0) == 0xC0 ? 2 : (lead & 0xF0) == 0xE0 ? 3 : 4;
  return std::min(length, remaining);
}
}  // namespace

void WordSelectionScan::measurePage(const Page& page, const GfxRenderer& renderer, const int fontId,
                                    const bool suppressRuby, LineGeometry& out) {
  out.boxes.reset();
  out.count = 0;
  // Count first, so the table is one exact allocation rather than a vector doubling its way up.
  size_t total = 0;
  for (const auto& el : page.elements) {
    if (el->getTag() != TAG_PageLine) continue;
    const auto& line = static_cast<const PageLine&>(*el);
    if (!line.getBlock()) continue;
    const TextBlock& block = *line.getBlock();
    for (uint16_t wi = 0; wi < block.wordCount(); wi++) {
      const char* text = block.wordText(wi);
      const size_t length = block.wordTextLen(wi);
      for (size_t b = 0; b < length; b += utf8SequenceLength(static_cast<unsigned char>(text[b]), length - b)) total++;
    }
  }
  if (total == 0) return;
  auto boxes = makeUniqueNoThrow<GlyphBox[]>(total);
  if (!boxes) {
    LOG_ERR("WLS", "OOM: %u glyph boxes; word lookup opens without a page cursor", static_cast<unsigned>(total));
    return;
  }

  std::vector<TextBlock::WordPlacement> placements;  // reused line to line
  size_t at = 0;
  for (const auto& el : page.elements) {
    if (el->getTag() != TAG_PageLine) continue;
    const auto& line = static_cast<const PageLine&>(*el);
    if (!line.getBlock()) continue;
    const TextBlock& block = *line.getBlock();
    block.wordPlacements(renderer, fontId, line.xPos, line.yPos, suppressRuby, placements);
    for (uint16_t wi = 0; wi < block.wordCount(); wi++) {
      const char* text = block.wordText(wi);
      const size_t length = block.wordTextLen(wi);
      const bool placed = wi < placements.size();
      int penX = placed ? placements[wi].x : 0;
      for (size_t b = 0; b < length;) {
        const size_t seqLen = utf8SequenceLength(static_cast<unsigned char>(text[b]), length - b);
        // One glyph at a time, in the font and style the line was laid out with. Kerning is
        // left out: it only exists between Latin letters, which are never a lookup target here.
        char utf8[5] = {};
        memcpy(utf8, text + b, seqLen);
        const int advance = placed ? renderer.getRenderAdvanceX(placements[wi].fontId, utf8, block.wordStyle(wi)) +
                                         block.getBlockStyle().letterSpacing
                                   : 0;
        boxes[at++] = {static_cast<uint16_t>(std::max(0, penX)),
                       static_cast<uint16_t>(placed ? std::max<int>(0, placements[wi].y) : 0),
                       static_cast<uint8_t>(std::clamp(advance, 0, 255))};
        penX += advance;
        b += seqLen;
      }
    }
  }
  out.boxes = std::move(boxes);
  out.count = total;
}

void WordSelectionScan::initFromPage(const Page& page, const LineGeometry* geometry) {
  reset();
  if (geometry && !geometry->valid()) geometry = nullptr;
  size_t boxAt = 0;  // walks geometry->boxes in step with every codepoint of every word
  uint16_t lineIndex = 0;
  // Horizontal mode: flatten the page's lines into one continuous character
  // stream (single paragraph). Latin words keep their separating spaces; CJK
  // runs are concatenated directly so dictionary lookups see contiguous text.
  auto isAsciiWord = [](unsigned char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
  };
  uint32_t lastCp = 0;
  bool oom = false;
  bool joinToPrevious = false;  // previous line ended on a layout hyphen; see below
  for (const auto& el : page.elements) {
    if (oom) break;
    // Layout hyphenation only ever continues onto the IMMEDIATELY following text line, so
    // anything else in between (an image, a line with no block) disarms the join.
    if (el->getTag() != TAG_PageLine) {
      joinToPrevious = false;
      continue;
    }
    const auto& line = static_cast<const PageLine&>(*el);
    if (!line.getBlock()) {
      joinToPrevious = false;
      continue;
    }
    const TextBlock& block = *line.getBlock();
    bool lineHadWord = false;
    const uint16_t column = lineIndex++;
    for (uint16_t wi = 0; wi < block.wordCount(); wi++) {
      if (oom) break;
      // The arena stores words as NUL-terminated spans, not std::strings (upstream 1.5.0).
      // Braces, not parens: Arduino.h defines a function-like `word(...)` macro.
      std::string_view word{block.wordText(wi), block.wordTextLen(wi)};
      if (word.empty()) continue;
      lineHadWord = true;
      // A word broken by layout hyphenation ends the line with a hyphen the AUTHOR never wrote
      // ("Mu-" / "sik"), and the two halves reach the scan as separate words. Drop that hyphen and
      // suppress the space after it, so the lookup text reads "Musik" and the word resolves (#225).
      //
      // Only a LINE-FINAL hyphen qualifies, which is the strongest signal available here: the
      // layout's own continuation flag lives in ParsedText and does not survive into the page. A
      // real hyphen falling at a line end is therefore joined too. That is deliberate -- a wrong
      // join simply finds nothing, exactly as today, while the right one is the whole feature.
      const bool lineFinal = wi + 1 == block.wordCount();
      const bool joinHyphen = lineFinal && word.size() > 1 && word.back() == '-';
      const size_t boxAfterWord = boxAt + [&word] {
        size_t count = 0;
        for (size_t b = 0; b < word.size();
             b += utf8SequenceLength(static_cast<unsigned char>(word[b]), word.size() - b))
          count++;
        return count;
      }();
      if (joinHyphen) word.remove_suffix(1);
      // Insert a separating space only between two ASCII-word boundaries -- unless the previous
      // line ended mid-word, where a space is exactly what must not appear.
      if (!joinToPrevious && lastCp && isAsciiWord(static_cast<unsigned char>(lastCp)) &&
          isAsciiWord(static_cast<unsigned char>(word[0]))) {
        if (!pushGlyphSafe(allGlyphs, GlyphRef{0, 0, column, 0, ' ', 0, 0, 0})) {
          oom = true;
          break;
        }
      }
      joinToPrevious = joinHyphen;
      // A word's furigana goes on its first glyph; a group reading continues over later words.
      const auto& rubyTexts = block.getRubyTexts();
      uint16_t wordRuby = wi < rubyTexts.size() && !rubyTexts[wi].empty() ? keepRuby(rubyTexts[wi]) : kNoRuby;
      // The rest of an annotated word, and every word continuing a group reading, sit under it.
      uint16_t restRuby =
          wordRuby != kNoRuby || (block.wordStyle(wi) & EpdFontFamily::RUBY_CONTINUE) ? kRubyCovered : kNoRuby;
      if (block.wordStyle(wi) & EpdFontFamily::RUBY_CONTINUE) wordRuby = kRubyCovered;
      size_t b = 0;
      while (b < word.size()) {
        auto c0 = static_cast<unsigned char>(word[b]);
        uint32_t cp;
        if (c0 < 0x80) {
          cp = c0;
          b += 1;
        } else if ((c0 & 0xE0) == 0xC0) {
          cp = (c0 & 0x1F) << 6 | (static_cast<unsigned char>(word[b + 1]) & 0x3F);
          b += 2;
        } else if ((c0 & 0xF0) == 0xE0) {
          cp = (c0 & 0x0F) << 12 | (static_cast<unsigned char>(word[b + 1]) & 0x3F) << 6 |
               (static_cast<unsigned char>(word[b + 2]) & 0x3F);
          b += 3;
        } else {
          cp = (c0 & 0x07) << 18 | (static_cast<unsigned char>(word[b + 1]) & 0x3F) << 12 |
               (static_cast<unsigned char>(word[b + 2]) & 0x3F) << 6 | (static_cast<unsigned char>(word[b + 3]) & 0x3F);
          b += 4;
        }
        GlyphRef ref{0, 0, column, 0, cp, 0, 0, 0};
        ref.ruby = wordRuby;
        wordRuby = restRuby;
        if (geometry && boxAt < geometry->count) {
          const GlyphBox& box = geometry->boxes[boxAt];
          ref.x = box.x;
          ref.y = box.y;
          ref.row = box.x;
          ref.width = box.width;
        }
        boxAt++;
        if (!pushGlyphSafe(allGlyphs, ref)) {
          oom = true;
          break;
        }
        lastCp = cp;
      }
      boxAt = boxAfterWord;  // past a stripped hyphen, or the rest of a word a failed push cut short
    }
    // A line that emitted nothing (an empty block) is still a line in between: the pending join
    // cannot reach across it.
    if (!lineHadWord) joinToPrevious = false;
  }
  scanTruncated = oom;
  // No upfront reserve for selectableGlyphs: only ~5% of positions become selectable, so
  // reserving allGlyphs.size() entries pinned ~15KB for a dense page across the whole lookup
  // lifetime -- exactly the margin the font decompressor needed while rendering definitions
  // (confirmed crash_report: FDC 16KB temp buffers failing). pushGlyphSafe grows the vector
  // with guarded doubling instead.
  contextStart = allGlyphs.size();
  allocScannedBits();
}

void WordSelectionScan::initFromUtf8Text(const std::string& text) {
  reset();
  uint32_t paragraph = 0;
  size_t b = 0;
  while (b < text.size()) {
    auto c0 = static_cast<unsigned char>(text[b]);
    uint32_t cp;
    if (c0 < 0x80) {
      cp = c0;
      b += 1;
    } else if ((c0 & 0xE0) == 0xC0) {
      cp = (c0 & 0x1F) << 6 | (static_cast<unsigned char>(text[b + 1]) & 0x3F);
      b += 2;
    } else if ((c0 & 0xF0) == 0xE0) {
      cp = (c0 & 0x0F) << 12 | (static_cast<unsigned char>(text[b + 1]) & 0x3F) << 6 |
           (static_cast<unsigned char>(text[b + 2]) & 0x3F);
      b += 3;
    } else {
      cp = (c0 & 0x07) << 18 | (static_cast<unsigned char>(text[b + 1]) & 0x3F) << 12 |
           (static_cast<unsigned char>(text[b + 2]) & 0x3F) << 6 | (static_cast<unsigned char>(text[b + 3]) & 0x3F);
      b += 4;
    }
    if (cp == static_cast<unsigned char>(kBlockSeparator)) {
      paragraph++;
      continue;
    }
    if (cp == '\n' || cp == '\r') continue;
    if (!pushGlyphSafe(allGlyphs, GlyphRef{0, 0, 0, 0, cp, paragraph, 0})) {
      scanTruncated = true;
      break;
    }
  }
  // No upfront reserve for selectableGlyphs: only ~5% of positions become selectable, so
  // reserving allGlyphs.size() entries pinned ~15KB for a dense page across the whole lookup
  // lifetime -- exactly the margin the font decompressor needed while rendering definitions
  // (confirmed crash_report: FDC 16KB temp buffers failing). pushGlyphSafe grows the vector
  // with guarded doubling instead.
  contextStart = allGlyphs.size();
  allocScannedBits();
}

void WordSelectionScan::allocScannedBits() {
  scannedBits.clear();
  if (allGlyphs.empty()) return;
  const size_t bytes = (allGlyphs.size() + 7) / 8;
  // Guard BEFORE growing, exactly as reserveGlyphsSafe() does: with -fno-exceptions a reserve
  // that cannot be served aborts the device, so a capacity() check afterwards never runs. The
  // bitmap is optional -- leaving it empty drops the walk to a strictly sequential pass (see
  // aimAtGlyph() and step()), which is slower but complete.
  if (!fitsWithMargin(bytes)) {
    LOG_ERR("WLS", "Skipping scanned bitmap (%u bytes doesn't fit, maxAlloc=%u); walk stays sequential",
            static_cast<unsigned>(bytes), ESP.getMaxAllocHeap());
    return;
  }
  scannedBits.assign(bytes, 0);
}

size_t WordSelectionScan::nextUnscanned(const size_t from) const {
  for (size_t i = from; i < allGlyphs.size(); i++) {
    if (!isGlyphMapped(i)) return i;
  }
  return allGlyphs.size();
}

void WordSelectionScan::aimAtGlyph(const size_t glyphIndex) {
  if (glyphIndex >= allGlyphs.size() || phase == Phase::Done) return;
  // No bitmap (allocation failed): nothing records what has been done, so a jump would skip the
  // cells it passed over and they would never be revisited. Stay sequential instead -- slower to
  // reach the target, but complete.
  if (scannedBits.empty()) return;
  // Already segmented: nothing to aim at, and re-reading it would only cost SD time.
  if (isGlyphMapped(glyphIndex)) return;
  // The walk is already within context range of this target, so it will reach it on its own in
  // the next few positions. Re-aiming would rewind scanPos by kMaxMatchChars to re-read context
  // the walk is about to read anyway -- and a caller that re-aims on EVERY tick (the parked
  // column jump in resolvePendingMove(), whose nearest-unmapped target shifts by one cell as each
  // is mapped) then cancels out exactly what stepScan() advances. The frontier stops dead, so the
  // scan never finishes, so the move never resolves, and handleSelectInput() swallows Confirm the
  // whole time: the panel is frozen (device: scanPos pinned at 36/90 for as long as it was left).
  // A genuine jump -- backwards, or far enough ahead to be worth skipping to -- still re-aims.
  if (glyphIndex >= scanPos && glyphIndex - scanPos <= static_cast<size_t>(kMaxMatchChars)) return;
  recordFrom = glyphIndex;
  // Back up for context so a word overlapping the target is segmented as that word rather than
  // as a fragment starting mid-way through it. kMaxMatchChars bounds how far back a word can
  // begin, so this is always far enough.
  scanPos = glyphIndex > static_cast<size_t>(kMaxMatchChars) ? glyphIndex - kMaxMatchChars : 0;
  skipUntil = scanPos;
}

int WordSelectionScan::wordAtOrAfter(const size_t glyphIndex) const {
  int after = -1;
  size_t afterStart = SIZE_MAX;
  for (size_t i = 0; i < selectToAllIdx.size(); i++) {
    const size_t start = selectToAllIdx[i];
    const size_t len = std::max<size_t>(selectableGlyphs[i].matchLen, 1);
    if (start <= glyphIndex && glyphIndex < start + len) return static_cast<int>(i);
    if (start > glyphIndex && start < afterStart) {
      after = static_cast<int>(i);
      afterStart = start;
    }
  }
  if (after < 0) return -1;
  for (size_t g = glyphIndex; g < afterStart; g++) {
    if (!isGlyphMapped(g)) return -1;
  }
  return after;
}

bool WordSelectionScan::step(const uint32_t maxMillis) {
  const uint32_t start = millis();
  while (phase != Phase::Done) {
    // Walked off the end, or onto cells another pass already did: pick up the next unfinished
    // cell wherever it is. Searching from 0 keeps the sweep in page order once the demand-driven
    // jumps have filled in the parts the reader actually looked at.
    // contextStart, not allGlyphs.size(): the walk records selectable words, and the cells past
    // contextStart are off-page context that can be MATCHED into but never pointed at.
    if (scanPos >= contextStart || (scanPos >= recordFrom && isGlyphMapped(scanPos))) {
      // Without the bitmap the walk is a single sequential pass, so the end of the page IS the
      // end of the work. Consulting nextUnscanned() here would restart at 0 forever, since with
      // no bits every cell reports unmapped.
      if (scannedBits.empty()) {
        phase = Phase::Done;
        break;
      }
      // contextStart, not allGlyphs.size(): the context cells past it are never walked, so they
      // never get marked scanned -- treating a resume there as the end keeps the sweep from
      // returning to them forever.
      const size_t resume = nextUnscanned(0);
      if (resume >= contextStart) {
        phase = Phase::Done;
        break;
      }
      recordFrom = resume;
      scanPos = resume > static_cast<size_t>(kMaxMatchChars) ? resume - kMaxMatchChars : 0;
      skipUntil = scanPos;
      continue;
    }
    scanOnePosition();
    if (millis() - start >= maxMillis) break;
  }
  return phase == Phase::Done;
}

namespace {
// Multi-page container. The old format held exactly ONE page per book, so every page turn
// evicted the previous page's scan and Word Lookup re-burst (~300ms) on essentially every open --
// a cache that only ever hit if you reopened the very same page. Entries are tiny (a 16-byte
// header plus 5 bytes per selectable word, so ~130 bytes for a typical page), so keeping the last
// few costs well under a kilobyte of SD and no extra RAM.
//
// A distinct magic from the single-page format: an old wlscan.bin simply fails the check and is
// rebuilt, which is the right outcome for a disposable cache.
//
// Bump this whenever a change alters what a scan of the SAME page produces. The entry is
// validated on glyphHash (codepoints + paragraph indices) and segFingerprint, neither of which moves
// when the segmentation logic changes -- so a cache written by a version that segmented wrongly
// still validates and is served back, and the fix never reaches the reader. That happened with
// the tate-chu-yoko NUL truncation, where a match claimed the cells of the word after an upright
// "!?" run: the word stayed unselectable on that page for good, since nothing re-examined a
// cache that looked valid. Rebuilding costs one rescan (~300 ms, once per page).
constexpr uint32_t WLSCAN_MULTI_MAGIC = 0x424D4C57;  // "WLMB": bumped whenever segmentation changes
constexpr uint16_t WLSCAN_MAX_PAGES = 8;
constexpr size_t WLSCAN_MAX_CARRY_BYTES = 4096;  // bound on the older entries carried forward

struct WlscanFileHeader {
  uint32_t magic;
  uint16_t entryCount;
  uint16_t reserved;
} __attribute__((packed));

// Per-entry header: one cached page. `magic` is the original single-page value, kept so a
// truncated or corrupt container is detected entry-by-entry rather than trusted.
struct Header {
  uint32_t magic;
  uint16_t spine;
  uint16_t page;
  uint32_t glyphHash;
  uint32_t segFingerprint;  // segmentationFingerprint()
  uint16_t count;
  uint16_t lastCursor;
} __attribute__((packed));

constexpr uint32_t WLSCAN_MAGIC =
    0x45534C57;  // "WLSE" -- records now carry the match's cell span (GlyphRef::matchLen) after
                 // the glyph index; a "WLSD" file has 4-byte records and cannot be read as these

// One cached selectable entry on disk: a 4-byte allGlyphs index followed by the match's cell
// span. Written and read byte-wise -- see the memcpy in tryLoadCache/saveCache.
constexpr size_t kRecordBytes = sizeof(uint32_t) + sizeof(uint8_t);

// Cheap fingerprint of the dictionary content: a changed/replaced vocab index (vocab.idx, or
// legacy jmdict.idx -- whichever resolves) invalidates cached scans (segmentation depends on
// the dictionary). File size is not a perfect identity, but any realistic dictionary swap
// changes it.
uint32_t dictFingerprint() {
  HalFile f;
  if (!Storage.openFileForRead("WLS", DictIndex::vocabIdxPath(), f)) return 0;
  return static_cast<uint32_t>(f.size());
}
}  // namespace

// FNV-1a over the glyph stream's content-identity fields. Any change in the page's text or
// segmentation-relevant structure (paragraph boundaries) produces a different hash, so a cached
// scan can never be applied to a page it wasn't computed from.
uint32_t WordSelectionScan::glyphContentHash() const {
  uint32_t h = 2166136261u;
  auto mix = [&h](uint32_t v) {
    for (int b = 0; b < 4; b++) {
      h ^= (v >> (b * 8)) & 0xFF;
      h *= 16777619u;
    }
  };
  mix(static_cast<uint32_t>(allGlyphs.size()));
  for (const auto& g : allGlyphs) {
    mix(g.codepoint);
    mix(g.paragraphIndex);
  }
  return h;
}

// Dictionary size plus glossary record count. The glossary only grows as chapters are parsed, so
// its count changes whenever a name is harvested and a scan made before that is redone.
uint32_t WordSelectionScan::segmentationFingerprint() const {
  return dictFingerprint() ^ (static_cast<uint32_t>(glossaryCount_) * 2654435761u);
}

void WordSelectionScan::setBookGlossary(const std::string& bookCachePath) {
  glossaryCount_ = RubyGlossary::loadSpanKeys(bookCachePath, glossaryKeys_);
}

int WordSelectionScan::glossarySpanAt(const std::string_view text, const int maxChars) const {
  if (glossaryKeys_.empty()) return 0;
  int best = 0;
  int chars = 0;
  for (size_t pos = 0; pos < text.size() && chars < maxChars;) {
    pos++;
    while (pos < text.size() && (static_cast<unsigned char>(text[pos]) & 0xC0) == 0x80) pos++;
    chars++;
    if (chars < 2) continue;
    const uint32_t h = RubyGlossary::hashText(text.data(), pos);
    auto it = std::lower_bound(glossaryKeys_.begin(), glossaryKeys_.end(), h,
                               [](const RubyGlossary::SpanKey& k, uint32_t v) { return k.hash < v; });
    for (; it != glossaryKeys_.end() && it->hash == h; ++it) {
      if (it->chars == chars) best = chars;
    }
  }
  return best;
}

bool WordSelectionScan::tryLoadCache(const std::string& path, const uint16_t spineIndex, const uint16_t pageIndex) {
  HalFile f;
  if (!Storage.openFileForRead("WLS", path, f)) {
    LOG_INF("WLS", "INSTR cache miss: no file %s", path.c_str());
    return false;
  }

  Header hdr;
  WlscanFileHeader fileHdr;
  if (f.read(reinterpret_cast<uint8_t*>(&fileHdr), sizeof(fileHdr)) != static_cast<int>(sizeof(fileHdr)) ||
      fileHdr.magic != WLSCAN_MULTI_MAGIC) {
    return false;  // absent, truncated, or the old single-page format -- rebuild
  }
  // Walk the entries, skipping over the records of the ones that do not match. Entries are small
  // and there are at most WLSCAN_MAX_PAGES, so this costs a read or two.
  const uint32_t wantHash = glyphContentHash();
  const uint32_t wantDict = segmentationFingerprint();
  bool found = false;
  for (uint16_t e = 0; e < fileHdr.entryCount && e < WLSCAN_MAX_PAGES; e++) {
    if (f.read(reinterpret_cast<uint8_t*>(&hdr), sizeof(hdr)) != static_cast<int>(sizeof(hdr))) return false;
    if (hdr.magic != WLSCAN_MAGIC) return false;
    if (hdr.spine == spineIndex && hdr.page == pageIndex && hdr.glyphHash == wantHash &&
        hdr.segFingerprint == wantDict && hdr.count <= allGlyphs.size()) {
      found = true;
      break;
    }
    if (!f.seekSet(f.position() + static_cast<uint32_t>(hdr.count) * kRecordBytes)) return false;
  }
  if (!found) return false;

  selectableGlyphs.clear();
  selectToAllIdx.clear();
  reserveGlyphsSafe(selectableGlyphs, hdr.count);
  // Same guard as reserveGlyphsSafe, for the same reason: reserve() allocates through `new`,
  // which aborts the device under -fno-exceptions rather than returning null. A cache load must
  // never be able to do that -- the worst it may do is miss and let the page be rescanned.
  if (hdr.count > selectToAllIdx.capacity()) {
    const size_t requestBytes = static_cast<size_t>(hdr.count) * sizeof(size_t);
    if (fitsWithMargin(requestBytes)) {
      selectToAllIdx.reserve(hdr.count);
    } else {
      LOG_ERR("WLS", "Skipping index reserve (%u bytes doesn't fit, maxAlloc=%u); growing incrementally",
              static_cast<unsigned>(requestBytes), ESP.getMaxAllocHeap());
    }
  }
  for (uint16_t i = 0; i < hdr.count; i++) {
    // Read as bytes and memcpy the index out: a record is 5 bytes, so every second one starts
    // off a 4-byte boundary, and this target faults on unaligned multi-byte loads.
    uint8_t rec[kRecordBytes];
    if (f.read(rec, sizeof(rec)) != static_cast<int>(sizeof(rec))) {
      selectableGlyphs.clear();
      selectToAllIdx.clear();
      return false;
    }
    uint32_t idx;
    memcpy(&idx, rec, sizeof(idx));
    if (idx >= allGlyphs.size()) {
      selectableGlyphs.clear();
      selectToAllIdx.clear();
      return false;
    }
    // The glyph itself comes from the freshly rebuilt allGlyphs (positions are re-derived from
    // the page every open); only the span is restored from the record.
    GlyphRef entry = allGlyphs[idx];
    entry.matchLen = rec[sizeof(idx)];
    if (!pushGlyphSafe(selectableGlyphs, entry)) {
      selectableGlyphs.clear();
      selectToAllIdx.clear();
      return false;
    }
    selectToAllIdx.push_back(idx);
  }
  phase = Phase::Done;
  restoredCursorIndex = hdr.lastCursor < hdr.count ? hdr.lastCursor : kNoRestoredCursor;
  LOG_INF("WLS", "Scan cache hit for spine=%u page=%u (%u selectable, cursor=%u)", spineIndex, pageIndex, hdr.count,
          restoredCursorIndex);
  return true;
}

bool WordSelectionScan::saveCache(const std::string& path, const uint16_t spineIndex, const uint16_t pageIndex,
                                  const uint16_t cursorIndex) const {
  if (!isDone()) {
    LOG_INF("WLS", "INSTR not saving: scan not done");
    return false;
  }
  // Never persist a scan that ran out of heap mid-build: allGlyphs (or selectableGlyphs) was
  // truncated, so it found too few -- often zero -- selectable words. Caching that would make
  // "no matches" stick on this page for every future open, even once the heap recovers (the
  // X3-under-a-huge-CSS-book failure the reporter hit). Drop it; the next open re-scans.
  if (scanTruncated) {
    LOG_INF("WLS", "Scan truncated by low heap (%u selectable); not caching to avoid poisoning",
            static_cast<unsigned>(selectToAllIdx.size()));
    return false;
  }
  // Carry the other pages forward. Read them BEFORE reopening the file for write, which
  // truncates it. Bounded buffer, guarded allocation: failing to carry costs only the older
  // pages' cached scans, never this one.
  auto carry = makeUniqueNoThrow<uint8_t[]>(WLSCAN_MAX_CARRY_BYTES);
  // Offsets are taken from this typed pointer rather than from carry.get() inline: cppcheck
  // cannot resolve makeUniqueNoThrow's element type and reads .get() as void*, reporting
  // arithOperationsOnVoidPointer on every offset expression.
  uint8_t* const carryBuf = carry.get();
  size_t carryBytes = 0;
  uint16_t carryCount = 0;
  if (carryBuf != nullptr) {
    HalFile in;
    if (Storage.openFileForRead("WLS", path, in)) {
      WlscanFileHeader oldHdr;
      if (in.read(reinterpret_cast<uint8_t*>(&oldHdr), sizeof(oldHdr)) == static_cast<int>(sizeof(oldHdr)) &&
          oldHdr.magic == WLSCAN_MULTI_MAGIC) {
        for (uint16_t e = 0; e < oldHdr.entryCount && e < WLSCAN_MAX_PAGES && carryCount + 1 < WLSCAN_MAX_PAGES; e++) {
          Header old;
          if (in.read(reinterpret_cast<uint8_t*>(&old), sizeof(old)) != static_cast<int>(sizeof(old))) break;
          if (old.magic != WLSCAN_MAGIC) break;
          const size_t bodyBytes = static_cast<size_t>(old.count) * kRecordBytes;
          // This page is being rewritten as the newest entry; drop the stale copy.
          if (old.spine == spineIndex && old.page == pageIndex) {
            if (!in.seekSet(in.position() + bodyBytes)) break;
            continue;
          }
          if (carryBytes + sizeof(old) + bodyBytes > WLSCAN_MAX_CARRY_BYTES) break;
          memcpy(carryBuf + carryBytes, &old, sizeof(old));
          carryBytes += sizeof(old);
          if (in.read(carryBuf + carryBytes, bodyBytes) != static_cast<int>(bodyBytes)) {
            carryBytes -= sizeof(old);  // drop the half-read entry rather than write a corrupt one
            break;
          }
          carryBytes += bodyBytes;
          carryCount++;
        }
      }
      in.close();  // must close before reopening the same path for write
    }
  }

  HalFile f;
  if (!Storage.openFileForWrite("WLS", path, f)) return false;
  const WlscanFileHeader fileHdr{WLSCAN_MULTI_MAGIC, static_cast<uint16_t>(carryCount + 1), 0};
  f.write(reinterpret_cast<const uint8_t*>(&fileHdr), sizeof(fileHdr));

  Header hdr;
  hdr.magic = WLSCAN_MAGIC;
  hdr.spine = spineIndex;
  hdr.page = pageIndex;
  hdr.glyphHash = glyphContentHash();
  hdr.segFingerprint = segmentationFingerprint();
  hdr.count = static_cast<uint16_t>(selectToAllIdx.size());
  hdr.lastCursor = cursorIndex < hdr.count ? cursorIndex : 0;
  f.write(reinterpret_cast<const uint8_t*>(&hdr), sizeof(hdr));
  for (size_t i = 0; i < selectToAllIdx.size(); i++) {
    // Byte buffer + memcpy, matching the read side: the 5-byte record leaves every second index
    // unaligned, which this target cannot load or store directly.
    uint8_t rec[kRecordBytes];
    const uint32_t idx = static_cast<uint32_t>(selectToAllIdx[i]);
    memcpy(rec, &idx, sizeof(idx));
    rec[sizeof(idx)] = i < selectableGlyphs.size() ? selectableGlyphs[i].matchLen : 0;
    f.write(rec, sizeof(rec));
  }
  // Newest first, then the pages carried over -- so the oldest falls off the end naturally.
  if (carryBytes > 0) f.write(carryBuf, carryBytes);
  LOG_INF("WLS", "Scan cached for spine=%u page=%u (%u selectable, %u other page(s) kept)", spineIndex, pageIndex,
          static_cast<unsigned>(selectToAllIdx.size()), carryCount);
  return true;
}

// Pre-scan step: examine ONE character position, doing dictionary lookups to find word
// boundaries. Characters inside a matched word are skipped (skipUntil). Filtered particles
// (は、が etc.) are still checked — if they start a multi-char match (e.g. という, ことになる),
// they become selectable.
void WordSelectionScan::scanOnePosition() {
  const size_t i = scanPos;
  scanPos++;
  // Cells before recordFrom are read for context only (see aimAtGlyph): whoever owns them still
  // has to scan them, so neither their matches nor their bits are claimed here.
  if (i >= recordFrom) markScanned(i);

  const auto& g = allGlyphs[i];
  if (i < skipUntil) return;

  if (chineseMode_ && isCJK(g.codepoint) && scanChineseRun(i)) return;

  const uint32_t paraIdx = g.paragraphIndex;

  // Skip leading digits — a number is looked up together with the counter
  // that follows (2年, １５人) so the reading is clear. The dictionary match is
  // on the counter word; the digits are a display prefix.
  size_t scanStart = i;
  int digitGlyphs = 0;
  while (scanStart < allGlyphs.size() && allGlyphs[scanStart].paragraphIndex == paraIdx &&
         isDigitCp(allGlyphs[scanStart].codepoint)) {
    scanStart++;
    digitGlyphs++;
  }
  // A digit run with nothing after it isn't a lookup position.
  if (digitGlyphs > 0 && (scanStart >= allGlyphs.size() || allGlyphs[scanStart].paragraphIndex != paraIdx)) {
    return;
  }

  // No Japanese word begins with a small kana -- sokuon っ, small ゃゅょ, small vowels ぁぃぅぇぉ,
  // ゎ (and their katakana forms). A match starting on one is always a mid-word fragment left by an
  // unhandled contraction (reported: っち out of たまっちゃった). Never start a lookup there; the
  // char is still covered by the preceding word's skipUntil when that word segmented correctly.
  //
  // One real exception: the colloquial quotative って (っていう, ってこと, ...) DOES begin with っ.
  // Allow the lookup for っ+て, but accept only an EXACT dictionary/grammar hit below -- a
  // deinflection-derived hit at a っ start is exactly the fragment class this skip exists to
  // suppress (って→う via the godan te-form rule).
  bool sokuonTeStart = false;
  if (scanStart < allGlyphs.size()) {
    switch (allGlyphs[scanStart].codepoint) {
      case 0x3063: {  // っ
        const bool teNext = scanStart + 1 < allGlyphs.size() && allGlyphs[scanStart + 1].paragraphIndex == paraIdx &&
                            allGlyphs[scanStart + 1].codepoint == 0x3066;  // て
        if (!teNext) return;
        sokuonTeStart = true;
        break;
      }
      case 0x3041:
      case 0x3043:
      case 0x3045:
      case 0x3047:
      case 0x3049:  // ぁぃぅぇぉ
      case 0x3083:
      case 0x3085:
      case 0x3087:
      case 0x308E:  // ゃゅょ ゎ
      case 0x30A1:
      case 0x30A3:
      case 0x30A5:
      case 0x30A7:
      case 0x30A9:  // ァィゥェォ
      case 0x30C3:
      case 0x30E3:
      case 0x30E5:
      case 0x30E7:
      case 0x30EE:  // ッ ャュョ ヮ
        return;
      default:
        break;
    }
  }

  // Build lookup text from the first non-digit char
  std::string text;
  int charCount = 0;
  for (size_t j = scanStart; j < allGlyphs.size() && charCount < kMaxLookupChars; j++) {
    if (allGlyphs[j].paragraphIndex != paraIdx) break;
    // A tate-chu-yoko run is ONE glyph carrying codepoint 0 (its text lives in the run string,
    // see VerticalParsedText). Encoding it writes a NUL, which truncates the C string the
    // dictionary is given while the window kept counting -- the match then claimed cells past
    // the punctuation and swallowed the word after it (受験 behind a 「!?」 run). It is a word
    // boundary in any case: no entry spans it.
    if (allGlyphs[j].codepoint == 0) break;
    encodeUtf8(allGlyphs[j].codepoint, text);
    charCount++;
  }
  // A conjugation running on in hiragana past the window (食べさせられなかった) gets the rest of
  // the run, up to MAX_CONJUGATION_CHARS; WordLookup reads past the window only then.
  const bool fullWindow = charCount == kMaxLookupChars;
  for (size_t j = scanStart + charCount;
       fullWindow && j < allGlyphs.size() && charCount < WordLookup::MAX_CONJUGATION_CHARS; j++) {
    const uint32_t cp = allGlyphs[j].codepoint;
    if (allGlyphs[j].paragraphIndex != paraIdx || cp < 0x3041 || cp > 0x3096) break;
    encodeUtf8(cp, text);
    charCount++;
  }

  // Try dictionary lookup to find match length. The definition text is only consulted by the
  // hiragana/[kana] suppression check below, which only runs for positions that start with
  // neither kanji nor katakana -- for every other position, skip fetching definitions from the
  // .dat file entirely (1-5 SD reads saved per match; the real definition is fetched fresh when
  // the user selects a word).
  const bool needDef = !isCJK(allGlyphs[scanStart].codepoint) && !isKatakana(allGlyphs[scanStart].codepoint);
  WordLookupResult result;
  bool hasMatch = !text.empty() && WordLookup::lookup(text, 0, result, needDef);
  // っ-start positions accept exact entries only (see the small-kana skip above): a deinflected
  // hit there is a conjugation fragment (って→う), not the quotative って.
  if (sokuonTeStart && hasMatch && result.deinflected) hasMatch = false;
  // After digits the counter is one unit with the number even where the dictionary stops short of
  // it or lacks it: 3日目, 5万円, 5km. Japanese only: Chinese reads 3名 by its own dictionary.
  if (digitGlyphs > 0 && std::strcmp(DictIndex::languageFolder(), "jp") == 0) {
    const size_t counterBytes = CounterReading::matchCounter(text);
    // A name that runs past the counter (日後 of 5日後) gives way to it.
    const bool nameRunsOn =
        hasMatch && result.entry.sourceDict == DictIndex::DICT_NAMES && result.matchLength > counterBytes;
    if (counterBytes > 0 && (!hasMatch || counterBytes > result.matchLength || nameRunsOn)) {
      hasMatch = true;
      result.matchLength = counterBytes;
      result.deinflected = false;
    }
  }
  // Declared out here so the push below can record the match's cell span (see GlyphRef::matchLen).
  int matchChars = 0;
  if (hasMatch) {
    stripTrailingParticle(text, result, needDef);
    size_t pos = 0;
    while (pos < result.matchLength && pos < text.size()) {
      auto c = static_cast<unsigned char>(text[pos]);
      if (c < 0x80)
        pos += 1;
      else if ((c & 0xE0) == 0xC0)
        pos += 2;
      else if ((c & 0xF0) == 0xE0)
        pos += 3;
      else
        pos += 4;
      matchChars++;
    }

    // Suppress hiragana-only text matching a kanji headword via reading
    // collision (ました→真下, ぶ→武 — conjugation fragments). But KEEP entries
    // marked "usually kana" ([kana]): ちょっと→一寸, とても→迚も are real words
    // that happen to have a kanji headword.
    if (!isCJK(allGlyphs[scanStart].codepoint) && !isKatakana(allGlyphs[scanStart].codepoint)) {
      bool matchAllKana = true;
      for (size_t ci = scanStart; ci < scanStart + static_cast<size_t>(matchChars) && ci < allGlyphs.size(); ci++) {
        if (isCJK(allGlyphs[ci].codepoint) || isKatakana(allGlyphs[ci].codepoint)) {
          matchAllKana = false;
          break;
        }
      }
      if (matchAllKana) {
        bool hwHasKanji = false;
        for (size_t hb = 0; hb < result.entry.headword.size();) {
          auto hc = static_cast<unsigned char>(result.entry.headword[hb]);
          uint32_t hcp = 0;
          if (hc < 0x80) {
            hcp = hc;
            hb += 1;
          } else if ((hc & 0xE0) == 0xC0) {
            hcp = ((hc & 0x1F) << 6) | (result.entry.headword[hb + 1] & 0x3F);
            hb += 2;
          } else if ((hc & 0xF0) == 0xE0) {
            hcp = ((hc & 0x0F) << 12) | ((result.entry.headword[hb + 1] & 0x3F) << 6) |
                  (result.entry.headword[hb + 2] & 0x3F);
            hb += 3;
          } else {
            hb += 4;
          }
          if (isCJK(hcp)) {
            hwHasKanji = true;
            break;
          }
        }
        const bool usuallyKana = result.entry.definition.find("[kana]") != std::string::npos;
        if (hwHasKanji && !usuallyKana) hasMatch = false;

        // Reading-record collision the headword check above cannot see: the kana READING of a
        // kanji word is its own index record whose headword IS the kana (しながら -> 品柄
        // "quality", ました -> 真下), so hwHasKanji stays false and the match survives. The
        // converter marks those records with POS_READING (kana-only lemmas stay unflagged), so
        // suppress an exact all-hiragana match of a flagged record unless the entry is marked
        // usually-kana ([kana]: books DO write ちょっと for 一寸) or common by priority (books
        // DO write きょう for 今日). Deinflected hits are exempt: their candidate is a
        // POS-validated dictionary form, not a surface reading. Grammar/jmnedict records never
        // carry the flag, and dicts converted before the flag existed have it 0 everywhere --
        // both are simply never suppressed. Priority scales: Jitendex = score+128 (128 = no
        // frequency data); jmdict-simplified = 200 common / 100 rest.
        constexpr uint8_t kMinKanaExactPriority = 200;
        // A long phrase that ends at a word boundary is the phrase itself written in kana
        // (「おかまいなく」), not a fragment that happens to spell a reading.
        const size_t afterMatch = scanStart + static_cast<size_t>(matchChars);
        const bool endsAtBoundary =
            afterMatch >= allGlyphs.size() || allGlyphs[afterMatch].paragraphIndex != paraIdx ||
            (!isCJK(allGlyphs[afterMatch].codepoint) && !isKatakana(allGlyphs[afterMatch].codepoint) &&
             !(allGlyphs[afterMatch].codepoint >= 0x3041 && allGlyphs[afterMatch].codepoint <= 0x309F));
        const bool kanaPhrase = matchChars >= 5 && endsAtBoundary;
        if (hasMatch && !result.deinflected && matchChars >= 2 &&
            (result.entry.posFlags & DictIndexRecord::POS_READING) != 0 && !usuallyKana && !kanaPhrase &&
            result.entry.priority < kMinKanaExactPriority) {
          hasMatch = false;
        }
        // A reading record that opens with the copula な or the nominaliser の straight after
        // other text is grammar on the page, not the word: なのか in 誰なのか matched 七日 even
        // though that record is common. Other particle kana stay, so でんわ and はな still match.
        const uint32_t lead = allGlyphs[scanStart].codepoint;
        const bool afterText = scanStart > 0 && allGlyphs[scanStart - 1].paragraphIndex == paraIdx;
        if (hasMatch && !result.deinflected && (lead == 0x306A || lead == 0x306E) && afterText && !usuallyKana &&
            (result.entry.posFlags & DictIndexRecord::POS_READING) != 0) {
          hasMatch = false;
        }
      }
    }

    // A name that opens with the copula な right after hiragana: な子 in 哀れな子 is な plus 子,
    // not a name. の is left alone: before a name it is the possessive (妹ののり子).
    // cppcheck-suppress knownConditionTrueFalse ; the reading filters above can clear hasMatch
    if (hasMatch && result.entry.sourceDict == DictIndex::DICT_NAMES && scanStart > 0 &&
        allGlyphs[scanStart - 1].paragraphIndex == paraIdx) {
      const uint32_t prev = allGlyphs[scanStart - 1].codepoint;
      if (allGlyphs[scanStart].codepoint == 0x306A && prev >= 0x3041 && prev <= 0x309F) hasMatch = false;
    }

    // A match that STARTS with a case/topic particle usually mis-segments: the particle should
    // stand alone and the character after it begins the real word. Two examples:
    //   にど (2) -> に + どっさり,   はあり (3, =羽蟻 "winged ant") -> は + ありません(ある).
    // The na-adjective copula な counts too: 奇妙な行動 must split as 奇妙 な 行動, not 奇妙 な行 動.
    // Suppress the particle-led match (pass through so the next char starts the real word) only
    // when the word beginning one char later is AT LEAST AS LONG as this match. That length test
    // is what keeps genuine words that merely begin with a particle-kana intact: とても (3) has
    // remainder ても (2) < 3 so it stays, ところ/における likewise, while 羽蟻's remainder
    // ありません (5) >= 3 correctly loses to the split.
    // The explanatory ん counts too: んだろう must split as ん だろう, not んだ ろう (労).
    if (hasMatch && matchChars >= 2 && isCaseParticle(allGlyphs[scanStart].codepoint) &&
        scanStart + 1 < allGlyphs.size() && allGlyphs[scanStart + 1].paragraphIndex == paraIdx) {
      std::string nextText;
      int nc = 0;
      for (size_t j = scanStart + 1; j < allGlyphs.size() && nc < kMaxLookupChars; j++) {
        if (allGlyphs[j].paragraphIndex != paraIdx) break;
        encodeUtf8(allGlyphs[j].codepoint, nextText);
        nc++;
      }
      WordLookupResult nr;
      // Only the match length is used here -- never fetch definitions.
      if (!nextText.empty() && WordLookup::lookup(nextText, 0, nr, /*needDefinition=*/false)) {
        int nmc = 0;
        size_t pp = 0;
        while (pp < nr.matchLength && pp < nextText.size()) {
          auto c = static_cast<unsigned char>(nextText[pp]);
          if (c < 0x80)
            pp += 1;
          else if ((c & 0xE0) == 0xC0)
            pp += 2;
          else if ((c & 0xF0) == 0xE0)
            pp += 3;
          else
            pp += 4;
          nmc++;
        }
        // >= matchChars keeps the original 2-char behavior (nmc>=2) and extends it to longer
        // particle-led mis-segmentations without disturbing real particle-initial words.
        // A は right after に/で/と is the second half of には/では/とは, so a word one char shorter
        // still wins over a conjugation: 笑わずには いられない, not はいられ (入る). An exact
        // headword (友達にはなす, 話す) stays.
        const uint32_t prevCp = scanStart > 0 && allGlyphs[scanStart - 1].paragraphIndex == paraIdx
                                    ? allGlyphs[scanStart - 1].codepoint
                                    : 0;
        const bool compoundParticle =
            allGlyphs[scanStart].codepoint == 0x306F && (prevCp == 0x306B || prevCp == 0x3067 || prevCp == 0x3068);
        if (nmc >= matchChars || (compoundParticle && result.deinflected && nmc >= 2 && nmc + 1 >= matchChars)) {
          hasMatch = false;  // let the next char start the longer word
        }
      }
    }

    // A name the book annotated: select it whole when the dictionary only covers a part (緋 of
    // 緋倉美津子). Only extends a dictionary match, so a kanji the dictionary lacks stays unselected.
    if (digitGlyphs == 0 && isCJK(allGlyphs[scanStart].codepoint)) {
      const int glossChars = glossarySpanAt(text);
      if (glossChars > matchChars) matchChars = glossChars;
    }

    // Fictional katakana name + honorific: group the whole run as one selectable unit even when
    // the dictionary only covers a prefix (ヘム of ヘムレン) or nothing. Dictionary names
    // (スナフキン) already match the whole run, so this is a no-op for them.
    if (isKatakana(allGlyphs[scanStart].codepoint)) {
      const size_t nameRun = katakanaNameRunBeforeHonorific(text);
      if (nameRun >= 2 && static_cast<int>(nameRun) > matchChars) {
        hasMatch = true;
        matchChars = static_cast<int>(nameRun);
      }
    }

    if (hasMatch && (matchChars > 1 || digitGlyphs > 0)) {
      // Extend skip for honorifics after names
      const size_t afterMatch = scanStart + matchChars;
      skipUntil = afterMatch;
      if (afterMatch < allGlyphs.size() && allGlyphs[afterMatch].paragraphIndex == paraIdx) {
        uint32_t nextCp = allGlyphs[afterMatch].codepoint;
        if (nextCp == 0x3055) {  // さ → さん、さま
          if (afterMatch + 1 < allGlyphs.size()) {
            uint32_t nn = allGlyphs[afterMatch + 1].codepoint;
            if (nn == 0x3093) skipUntil = afterMatch + 2;
            if (nn == 0x307E && afterMatch + 2 < allGlyphs.size() &&
                allGlyphs[afterMatch + 2].paragraphIndex == paraIdx)
              skipUntil = afterMatch + 2;
          }
        } else if (nextCp == 0x304F) {  // く → くん
          if (afterMatch + 1 < allGlyphs.size() && allGlyphs[afterMatch + 1].codepoint == 0x3093)
            skipUntil = afterMatch + 2;
        } else if (nextCp == 0x3061) {  // ち → ちゃん
          if (afterMatch + 2 < allGlyphs.size() && allGlyphs[afterMatch + 1].codepoint == 0x3083 &&
              allGlyphs[afterMatch + 2].codepoint == 0x3093)
            skipUntil = afterMatch + 3;
        } else if (nextCp == 0x6C0F || nextCp == 0x69D8) {  // 氏、様
          skipUntil = afterMatch + 1;
        } else if (nextCp == 0x58EB || nextCp == 0x5E2B || nextCp == 0x54E1) {  // 士・師・員
          if (isCJK(allGlyphs[scanStart + matchChars - 1].codepoint)) skipUntil = afterMatch + 1;
        }
      }
    }
  }

  // Include this position if it has a dictionary match AND survives the display filter. The
  // filter runs here (not as a later pass) so partial results shown during a progressive scan
  // never lose entries afterwards. Note the skipUntil bookkeeping above stays in effect for
  // filtered-out matches too, exactly like the previous scan-then-filter split behaved.
  if (hasMatch && passesDisplayFilter(i, matchChars, text, result.matchLength) && i >= recordFrom) {
    // The selectable entry starts at i (the digit run, when there is one), so its span is the
    // digits plus the dictionary match. Recorded now because the caller drawing a highlight over
    // the page must not have to repeat the lookup just to learn how many cells to cover.
    GlyphRef entry = g;
    size_t span = static_cast<size_t>(digitGlyphs) + static_cast<size_t>(std::max(matchChars, 1));
    // A word running into the next page matches in full but is only PRESENT up to the boundary,
    // and matchLen is what draws the highlight box -- so clamp it to the cells that exist here.
    // The match itself is untouched: the whole point is that the split word still resolves.
    if (i + span > contextStart) span = contextStart - i;
    entry.matchLen = static_cast<uint8_t>(std::min<size_t>(span, 255));
    // Push selectableGlyphs first -- if it can't grow, the heap is exhausted, so stop the scan
    // rather than push a mismatched selectToAllIdx entry with no corresponding glyph.
    if (!pushGlyphSafe(selectableGlyphs, entry)) {
      scanPos = allGlyphs.size();  // abort the remainder of the scan
      scanTruncated = true;        // partial result -- don't let saveCache() persist it
      return;
    }
    selectToAllIdx.push_back(i);
  }
}

namespace {
// Characters that usually stand alone as a preposition or marker: 把 被 在 给/給 对/對 从/從 向 让/讓 将/將 跟.
bool isGrammarLead(const uint32_t cp) {
  static constexpr uint16_t kLeads[] = {0x628A, 0x88AB, 0x5728, 0x7ED9, 0x7D66, 0x5BF9, 0x5C0D, 0x4ECE,
                                        0x5F9E, 0x5411, 0x8BA9, 0x8B93, 0x5C06, 0x5C07, 0x8DDF};
  return std::find(std::begin(kLeads), std::end(kLeads), cp) != std::end(kLeads);
}
// Four e-folds of word cost (see scanChineseRun): the word must be ~50x commoner than the split.
constexpr int16_t kGrammarLeadPenalty = 48;
}  // namespace

bool WordSelectionScan::scanChineseRun(const size_t from) {
  const uint32_t paraIdx = allGlyphs[from].paragraphIndex;
  // The run: consecutive hanzi of one paragraph. Punctuation, digits, Latin and tate-chu-yoko
  // runs end it, and so does the page's context boundary extended by one lookup window.
  size_t n = 0;
  while (from + n < allGlyphs.size() && n < kRunMax && allGlyphs[from + n].paragraphIndex == paraIdx &&
         isCJK(allGlyphs[from + n].codepoint)) {
    n++;
  }
  if (n == 0) return false;

  // Lookup text: the run plus whatever hanzi follow it, so a word that begins near the end of a
  // run cut at kRunMax still sees its full window. Byte offsets per run cell for the probes.
  std::string text;
  text.reserve((n + static_cast<size_t>(kMaxLookupChars)) * 3);
  uint16_t byteAt[kRunMax + 1];
  for (size_t j = 0; j < n + static_cast<size_t>(kMaxLookupChars) - 1; j++) {
    const size_t idx = from + j;
    if (j <= n) byteAt[j] = static_cast<uint16_t>(text.size());
    if (idx >= allGlyphs.size() || allGlyphs[idx].paragraphIndex != paraIdx || !isCJK(allGlyphs[idx].codepoint)) break;
    encodeUtf8(allGlyphs[idx].codepoint, text);
  }

  for (size_t p = 0; p < n; p++) {
    std::memset(runPriority_[p], 0, sizeof(runPriority_[p]));
    runFound_[p] = WordLookup::lookupAll(text, byteAt[p], runPriority_[p], kChineseMaxWindow);
    // A name the book annotated as one ruby group (王小明) is a word, though the dictionary only
    // knows its characters; it is scored as a common one.
    const int gloss = glossarySpanAt(std::string_view(text).substr(byteAt[p]), kMaxLookupChars);
    if (gloss >= 2) {
      runFound_[p] |= static_cast<uint8_t>(1u << (gloss - 1));
      runPriority_[p][gloss - 1] = std::max<uint8_t>(runPriority_[p][gloss - 1], 200);
    }
  }

  // Best split of cells [p, n) by total word cost, the unigram model every Chinese segmenter
  // uses: a word costs -log P(word). The converter's priority is 255 - 28*log10(rank), so
  // 255 - priority is log(rank) in units of 12 per e-fold, and under Zipf's law log P(word) is
  // -log(rank) - log(1/P(commonest)); the commonest word (的) is about 5% of running text, which is
  // 3 e-folds, 36 units. Without that base term two common single characters would always beat
  // the word they form (不 + 是 over 不是). With no frequency data every word costs the same and
  // the split with the fewest words wins: longest match. A cell no entry covers stands alone at a
  // cost above any word's, never swallowed.
  constexpr int16_t kWordCost = -(255 + 36);
  constexpr int16_t kUnknownCost = -400;
  runBest_[n] = 0;
  for (size_t p = n; p-- > 0;) {
    int16_t best = INT16_MIN;
    uint8_t bestLen = 1;
    for (int len = 1; len <= kMaxLookupChars; len++) {
      if (!(runFound_[p] & (1u << (len - 1)))) continue;
      // A word may run past the run's end (into the tail or the next call's cells): it ends the
      // run and is scored as one word.
      const size_t next = std::min(n, p + static_cast<size_t>(len));
      int16_t score = static_cast<int16_t>(runBest_[next] + kWordCost + runPriority_[p][len - 1]);
      // 把, 被, 在 and their like mostly stand alone before a noun (把门关上 is 把 + 门), so a
      // word they start must be clearly commoner than the split to win.
      if (len > 1 && runFound_[p] & 1u && isGrammarLead(allGlyphs[from + p].codepoint)) {
        score = static_cast<int16_t>(score - kGrammarLeadPenalty);
      }
      if (score > best || (score == best && len > bestLen)) {
        best = score;
        bestLen = static_cast<uint8_t>(len);
      }
    }
    if (best == INT16_MIN) {
      best = static_cast<int16_t>(runBest_[p + 1] + kUnknownCost);
      bestLen = 0;  // no entry: the cell is passed over, not selectable
    }
    runBest_[p] = best;
    runBestLen_[p] = bestLen;
  }

  // Record the chosen words. Cells before recordFrom are context only (see aimAtGlyph).
  size_t p = 0;
  size_t covered = n;  // cells the chosen words span; the last one may overrun the run
  while (p < n) {
    const size_t cell = from + p;
    const uint8_t len = runBestLen_[p];
    const size_t advance = std::max<size_t>(len, 1);
    if (len > 0 && cell >= recordFrom && cell < contextStart) {
      GlyphRef entry = allGlyphs[cell];
      size_t span = len;
      if (cell + span > contextStart) span = contextStart - cell;
      entry.matchLen = static_cast<uint8_t>(std::min<size_t>(span, 255));
      if (!pushGlyphSafe(selectableGlyphs, entry)) {
        scanPos = allGlyphs.size();
        scanTruncated = true;
        return true;
      }
      selectToAllIdx.push_back(cell);
    }
    covered = std::max(covered, p + advance);
    p += advance;
  }
  for (size_t k = 0; k < covered && from + k < allGlyphs.size(); k++) {
    if (from + k >= recordFrom) markScanned(from + k);
  }
  // The cells the words cover are done, including a last word that ran past the run. The walk
  // continues at the next word boundary: left on a cell this run marked, step() would take it
  // for another pass's work and re-aim eight cells back, segmenting every run twice.
  skipUntil = std::max(skipUntil, from + covered);
  scanPos = std::max(scanPos, std::min(from + covered, allGlyphs.size()));
  return true;
}

// Post-scan display filter: single-char entries that are common particles or conjugation
// fragments. These are valid in the scan (so から, ところ etc. get found correctly) but useless
// as standalone lookup results.
bool WordSelectionScan::isDisplayNoise(const uint32_t cp) {
  switch (cp) {
    case 0x306F:  // は
    case 0x304C:  // が
    case 0x306E:  // の
    case 0x306B:  // に
    case 0x3067:  // で
    case 0x3092:  // を
    case 0x3082:  // も
    case 0x3068:  // と
    case 0x304B:  // か
    case 0x306A:  // な
    case 0x3078:  // へ
    case 0x3088:  // よ
    case 0x306D:  // ね
    case 0x308F:  // わ
    case 0x3066:  // て
    case 0x3060:  // だ
    case 0x305F:  // た
    case 0x308B:  // る
    case 0x3093:  // ん
    case 0x3044:  // い
    case 0x304F:  // く
    case 0x3057:  // し
    case 0x3055:  // さ
    case 0x305B:  // せ
    case 0x3089:  // ら
    case 0x304D:  // き
    case 0x3053:  // こ
    case 0x305D:  // そ
    case 0x3042:  // あ
    case 0x304A:  // お (honorific prefix)
    case 0x307E:  // ま
    case 0x3059:  // す
    case 0x308C:  // れ
    case 0x3079:  // べ
    case 0x305E:  // ぞ
    case 0x3081:  // め
    case 0x3076:  // ぶ
    case 0x307F:  // み
    case 0x3064:  // つ
    case 0x306C:  // ぬ
    case 0x3075:  // ふ
    case 0x3080:  // む
      return true;
    default:
      return false;
  }
}

bool WordSelectionScan::startsWithConjugationNoise(const std::string_view text) {
  static constexpr std::string_view patterns[] = {
      "\xe3\x81\xbe\xe3\x81\x97\xe3\x81\x9f",  // ました
      "\xe3\x81\xbe\xe3\x81\x9b\xe3\x82\x93",  // ません
      "\xe3\x81\xa7\xe3\x81\x97\xe3\x81\x9f",  // でした
      "\xe3\x81\xa7\xe3\x81\x99",              // です
      "\xe3\x81\xbe\xe3\x81\x99",              // ます
  };
  return std::any_of(std::begin(patterns), std::end(patterns),
                     [text](const std::string_view pattern) { return text.substr(0, pattern.size()) == pattern; });
}

// Exact-match colloquial/grammatical contractions that are never useful as standalone
// vocabulary (なくちゃ→ちゃ, じゃ, etc.). Exact, so real words (茶碗/ちゃわん) are not filtered.
// そうに/そうな/そうだ are the ～そう "seeming/appears" auxiliary (心配そうに); their only
// dictionary hit is the rare homophone 僧尼 ("monks and nuns") and no grammar entry covers
// them, so as standalone lookups they are just misleading -- filter them out.
bool WordSelectionScan::isExactNoise(const std::string_view match) {
  static constexpr std::string_view exactNoise[] = {
      "\xe3\x81\xa1\xe3\x82\x83",              // ちゃ
      "\xe3\x81\x98\xe3\x82\x83",              // じゃ
      "\xe3\x81\xa1\xe3\x82\x83\xe3\x81\x86",  // ちゃう
      "\xe3\x81\xa3\xe3\x81\xa6",              // って
      "\xe3\x81\x9d\xe3\x81\x86\xe3\x81\xab",  // そうに
      "\xe3\x81\x9d\xe3\x81\x86\xe3\x81\xaa",  // そうな
      "\xe3\x81\x9d\xe3\x81\x86\xe3\x81\xa0",  // そうだ
  };
  return std::any_of(std::begin(exactNoise), std::end(exactNoise),
                     [match](const std::string_view noise) { return match == noise; });
}

bool WordSelectionScan::isNoiseMatch(const std::string_view text, const size_t matchBytes) {
  const std::string_view match = text.substr(0, matchBytes);
  // A short match made only of noise kana (は, が, には, では); see passesDisplayFilter.
  int chars = 0;
  bool allNoise = true;
  for (size_t pos = 0; pos < match.size() && allNoise;) {
    const auto* at = reinterpret_cast<const unsigned char*>(match.data() + pos);
    const auto* next = at;
    const uint32_t cp = utf8NextCodepoint(&next);
    if (next == at) break;
    pos += static_cast<size_t>(next - at);
    allNoise = isDisplayNoise(cp);
    chars++;
  }
  if (allNoise && chars <= 2) return true;
  return isExactNoise(match) || startsWithConjugationNoise(text);
}

// Examine a matched position the way performLookup() would display it; false = display noise
// (bare particles, conjugation fragments) that should not become a selectable entry.
bool WordSelectionScan::passesDisplayFilter(const size_t allIdx, const int matchChars, const std::string& lookupText,
                                            const size_t matchBytes) const {
  const uint32_t paraIdx = allGlyphs[allIdx].paragraphIndex;

  // Multi-char conjugation suffixes that are never standalone words.
  auto isConjugationNoise = [&]() -> bool {
    std::string matched;
    int mLen = 0;
    for (size_t j = allIdx; j < allGlyphs.size() && mLen < 4; j++) {
      if (allGlyphs[j].paragraphIndex != paraIdx) break;
      encodeUtf8(allGlyphs[j].codepoint, matched);
      mLen++;
    }
    return startsWithConjugationNoise(matched);
  };

  if (!lookupText.empty() && matchBytes > 0) {
    // Filter: a SHORT match whose every char is an individually-noise kana (は, が, には, では)
    // is a stray particle / particle-combo, not a lookup-worthy word. Cap this at <=2 chars: the
    // noise list is a set of single kana, and many real 3-4 char words are built entirely from
    // them -- mimetics like ふんふん/きらきら and words like とても/ところ. Filtering those by the
    // per-char list dropped them from the page (reported: ふんふん skipped). A genuine 3+ char
    // dictionary match is kept.
    bool allNoise = matchChars <= 2;
    for (size_t ci = allIdx; allNoise && ci < allIdx + static_cast<size_t>(matchChars) && ci < allGlyphs.size(); ci++) {
      if (!isDisplayNoise(allGlyphs[ci].codepoint)) {
        allNoise = false;
        break;
      }
    }
    if (allNoise) return false;

    if (isExactNoise(std::string_view(lookupText).substr(0, matchBytes))) return false;
  }
  if (isConjugationNoise()) {
    return false;
  }
  return true;
}
