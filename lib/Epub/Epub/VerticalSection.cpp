#include "VerticalSection.h"

#include <Arduino.h>
#include <FontCacheManager.h>
#include <FontDecompressor.h>
#include <FsHelpers.h>
#include <GaijiText.h>
#include <HalMemory.h>
#include <HalPowerManager.h>
#include <HalStorage.h>
#include <Logging.h>
#include <Memory.h>
#include <Serialization.h>
#include <XmlParserUtils.h>
#include <expat.h>

#include <algorithm>
#include <cstring>
#include <string>

#include "BookFontMap.h"
#include "Epub/RubyGlossary.h"
#include "Epub/VerticalBatch.h"
#include "Epub/blocks/ImageBlock.h"
#include "Epub/converters/ImageDecoderFactory.h"
#include "Epub/converters/ImageDimsProbe.h"
#include "Epub/parsers/XhtmlDoctype.h"
#include "GfxRenderer.h"
#include "ReaderFontScale.h"
#include "VisibleTextUtils.h"

namespace {

// v51: bumped again past every v50 cache -- confirmed on a real device that v50's retry logic ran
// correctly (logged "removing partial cache file" for several broken images) but several STILL
// failed extraction on that same rebuild pass: the zip inflate's 32KB contiguous block was
// competing with the font decompressor's hot-group buffer, still resident from this same
// chapter's column-fitting text measurements. Now frees that buffer immediately before each image
// extraction attempt. A chapter rebuilt under v50 can have images that failed even with the retry
// logic and are now stuck cached as "extraction already tried, still missing" until a fresh
// rebuild gives the fix (more headroom, not just a retry) a chance to actually help. See cache
// format comment below.
// v52: not a format change -- forces a rebuild of vertical caches that were built while the CSS
// rule table was still held resident (see Epub::load): its heap fragmentation made the layout's
// stream reserve fail on long chapters, silently truncating them into sparse pages ON DISK.
// v78: PR #12 (rotated-run loop fix) also fixed encodeCp for supplementary-plane codepoints
// (4-byte UTF-8; previously emitted invalid 3-byte sequences) WITHOUT a bump -- caches built
// before it can hold the broken bytes and must not be reused.
// v80: not a format change -- invalidates best-effort caches built while the resident write
// staging buffer deepened the low-heap dips and dropped glyphs (missing characters ON DISK);
// the transient per-page staging buffer now prevents those drops on rebuild. (The
// early-first-render / mid-build page-turn work layered on top changes no on-disk format, so
// it needs no further bump -- a v80 cache built by this firmware is byte-identical.)
// v99: merge of upstream 1.5.0. Not a format change -- an invalidation. Upstream reworked the
// measurement stack the vertical layout is built on (SD kern classes + ligatures, the advance-table
// fast path, fallback-resolved text font ids), so a v98 cache's stored glyph positions no longer
// match the cell verticalCellPx() re-derives at DRAW time from the new metrics --
// the exact "cell flapping" mismatch that path exists to prevent. The horizontal pipeline
// invalidates for the same reason (SECTION_FILE_VERSION 51); this one must not be forgotten.
// v100: image pages carry their source href.
// v101: image pages built while extraction was failing stored the VIEWPORT box as the image size
// (the displayW/displayH fallback when getDimensions fails). config.useExactDimensions stretches
// the decode to exactly that box, so those pages rendered visibly distorted once the image finally
// became available. Extraction is reliable now (dee87656), so a rebuild records true dimensions.
// v102: aside/figure/figcaption joined isBlockTag (parity with the horizontal parser's
// SECTION_FILE_VERSION 68 bump), so kakomi boxes and figure blocks on those tags now break
// paragraphs and pick up styled-block params. A v101 cache flowed them as inline text.
// v103: no format change -- bumped so every vertical cache re-paginates once with the
// partial-reserve fix, replacing pages that older builds split at random fill levels
// under X3 heap pressure (no manual .crosspoint deletion needed).
// v104: glyph records are fixed-size (textId) with a per-page text pool appended after
// the glyph array; ruby/run strings moved out of VerticalGlyph (~3x smaller page buffers).
// v105: the header includes the vertical column-spacing setting.
// v131: bordered blocks render at all, and their geometry changed with them. No format change.
// CssPropertyFlags::anySet() omitted `border`, so every border-only rule (the EBPAJ `.k-*` set)
// was dropped at parse time and no kakomi box ever recorded a rect. Alongside that: rects are
// inset 0.25em from the text, boxed columns end short of the foot to leave room for the bottom
// rule, and a bordered block is separated from both neighbours by a blank column -- so
// pagination inside and around a box changes too. (127-130 were consumed by intermediate box
// geometries during development; caches carrying those numbers must not be trusted.)
// v134: every page record begins with the source position of its first character
// (VerticalPage::visibleTextOffset), counted the same way the horizontal parser counts it. It is
// what lets a vertical/horizontal switch resolve the reading position by content instead of by
// proportion. Format change: a v131 record starts with the image flag. (132-133 were consumed
// during development by builds that computed those positions wrongly; such records parse cleanly,
// so caches carrying those numbers must not be trusted.)
// v135: bold/italic/bouten now END where their element ends. The close compared the opening
// elementDepth against an already-decremented one, so a style was never popped and ran to the end
// of the chapter -- most visibly a <span class="em-sesame"> putting sesame marks on every
// character after it. Cached pages carry the marks and the pagination they caused.
// v137: an image is rotated only when it fills the page (ImageBlock::fillsPage).
// v138: an anchor table (element id -> visible text offset) follows the page index, so TOC and
// footnote jumps land on their page instead of the chapter's first.
// v139: a rotated run followed by 。、 reserves room for the mark at the head of its cell (117。
// had the 。 drawn over the 7).
// v140: TOC targets are recorded whatever their tag and past the cap, and an anchor that sits
// directly before an image carries ANCHOR_BEFORE_IMAGE, so it resolves to the image's page.
// v141: the header gains the signed character spacing (px added to the step between characters
// down a column), part of cache validation.
// v142: the header gains the right margin (px), which decides how much the first column holds
// back for its ruby.
// v143: no format change. Ellipsis/dash ink boxes match the drawer, a column's slide survives a
// layout batch boundary, and line adjustment squeezes brackets on their white side only;
// caches built before it can hold characters drawn over the one before them.
// v146: no format change. A column squeezed twice (……？) took a second half em from the same
// marks, swallowing a 　 and drawing the next character over a 。, and pushing ？ out split ……
// across columns; cached pages carry either.
// v147: no format change. That second squeeze still took from 。、, measured from their ink
// rather than their cell, and drew the next character over them; oidashi now carries the
// character before a group that may not head a column (た。……, 者……).
// v148: no format change. A chapter applies the stylesheets its linked ones @import (EBPAJ boxes,
// rules and indents), a block holding only an image no longer swallows the styled blocks after it,
// and styled elements nested in a block before its first text merge into it.
// v149: no format change. Content after a merged nested element continues in a block of its own
// with the outer element's params, so a sibling after an inner box is no longer framed with it.
// v150: no format change. Upstream merge: static GIF images are decoded, so a GIF page stores
// the image's own size (and rotation) instead of the full-page placeholder.
// v151: no format change. Group ruby's glyphs after the first carry RUBY_CONTINUE, so the group stays
// in one column and its annotation is set over the whole group; a reading longer than its base and
// what its neighbours may take spaces the base out (JLREQ 3.3), and jukugo with such a reading is
// set as group ruby.
// v152: no format change. An opening bracket after 。 or 、 keeps half an em between them, not a
// whole em (JLREQ 3.1.4). Dash pairs, a number and its unit, and a sign before a number are no longer
// split across columns, a character that may not start a column moves its predecessor across a page
// break too (3.1.7, 3.1.10), and a paragraph's first column honours the book's CSS text-indent.
// v153: no format change. A paragraph that starts a page starts in its first column; when the
// previous paragraph ended at the foot of the last column, the page used to open with a blank one.
// v154: no format change. An opening bracket before a ruby group that moves to the next column moves
// with it, instead of being left at the foot of the column.
// v155: no format change. A chapter cached without block styling on low heap is rebuilt styled once
// an open has more room; chapters cached unstyled before this are rebuilt once.
// v156: no format change. A column oidashi shortened spreads by at most an eighth of an em per gap
// and otherwise ends short of the foot.
// v157: no format change. A paragraph nested in another block whose text ends inside an inline element starts
// its own column again; it used to run on from the previous paragraph.
// v158: no format change. text-align: right/end sets a column at the foot, and auto head/foot margins
// (EBPAJ .block-align-center / -end) centre a block along the column or push it to the foot.
// v159: each glyph records its CSS font-size (scale8). Columns are as wide as their largest text,
// and characters advance down a column by their own size.
// v161: no format change. A column squeezed to pull a character in no longer takes the half em a
// line-head opening bracket has already given up; the next characters printed over the bracket.
// v163: no format change. A mark after an opening bracket, as in （．） or （）, keeps its own em
// instead of closing up into the bracket.
// v164: no format change. First-column ruby room comes from the leftover width and excludes the
// bezel inset, so columns move and ruby stays visible.
// v165: the furigana byte is half the ruby scale when furigana is on (was 1); ruby size
// sets the ruby length, the column gap and the first-column ruby room.
constexpr uint8_t VSECTION_FILE_VERSION = 165;
// Top bit of an anchor's stored offset: no text lies between the anchor and the next image. An
// image page adds no visible characters, so it shares its start offset with the text page after
// it; this is what tells the two apart.
constexpr uint32_t ANCHOR_BEFORE_IMAGE = 0x80000000u;
// Same policy as the horizontal parser (ChapterHtmlSlimParser): <span> ids are converter noise
// (one per Kobo text fragment, thousands per chapter), never link targets; the rest is capped.
constexpr size_t MAX_ANCHORS_PER_CHAPTER = 1024;
// 4KB, not 1KB: chapter builds are SD-latency-bound -- the inflate staging write, the
// staging read-back, and the expat feed each touch the card once per chunk, so quadrupling
// the chunk quarters the transaction count for ~12KB of transient buffers.
constexpr size_t PARSE_BUFFER_SIZE = 4096;

using RubyRun = VerticalParsedText::RubyRun;

// Receives extraction output in document order, one paragraph or image at a time. The extractor
// deliberately has no whole-chapter storage: a real Japanese chapter's text plus its laid-out
// glyph pages runs to megabytes, which can never fit in the ESP32-C3's ~220KB heap (the previous
// accumulate-everything design only worked in the desktop emulator's 8MB heap). See
// VerticalSection.h for the full memory model.
struct ParagraphSink {
  virtual ~ParagraphSink() = default;
  // Takes ownership of the runs; the extractor's buffer is cleared after the call.
  // Consumes the runs' contents (moves the strings out) and clear()s the vector, so the
  // caller's buffer keeps its capacity across paragraphs. continuesPrevious=true means these
  // runs seamlessly continue the previously delivered paragraph (streaming cadence) -- no
  // paragraph break must be recorded before them.
  virtual void onParagraph(std::vector<RubyRun>& runs, bool continuesPrevious) = 0;
  // visibleTextOffset: the source position the image occupies, so its page can be stamped
  // like a text page and the page-start sequence stays non-decreasing for the binary search
  // in getPageForVisibleTextOffset(). An image contributes no visible characters of its own.
  virtual void onImage(const std::string& src, uint32_t visibleTextOffset) = 0;
  // Styled-block boundaries -- a block element whose CSS carries vertical layout parameters
  // (border box, start offset, hanging indent, centering, before/after gaps).
  virtual void onBlockStyleStart(const VerticalBlockParams& /*params*/) {}
  // The open block, before any of its text, takes these params (a nested element merged in or out).
  virtual void onBlockStyleSet(const VerticalBlockParams& /*params*/) {}
  virtual void onBlockStyleEnd() {}
};

struct TextExtractor {
  // Each paragraph is a sequence of RubyRun entries. Unannotated text has
  // empty ruby; annotated text (<ruby>base<rt>reading</rt></ruby>) maps
  // base -> rubyText.
  ParagraphSink* sink = nullptr;

  // Slice deadline for an incremental build (VerticalSection::buildSomeMore): once it passes, the
  // parser is suspended after the current callback and the slice hands the task back. A 4KB parse
  // buffer is about half a second of layout, far too coarse a slice for a menu to open within.
  XML_Parser parser = nullptr;
  uint32_t sliceDeadlineMs = 0;  // 0: no deadline
  bool (*yieldNow)() = nullptr;  // input waiting: end the slice now. Polled at most every 2 ms.
  uint32_t lastYieldPollMs = 0;
  void yieldIfSliceOver() {
    if (sliceDeadlineMs == 0 || !parser) return;
    const uint32_t now = millis();
    bool stop = static_cast<int32_t>(now - sliceDeadlineMs) >= 0;
    if (!stop && yieldNow && now - lastYieldPollMs >= 2) {
      lastYieldPollMs = now;
      stop = yieldNow();
    }
    if (stop) {
      sliceDeadlineMs = 0;  // one stop per slice; expat ignores a second call anyway
      XML_StopParser(parser, XML_TRUE);
    }
  }

  std::vector<RubyRun> currentRuns;
  std::string currentText;
  int blockDepth = 0;
  int skipDepth = -1;

  // Pathological books put an entire chapter in one <p>/<div>. currentText/currentRuns are the
  // only unbounded-by-markup buffers left in extraction, so force a paragraph split once the
  // accumulated text passes this size -- the split hands the text to the sink (which lays out and
  // flushes pages to SD), keeping extraction O(bounded-paragraph) instead of O(chapter). A forced
  // split starts a new column mid-paragraph; harmless compared to the alternative (OOM).
  static constexpr size_t MAX_PARAGRAPH_BYTES = 16 * 1024;

  // Styled-block detection: (selector -> vertical layout params) distilled from the CSS cache.
  // boxOpenedAtDepth is the elementDepth of the styled element while inside one, else -1.
  const std::vector<CssParser::VerticalBlockRule>* blockStyles = nullptr;
  // The text-indent of the block elements open now, innermost last (CSS inherits it). Runs carry it
  // so the layout can indent each paragraph's first column.
  struct IndentLevel {
    int depth;
    uint8_t quarters;
  };
  static constexpr int MAX_INDENT_LEVELS = 16;
  IndentLevel indentLevels[MAX_INDENT_LEVELS] = {};
  int indentCount = 0;
  uint8_t currentIndent() const { return indentCount > 0 ? indentLevels[indentCount - 1].quarters : 0; }
  int boxOpenedAtDepth = -1;
  // Whether the open styled block has had any text yet. Until it has, styled elements nested in it
  // (EBPAJ wraps a rule in indent divs: start-1em > k-solid-top > start-1em) merge into it.
  bool boxHasText = false;
  // The open block's params as merged so far, and as they were before the first merge. When the
  // first merged element closes, its siblings continue in a block with the outer params again.
  VerticalBlockParams openParams;
  VerticalBlockParams preMergeParams;
  int mergedAtDepth = -1;

  // Ruby parsing state
  bool inRuby = false;
  bool inRt = false;
  bool inRp = false;
  std::string rubyBase;
  std::string rubyAnnotation;

  // Position tracking, so a reading position survives a vertical/horizontal switch.
  //
  // visibleTextOffset counts codepoints of visible character data in document order, under the
  // SAME rule the horizontal parser applies (ChapterHtmlSlimParser::characterData): inside
  // <body>, outside head/style/script/title/rp, entity expansions excluded. Both layouts must
  // agree character for character -- the number is only useful because it means the same thing
  // on both sides -- so any change here needs the horizontal counter changed with it.
  //
  // <rt> text IS counted (rp is the excluded one), matching isNonVisibleElement().
  uint32_t visibleTextOffset = 0;
  // The same without <rt> text and whitespace, for the reader's character count.
  uint32_t readableTextChars = 0;
  // Element ids met in the chapter, with the visible text offset where each element starts.
  std::vector<std::pair<std::string, uint32_t>>* anchors = nullptr;
  // The chapter's TOC targets: recorded whatever their tag and past the cap, as the horizontal
  // parser does -- they are the anchors a jump actually asks for.
  const std::vector<std::string>* tocAnchors = nullptr;
  // Anchors (the last N of `anchors`) recorded since the last character that was laid out. If an
  // image comes next, they point at it. Counted rather than compared by offset: dropped inter-tag
  // whitespace advances visibleTextOffset without putting anything on the page.
  size_t anchorsPending = 0;
  bool insideBody = false;
  // Offset of the first character of currentText / rubyBase, captured when each goes from
  // empty to non-empty. That is what a RubyRun is stamped with.
  uint32_t currentTextOffset = 0;
  uint32_t rubyBaseOffset = 0;

  // Stamp where a run begins. Synthetic text (entity expansion, <br/>, a gaiji replacement)
  // occupies no counted source position -- the horizontal parser does not count it either --
  // so a run it opens is attributed to the position the next real character will take.
  void beginTextRunIfEmpty() {
    if (currentText.empty()) currentTextOffset = visibleTextOffset;
  }
  void beginRubyBaseIfEmpty() {
    if (rubyBase.empty()) rubyBaseOffset = visibleTextOffset;
  }

  // Furigana-glossary harvest (owned by the layout sink; see RubyGlossary). Mono-ruby
  // elements (小<rt>こ</rt>林<rt>ばやし</rt>) additionally record the whole-element pair
  // (小林 -> こばやし) so word lookup's whole-word selection can match.
  std::vector<RubyGlossary::Pair>* rubyHarvest = nullptr;
  std::string rubyElemBase;
  std::string rubyElemRuby;
  int rubyElemRunCount = 0;
  // Runs this <ruby> element added, from currentRuns[rubyElemFirstRun] (jukugo, see endElement).
  size_t rubyElemFirstRun = 0;
  size_t rubyElemRuns = 0;

  // Style tracking — each entry records the elementDepth at which
  // bold/italic was activated. On endElement, if we're leaving that
  // depth, pop and flush.
  int elementDepth = 0;

  static constexpr int MAX_STYLE_STACK = 8;
  // One inline style's nesting. This existed three times over -- three counters, three arrays,
  // three copies of the same push/pop arithmetic -- which is how a single off-by-one in the
  // close check shipped in triplicate. Plain ints, so the footprint is exactly what the loose
  // members cost.
  struct StyleStack {
    int depth = 0;
    int openedAt[MAX_STYLE_STACK] = {};
    int size = 0;

    bool active() const { return depth > 0; }
    // Past MAX_STYLE_STACK the open cannot be recorded, so it must not be counted either: a
    // counter with no stack entry to close it stays raised for the rest of the chapter.
    bool canOpen() const { return size < MAX_STYLE_STACK; }
    void open(const int elementDepth) {
      depth++;
      openedAt[size++] = elementDepth;
    }
    // endElement decrements elementDepth before asking, so the element that opened the style
    // sits one level deeper than the value being compared against.
    bool closesHere(const int elementDepth) const { return size > 0 && openedAt[size - 1] - 1 == elementDepth; }
    void close() {
      depth--;
      size--;
    }
  };
  StyleStack boldStack;
  StyleStack italicStack;
  StyleStack emphasisStack;

  // CSS font-size, nested: each sized element's size, as a multiple of the body text, and the depth
  // that opened it. em and % compound through the sized ancestors; px, rem and keywords do not.
  float fontScales[MAX_STYLE_STACK] = {};
  int fontScaleOpenedAt[MAX_STYLE_STACK] = {};
  int fontScaleCount = 0;
  float currentFontScale() const { return fontScaleCount > 0 ? fontScales[fontScaleCount - 1] : 1.0f; }
  void closeFontScaleAt(int depth) {
    if (fontScaleCount > 0 && fontScaleOpenedAt[fontScaleCount - 1] - 1 == depth) {
      flushCurrentText();
      fontScaleCount--;
    }
  }
  // CSS font-family, nested like font-size: the bookfonts slot each element selects.
  uint8_t fontSlots[MAX_STYLE_STACK] = {};
  int fontSlotOpenedAt[MAX_STYLE_STACK] = {};
  int fontSlotCount = 0;
  // The slot a run records: 0 for the reader font, whether inherited or chosen explicitly.
  uint8_t currentFontSlot() const {
    const uint8_t slot = fontSlotCount > 0 ? fontSlots[fontSlotCount - 1] : 0;
    return slot == bookfonts::READER_SLOT ? 0 : slot;
  }
  void closeFontSlotAt(int depth) {
    if (fontSlotCount > 0 && fontSlotOpenedAt[fontSlotCount - 1] - 1 == depth) {
      flushCurrentText();
      fontSlotCount--;
    }
  }
  // This element's own font-family slot, as resolveFontScale() finds its size; 0 when none sets it.
  uint8_t resolveFontSlot(const char* name, const char** atts) const {
    uint8_t slot = 0;
    if (blockStyles && !blockStyles->empty()) {
      const uint32_t tagHash = CssParser::blockSelectorHash(name, strlen(name));
      for (const auto& rule : *blockStyles) {
        if (rule.style.fontSlot == 0 || (rule.tagHash != 0 && rule.tagHash != tagHash)) continue;
        if (rule.classHash != 0 && !hasClassHash(atts, rule.classHash)) continue;
        slot = rule.style.fontSlot;
      }
    }
    CssParser::VerticalBlockStyle own;
    if (inlineBlockStyle(atts, own) && own.fontSlot != 0) slot = own.fontSlot;
    return slot;
  }
  // The size in eighths of the body, snapped as horizontal text snaps it (fontScaleTagForScale).
  uint8_t currentScale8() const {
    const int32_t tag = fontScaleTagForScale(currentFontScale());
    return tag == 0 ? 8 : static_cast<uint8_t>(-tag / 32);
  }
  // This element's own font-size: its rules, then its style="" over them. False when none sets it.
  bool resolveFontScale(const char* name, const char** atts, float& scale, bool& ofParent) const {
    bool found = false;
    if (blockStyles && !blockStyles->empty()) {
      const uint32_t tagHash = CssParser::blockSelectorHash(name, strlen(name));
      for (const auto& rule : *blockStyles) {
        if (rule.style.fontScale32 == 0 || (rule.tagHash != 0 && rule.tagHash != tagHash)) continue;
        if (rule.classHash != 0 && !hasClassHash(atts, rule.classHash)) continue;
        scale = rule.style.fontScale();
        ofParent = rule.style.fontScaleOfParent;
        found = true;
      }
    }
    CssParser::VerticalBlockStyle own;
    if (inlineBlockStyle(atts, own) && own.fontScale32 != 0) {
      scale = own.fontScale();
      ofParent = own.fontScaleOfParent;
      found = true;
    }
    return found;
  }

  bool hasEmphasis() const { return emphasisStack.active(); }

  // Diagnostic: bisects a ~11KB drop seen accumulating within a single furigana-dense paragraph's
  // SAX processing, too large to be explained by RubyRun/string vector growth alone. Call at the
  // top of each SAX callback -- logs only on a drop since the last checkpoint, so a normal chapter
  // stays quiet and only the actual culprit tag/callback prints. Remove once found.
  uint32_t lastCheckpointMaxAlloc = 0;
  void checkHeap(const char* phase, const char* tag = "") {
    const uint32_t now = ESP.getMaxAllocHeap();
    if (lastCheckpointMaxAlloc != 0 && now + 256 < lastCheckpointMaxAlloc) {
      LOG_DBG("VSC", "heap drop at %s(%s): %u -> %u", phase, tag, lastCheckpointMaxAlloc, now);
    }
    lastCheckpointMaxAlloc = now;
  }

  static bool isBoldTag(const char* name) { return strcasecmp(name, "b") == 0 || strcasecmp(name, "strong") == 0; }
  static bool isItalicTag(const char* name) { return strcasecmp(name, "i") == 0 || strcasecmp(name, "em") == 0; }
  uint8_t currentStyle() const {
    uint8_t s = 0;
    if (boldStack.active()) s |= 1;    // EpdFontFamily::BOLD
    if (italicStack.active()) s |= 2;  // EpdFontFamily::ITALIC
    return s;
  }

  static bool isSkipTag(const char* name) {
    return strcasecmp(name, "head") == 0 || strcasecmp(name, "style") == 0 || strcasecmp(name, "script") == 0 ||
           strcasecmp(name, "title") == 0;
  }

  // Shared with the horizontal parser and the KOSync resolver: hidden and pagebreak subtrees are
  // not counted, or vertical offsets would be in different units from the anchors resolved against
  // them -- and hidden text should not be laid out vertically either.
  static bool isSkipSubtree(const char** atts) {
    if (atts == nullptr) return false;
    for (int i = 0; atts[i]; i += 2) {
      const char* value = atts[i + 1] ? atts[i + 1] : "";
      if (VisibleTextUtils::isSkippedSubtreeAttribute(atts[i], value)) return true;
      if (!atts[i + 1]) break;
    }
    return false;
  }

  // std::move()-ing currentText/currentRuns into the sink hands off their heap buffer and leaves
  // the local variable at capacity 0 -- so without a reserve() right after, the NEXT run/paragraph
  // has to regrow from scratch via std::string/vector's own doubling, one malloc+free cycle at a
  // time. For furigana-dense text (ruby annotations on nearly every kanji, e.g. "kyokasho"-style
  // textbook readings) that's dozens to hundreds of tiny alloc/free cycles per paragraph -- exactly
  // the kind of churn that fragments a ~220KB heap. These hints are small requests sized for the
  // common case (a handful of CJK characters / a handful of runs between markup boundaries), not a
  // correctness requirement -- an unusually long run still grows normally via doubling.
  static constexpr size_t TEXT_RESERVE_HINT = 128;  // bytes
  static constexpr size_t RUBY_RESERVE_HINT = 32;   // bytes
  static constexpr size_t RUNS_RESERVE_HINT = 16;   // elements

  // Headroom to leave behind a growth here, so serving it never takes the last usable block.
  static constexpr uint32_t GROWTH_MARGIN = 2048;
  static bool canAllocate(const size_t bytes) {
    return vertical_batch::largestBlockFor(bytes) >= bytes + GROWTH_MARGIN;
  }

  // Appends through the same throwing operator new: a string's growth step (it doubles) is refused
  // up front when the heap cannot hold it. A tight heap drops the text and flags the build as
  // degraded, so the chapter is retried on a later open instead of the device aborting.
  bool droppedTextForHeap = false;
  bool appendChecked(std::string& dst, const char* s, const size_t len) {
    const size_t need = dst.size() + len;
    if (need > dst.capacity() && !canAllocate(std::max(need, dst.capacity() * 2))) {
      droppedTextForHeap = true;
      return false;
    }
    dst.append(s, len);
    return true;
  }

  // std::vector growth and std::string copies in this layer go through the THROWING operator new,
  // which aborts the device under -fno-exceptions rather than returning null (observed: a
  // furigana-dense chapter reached maxAlloc=2548 and aborted inside flushCurrentText's string
  // copy). Draining to the sink first frees every run's text and needs no allocation, so a tight
  // heap costs one extra paragraph continuation instead of a reboot.
  void pushRun(RubyRun&& run) {
    if (currentRuns.size() == currentRuns.capacity() && !canAllocate(currentRuns.capacity() * 2 * sizeof(RubyRun)) &&
        sink && !currentRuns.empty()) {
      sink->onParagraph(currentRuns, midParagraph);
      currentRuns.clear();
      midParagraph = true;
    }
    run.indentQuarters = currentIndent();
    run.scale8 = currentScale8();
    run.fontSlot = currentFontSlot();
    currentRuns.push_back(std::move(run));
  }

  // Jukugo ruby (one reading per character of a compound) where one reading is longer than its
  // character: set as group ruby over the whole compound, as JLREQ 3.3.7 permits and simple-ruby
  // prescribes, rather than spacing that character out on its own.
  void mergeJukugo() {
    const auto chars = [](const std::string& t) {
      return std::count_if(t.begin(), t.end(), [](const char c) { return (static_cast<uint8_t>(c) & 0xC0) != 0x80; });
    };
    const size_t first = rubyElemFirstRun;
    if (rubyElemRuns < 2 || currentRuns.size() != first + rubyElemRuns) return;  // drained mid-element
    bool longer = false;
    for (size_t i = first; i < currentRuns.size(); i++) {
      const RubyRun& r = currentRuns[i];
      if (r.rubyText.empty() || r.style != currentRuns[first].style) return;
      if (chars(r.rubyText) > 2 * chars(r.baseText)) longer = true;
    }
    if (!longer) return;
    RubyRun& head = currentRuns[first];
    for (size_t i = first + 1; i < currentRuns.size(); i++) {
      head.baseText += currentRuns[i].baseText;
      head.rubyText += currentRuns[i].rubyText;
    }
    currentRuns.erase(currentRuns.begin() + static_cast<std::ptrdiff_t>(first + 1), currentRuns.end());
  }

  void flushCurrentText() {
    if (currentText.empty()) return;
    // COPY, don't move, while the heap allows it: moving handed currentText's grown buffer to a
    // transient RubyRun and restarted this one at TEXT_RESERVE_HINT, so every paragraph re-grew it
    // by doubling (alloc-copy-free per step, hundreds of times per chapter) -- the main planter of
    // the persistent fragments that shredded maxAlloc on long single-file books. The copy is a
    // transient that coalesces back; currentText's capacity then lives for the whole build. Under
    // pressure a move is the only safe option: it allocates nothing at all.
    if (canAllocate(currentText.size() + 1)) {
      pushRun(RubyRun{currentText, {}, currentStyle(), hasEmphasis(), currentTextOffset});
      currentText.clear();
      return;
    }
    pushRun(RubyRun{std::move(currentText), {}, currentStyle(), hasEmphasis(), currentTextOffset});
    currentText.clear();
  }

  // Streaming accumulation bounds: hand runs to the sink every ~SOFT_FLUSH_BYTES (or
  // SOFT_FLUSH_RUNS for furigana-dense text) as a seamless paragraph CONTINUATION, instead of
  // buffering whole paragraphs SAX-side. A 238KB single-file novel accumulated 16KB text +
  // its RubyRun copies here per forced-split "paragraph" -- transient peaks and buffer growth
  // that shredded the heap's largest block. With a ~2KB cadence every buffer on this layer
  // stays small and stable for the whole build.
  // More text per batch on PSRAM boards, where the layout then sees further (vertical_batch::kScale).
  static constexpr size_t SOFT_FLUSH_BYTES = 2048 * vertical_batch::kScale;
  static constexpr size_t SOFT_FLUSH_RUNS = 48;
  static_assert(SOFT_FLUSH_BYTES * 2 <= MAX_PARAGRAPH_BYTES, "a soft flush must come well before the paragraph split");
  bool midParagraph = false;

  static bool isAsciiWordByte(const unsigned char c) {
    return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
  }

  // Whether `s` ends mid-token, i.e. inside something the layout must see whole. Byte-level testing is
  // not enough: Japanese books write years in FULLWIDTH digits (１９３８), and U+FF10-U+FF19 encode as
  // EF BC 90..99, whose tail byte is not an ASCII word byte. Cutting there hands the layout two
  // 2-digit batches and each is set as its own tate-chu-yoko pair -- 19 stacked over 38 rather than one
  // rotated run.
  static bool endsMidToken(const std::string& s) {
    if (s.empty()) return false;
    const auto last = static_cast<unsigned char>(s.back());
    if (isAsciiWordByte(last)) return true;
    return s.size() >= 3 && static_cast<unsigned char>(s[s.size() - 3]) == 0xEF &&
           static_cast<unsigned char>(s[s.size() - 2]) == 0xBC && last >= 0x90 && last <= 0x99;
  }

  // paragraphEnds=false streams a partial paragraph: the sink lays it out with no break
  // recorded, and the next emit continues it seamlessly (continuesPrevious=true).
  void emitRuns(const bool paragraphEnds) {
    // A soft flush is a cadence, not a deadline. If the text so far ends inside a Latin word or a number,
    // skip this one and let the next take it: the vertical layout gathers a rotated run only within one
    // batch, so cutting here renders "authority" as "au", a blank cell, then "thority". Deferring is
    // bounded -- the paragraph's own end always flushes -- and the triggers retry on the next character
    // or run.
    //
    // The tail is in currentText, or, when the run-COUNT trigger fires from the </ruby> handler, in the
    // last run already pushed.
    if (!paragraphEnds) {
      const std::string& tail =
          !currentText.empty() ? currentText : (currentRuns.empty() ? currentText : currentRuns.back().baseText);
      if (endsMidToken(tail)) return;
    }
    flushCurrentText();
    if (!currentRuns.empty()) {
      if (sink) {
        // Diagnostic: bisects where a chapter's heap actually drops -- was the paragraph itself
        // already large/run-heavy going INTO onParagraph (accumulation phase, this SAX callback
        // layer), or does the drop happen INSIDE onParagraph (stream-building/layout phase,
        // VerticalParsedText)? Remove once the sparse-page root cause is found.
        size_t totalBytes = 0;
        for (const auto& r : currentRuns) totalBytes += r.baseText.size() + r.rubyText.size();
        LOG_DBG("VSC", "flushParagraph: %u runs, %u bytes, maxAlloc=%u before onParagraph",
                static_cast<unsigned>(currentRuns.size()), static_cast<unsigned>(totalBytes), ESP.getMaxAllocHeap());
        // By reference: onParagraph moves the individual runs' strings out and clear()s the
        // vector, handing its capacity back -- currentRuns keeps one stable buffer for the
        // whole build instead of re-growing from RUNS_RESERVE_HINT every paragraph.
        sink->onParagraph(currentRuns, midParagraph);
        LOG_DBG("VSC", "flushParagraph: maxAlloc=%u after onParagraph", ESP.getMaxAllocHeap());
      }
      currentRuns.clear();
      midParagraph = !paragraphEnds;
    } else if (paragraphEnds) {
      midParagraph = false;
    }
  }

  void flushParagraph() { emitRuns(true); }

  static bool isBlockTag(const char* name) {
    static constexpr const char* blockTags[] = {"p",       "div",     "h1",    "h2",     "h3",
                                                "h4",      "h5",      "h6",    "li",     "blockquote",
                                                "section", "article", "aside", "figure", "figcaption"};
    for (const auto* tag : blockTags) {
      if (strcasecmp(name, tag) == 0) return true;
    }
    return false;
  }

  // Merge every matching styled-block entry for this element into params. Supports the selector
  // forms the CSS map stores: "tag", ".class", "tag.class" (case-insensitive, class-attr token
  // match). Returns true if anything matched.
  bool resolveBlockStyle(const char* name, const char** atts, VerticalBlockParams& params) const {
    bool matched = false;
    if (blockStyles && !blockStyles->empty()) matched = resolveRules(name, atts, params);
    // The element's own style="" goes over its rules.
    CssParser::VerticalBlockStyle own;
    if (inlineBlockStyle(atts, own) && own.any()) {
      matched = true;
      applyBlockStyle(own, params);
    }
    return matched;
  }

  bool resolveRules(const char* name, const char** atts, VerticalBlockParams& params) const {
    // The element's tag and class tokens, hashed once; rules match on the same hashes.
    const uint32_t tagHash = CssParser::blockSelectorHash(name, strlen(name));
    constexpr int MAX_CLASSES = 16;
    uint32_t classHashes[MAX_CLASSES];
    int classCount = 0;
    for (int i = 0; atts && atts[i]; i += 2) {
      if (strcasecmp(atts[i], "class") != 0 || !atts[i + 1]) continue;
      const char* val = atts[i + 1];
      while (*val && classCount < MAX_CLASSES) {
        while (*val == ' ') val++;
        const char* start = val;
        while (*val && *val != ' ') val++;
        if (val > start) classHashes[classCount++] = CssParser::blockSelectorHash(start, val - start);
      }
    }
    bool matched = false;
    for (const auto& rule : *blockStyles) {
      if (rule.tagHash != 0 && rule.tagHash != tagHash) continue;
      if (rule.classHash != 0 &&
          std::find(classHashes, classHashes + classCount, rule.classHash) == classHashes + classCount) {
        continue;
      }
      matched = true;
      applyBlockStyle(rule.style, params);
    }
    return matched;
  }

  static void applyBlockStyle(const CssParser::VerticalBlockStyle& vs, VerticalBlockParams& params) {
    if (vs.startEm > 0) params.startEm = vs.startEm;
    if (vs.beforeEm > 0) params.beforeEm = vs.beforeEm;
    if (vs.afterEm > 0) params.afterEm = vs.afterEm;
    if (vs.hangEm > 0) params.hangEm = vs.hangEm;
    if (vs.alignCenter || vs.alignEnd) {  // a later text-align replaces the earlier one
      params.alignCenter = vs.alignCenter;
      params.alignEnd = vs.alignEnd;
    }
    if (vs.blockAlign == CssParser::VERTICAL_BLOCK_CENTER) params.blockAlign = VerticalBlockParams::BlockAlign::Center;
    if (vs.blockAlign == CssParser::VERTICAL_BLOCK_END) params.blockAlign = VerticalBlockParams::BlockAlign::End;
    if (vs.borderEdges != 0) params.borderEdges = vs.borderEdges;
  }

  // The element's style="" attribute, as the vertical engine reads styles. False without one.
  static bool inlineBlockStyle(const char** atts, CssParser::VerticalBlockStyle& out) {
    for (int i = 0; atts && atts[i]; i += 2) {
      if (strcasecmp(atts[i], "style") != 0 || !atts[i + 1] || !*atts[i + 1]) continue;
      out = CssParser::verticalBlockStyleOf(CssParser::parseInlineStyle(atts[i + 1]));
      return true;
    }
    return false;
  }

  // This element's own text-indent, in quarter ems (capped at the 7 bits a character carries). False
  // when no rule sets it, so it inherits its parent's.
  bool resolveIndent(const char* name, const char** atts, uint8_t& quarters) const {
    const auto toQuarters = [](const float em) { return static_cast<uint8_t>(std::min(127.0f, em * 4 + 0.5f)); };
    // The element's own style="" wins over its rules.
    CssParser::VerticalBlockStyle own;
    if (inlineBlockStyle(atts, own) && own.indentEm >= 0) {
      quarters = toQuarters(own.indentEm);
      return true;
    }
    if (!blockStyles || blockStyles->empty()) return false;
    const uint32_t tagHash = CssParser::blockSelectorHash(name, strlen(name));
    bool found = false;
    for (const auto& rule : *blockStyles) {
      if (rule.style.indentEm < 0 || (rule.tagHash != 0 && rule.tagHash != tagHash)) continue;
      if (rule.classHash != 0 && !hasClassHash(atts, rule.classHash)) continue;
      quarters = toQuarters(rule.style.indentEm);
      found = true;
    }
    return found;
  }

  static bool hasClassHash(const char** atts, const uint32_t hash) {
    for (int i = 0; atts && atts[i]; i += 2) {
      if (strcasecmp(atts[i], "class") != 0 || !atts[i + 1]) continue;
      const char* val = atts[i + 1];
      while (*val) {
        while (*val == ' ') val++;
        const char* start = val;
        while (*val && *val != ' ') val++;
        if (val > start && CssParser::blockSelectorHash(start, val - start) == hash) return true;
      }
    }
    return false;
  }

  static bool hasClass(const char** atts, const char* cls) {
    if (!atts) return false;
    for (int i = 0; atts[i]; i += 2) {
      if (strcasecmp(atts[i], "class") == 0 && atts[i + 1]) {
        const char* val = atts[i + 1];
        const size_t clsLen = strlen(cls);
        while (*val) {
          while (*val == ' ') val++;
          if (strncasecmp(val, cls, clsLen) == 0 && (val[clsLen] == ' ' || val[clsLen] == '\0')) return true;
          while (*val && *val != ' ') val++;
        }
      }
    }
    return false;
  }

  static void XMLCALL startElement(void* userData, const char* name, const char** atts) {
    auto* self = static_cast<TextExtractor*>(userData);
    self->checkHeap("startElement", name);
    self->yieldIfSliceOver();
    self->elementDepth++;
    if (self->skipDepth >= 0) {
      self->skipDepth++;
      return;
    }
    if (isSkipTag(name) || isSkipSubtree(atts)) {
      // Before the insideBody flag: a hidden <body> stays outside it, or the skipDepth path in
      // endElement() would return before the body reset and count trailing text as visible.
      self->skipDepth = 1;
      return;
    }
    if (strcasecmp(name, "body") == 0) self->insideBody = true;
    if (self->anchors) {
      const bool general = strcasecmp(name, "span") != 0 && self->anchors->size() < MAX_ANCHORS_PER_CHAPTER;
      const bool hasToc = self->tocAnchors && !self->tocAnchors->empty();
      if (general || hasToc) {
        for (int i = 0; atts[i]; i += 2) {
          if (strcmp(atts[i], "id") != 0 || atts[i + 1][0] == '\0') continue;
          if (general ||
              std::find(self->tocAnchors->begin(), self->tocAnchors->end(), atts[i + 1]) != self->tocAnchors->end()) {
            self->anchors->emplace_back(atts[i + 1], self->visibleTextOffset);
            self->anchorsPending++;
          }
          break;
        }
      }
    }
    if (self->boxOpenedAtDepth >= 0 && !self->boxHasText) {
      VerticalBlockParams params;
      if (self->resolveBlockStyle(name, atts, params) && params.any()) {
        LOG_DBG("VSC", "styled block merge: <%s> start=%.1f hang=%.1f edges=0x%X", name, params.startEm, params.hangEm,
                params.borderEdges);
        if (self->mergedAtDepth < 0) {
          self->preMergeParams = self->openParams;
          self->mergedAtDepth = self->elementDepth;
        }
        mergeBlockParams(self->openParams, params);
        if (self->sink) self->sink->onBlockStyleSet(self->openParams);
      }
    } else if (self->boxOpenedAtDepth < 0) {
      VerticalBlockParams params;
      if (self->resolveBlockStyle(name, atts, params) && params.any()) {
        self->flushParagraph();
        LOG_DBG(
            "VSC",
            "styled block open: <%s> start=%.1f hang=%.1f before=%.1f after=%.1f center=%d end=%d block=%d edges=0x%X",
            name, params.startEm, params.hangEm, params.beforeEm, params.afterEm, params.alignCenter, params.alignEnd,
            static_cast<int>(params.blockAlign), params.borderEdges);
        if (self->sink) self->sink->onBlockStyleStart(params);
        self->boxOpenedAtDepth = self->elementDepth;
        self->boxHasText = false;
        self->openParams = params;
        self->mergedAtDepth = -1;
      }
    }
    if (isBlockTag(name)) {
      if (self->blockDepth == 0) {
        self->flushParagraph();
      }
      self->blockDepth++;
      uint8_t quarters = 0;
      if (self->indentCount < MAX_INDENT_LEVELS && self->resolveIndent(name, atts, quarters)) {
        // Text before it keeps the indent it was written under.
        if (quarters != self->currentIndent()) self->flushCurrentText();
        self->indentLevels[self->indentCount++] = {self->elementDepth, quarters};
      }
    }
    if (strcasecmp(name, "ruby") == 0) {
      self->flushCurrentText();
      self->inRuby = true;
      self->rubyBase.clear();
      self->rubyBase.reserve(RUBY_RESERVE_HINT);
      self->rubyAnnotation.clear();
      self->rubyAnnotation.reserve(RUBY_RESERVE_HINT);
      self->rubyElemBase.clear();
      self->rubyElemRuby.clear();
      self->rubyElemRunCount = 0;
      self->rubyElemFirstRun = self->currentRuns.size();
      self->rubyElemRuns = 0;
    } else if (strcasecmp(name, "rt") == 0) {
      self->inRt = true;
      self->rubyAnnotation.clear();
      self->rubyAnnotation.reserve(RUBY_RESERVE_HINT);
    } else if (strcasecmp(name, "rp") == 0) {
      self->inRp = true;
    }
    {
      float scale = 0;
      bool ofParent = false;
      // Annotation size is fixed relative to its base, so <rt>/<rp> sizes are ignored.
      if (!self->inRt && !self->inRp && self->fontScaleCount < MAX_STYLE_STACK &&
          self->resolveFontScale(name, atts, scale, ofParent)) {
        // Before the change, so the run built so far keeps the OLD size.
        self->flushCurrentText();
        self->fontScales[self->fontScaleCount] = ofParent ? self->currentFontScale() * scale : scale;
        self->fontScaleOpenedAt[self->fontScaleCount] = self->elementDepth;
        self->fontScaleCount++;
      }
      if (!self->inRt && !self->inRp && self->fontSlotCount < MAX_STYLE_STACK) {
        const uint8_t slot = self->resolveFontSlot(name, atts);
        if (slot != 0) {
          self->flushCurrentText();
          self->fontSlots[self->fontSlotCount] = slot;
          self->fontSlotOpenedAt[self->fontSlotCount] = self->elementDepth;
          self->fontSlotCount++;
        }
      }
    }
    if (isBoldTag(name) || hasClass(atts, "bold")) {
      if (self->boldStack.canOpen()) {
        // Before the change, so the run built so far is closed under the OLD style. A full
        // stack changes nothing, so it must not split the run either.
        self->flushCurrentText();
        self->boldStack.open(self->elementDepth);
      }
    }
    if (isItalicTag(name) || hasClass(atts, "italic")) {
      if (self->italicStack.canOpen()) {
        // Before the change, so the run built so far is closed under the OLD style. A full
        // stack changes nothing, so it must not split the run either.
        self->flushCurrentText();
        self->italicStack.open(self->elementDepth);
      }
    }
    if (hasClass(atts, "em-sesame") || hasClass(atts, "em-dot") || hasClass(atts, "em-circle") ||
        hasClass(atts, "em-sesame-open") || hasClass(atts, "em-dot-open") || hasClass(atts, "em-circle-open") ||
        hasClass(atts, "em-triangle") || hasClass(atts, "em-double-circle")) {
      if (self->emphasisStack.canOpen()) {
        // Before the change, so the run built so far is closed under the OLD style. A full
        // stack changes nothing, so it must not split the run either.
        self->flushCurrentText();
        self->emphasisStack.open(self->elementDepth);
      }
    }
    if (strcasecmp(name, "img") == 0 || strcasecmp(name, "image") == 0) {
      const char* src = nullptr;
      const char* alt = nullptr;
      if (atts) {
        for (int i = 0; atts[i]; i += 2) {
          if (strcasecmp(atts[i], "src") == 0 || strcasecmp(atts[i], "xlink:href") == 0) {
            if (!src) src = atts[i + 1];
          } else if (strcasecmp(atts[i], "alt") == 0) {
            alt = atts[i + 1];
          }
        }
      }
      if (hasClass(atts, "gaiji")) {
        // Gaiji: a tiny inline image standing in for a rare glyph mid-sentence.
        // Routing it through onImage would split the paragraph and insert a
        // near-empty full image page per gaiji; keep the text flowing with
        // replacement text instead (alt / filename codepoint / geta mark).
        self->beginTextRunIfEmpty();
        self->anchorsPending = 0;
        self->currentText += gaijiReplacementText(src ? src : "", alt ? alt : "");
      } else if (src && src[0] != '\0') {
        // Complete the paragraph built so far, then emit the image in document order. (For the
        // rare mid-paragraph image this places the partial text before the image, where the old
        // accumulate-then-interleave code placed the image before the whole paragraph; identical
        // for the usual block-level images.)
        self->flushParagraph();
        if (self->anchors) {
          // Every anchor recorded since the last laid-out character points at this image. Stamp it
          // with the image's own offset, which is what its page starts at.
          const size_t total = self->anchors->size();
          for (size_t i = total - std::min(self->anchorsPending, total); i < total; i++) {
            (*self->anchors)[i].second = self->visibleTextOffset | ANCHOR_BEFORE_IMAGE;
          }
        }
        self->anchorsPending = 0;
        if (self->sink) self->sink->onImage(std::string(src), self->visibleTextOffset);
      }
    }
    if (strcasecmp(name, "br") == 0 || strcasecmp(name, "br/") == 0) {
      if (!self->inRuby) {
        self->anchorsPending = 0;  // a blank line is laid out
        self->beginTextRunIfEmpty();
        self->currentText.push_back('\n');
      }
    }
  }

  static void XMLCALL endElement(void* userData, const char* name) {
    auto* self = static_cast<TextExtractor*>(userData);
    self->checkHeap("endElement", name);
    self->yieldIfSliceOver();
    self->elementDepth--;
    if (self->skipDepth > 0) {
      self->skipDepth--;
      if (self->skipDepth == 0) self->skipDepth = -1;
      return;
    }
    // Mirrors the set in startElement, and ChapterHtmlSlimParser's own reset. Anything after
    // </body> occupies no visible position, and the two counters only mean the same thing while
    // they agree on where the body ends.
    if (strcasecmp(name, "body") == 0) self->insideBody = false;
    if (self->mergedAtDepth >= 0 && self->elementDepth == self->mergedAtDepth - 1) {
      // The merged element closes: what follows belongs to the outer element alone.
      self->mergedAtDepth = -1;
      self->openParams = self->preMergeParams;
      if (self->boxHasText) {
        self->flushParagraph();
        VerticalBlockParams rest = self->preMergeParams;
        rest.beforeEm = 0;  // the same element continuing, not a new block to set apart
        if (self->sink) {
          self->sink->onBlockStyleEnd();
          self->sink->onBlockStyleStart(rest);
        }
        self->boxHasText = false;
      } else if (self->sink) {
        self->sink->onBlockStyleSet(self->openParams);
      }
    }
    if (self->boxOpenedAtDepth >= 0 && self->elementDepth == self->boxOpenedAtDepth - 1) {
      self->flushParagraph();
      if (self->sink) self->sink->onBlockStyleEnd();
      self->boxOpenedAtDepth = -1;
      self->mergedAtDepth = -1;
    }
    if (strcasecmp(name, "rp") == 0) {
      self->inRp = false;
      return;
    }
    if (strcasecmp(name, "rt") == 0) {
      self->inRt = false;
      // Emit a RubyRun for the base text accumulated so far with this annotation.
      if (!self->rubyBase.empty()) {
        if (self->rubyHarvest) {
          // Glossary harvest BEFORE the moves below consume the strings.
          RubyGlossary::collect(*self->rubyHarvest, self->rubyBase, self->rubyAnnotation);
          self->rubyElemBase += self->rubyBase;
          self->rubyElemRuby += self->rubyAnnotation;
          self->rubyElemRunCount++;
        }
        self->pushRun(RubyRun{std::move(self->rubyBase), std::move(self->rubyAnnotation), self->currentStyle(),
                              self->hasEmphasis(), self->rubyBaseOffset});
        self->rubyElemRuns++;
        self->rubyBase.clear();
        self->rubyBase.reserve(RUBY_RESERVE_HINT);
      }
      self->rubyAnnotation.clear();
      self->rubyAnnotation.reserve(RUBY_RESERVE_HINT);
      return;
    }
    if (strcasecmp(name, "ruby") == 0) {
      // Flush any remaining base text that had no <rt> (malformed markup).
      if (!self->rubyBase.empty()) {
        self->pushRun(
            RubyRun{std::move(self->rubyBase), {}, self->currentStyle(), self->hasEmphasis(), self->rubyBaseOffset});
        self->rubyBase.clear();
        self->rubyBase.reserve(RUBY_RESERVE_HINT);
      }
      // Mono-ruby element (per-character <rt>s): also record the whole-element pair so
      // whole-word lookups (小林) match, not just per-character ones (小, 林).
      if (self->rubyHarvest && self->rubyElemRunCount >= 2) {
        RubyGlossary::collect(*self->rubyHarvest, self->rubyElemBase, self->rubyElemRuby);
      }
      self->rubyElemBase.clear();
      self->rubyElemRuby.clear();
      self->rubyElemRunCount = 0;
      self->mergeJukugo();
      self->inRuby = false;
      // Furigana-dense text accumulates many small runs without currentText ever growing;
      // stream them onward at the same cadence as the byte bound (see SOFT_FLUSH_RUNS).
      if (self->currentRuns.size() >= SOFT_FLUSH_RUNS) self->emitRuns(false);
      self->closeFontScaleAt(self->elementDepth);
      self->closeFontSlotAt(self->elementDepth);
      return;
    }
    self->closeFontScaleAt(self->elementDepth);
    self->closeFontSlotAt(self->elementDepth);
    if (self->boldStack.closesHere(self->elementDepth)) {
      self->flushCurrentText();
      self->boldStack.close();
    }
    if (self->italicStack.closesHere(self->elementDepth)) {
      self->flushCurrentText();
      self->italicStack.close();
    }
    if (self->emphasisStack.closesHere(self->elementDepth)) {
      self->flushCurrentText();
      self->emphasisStack.close();
    }
    if (isBlockTag(name)) {
      if (self->indentCount > 0 && self->indentLevels[self->indentCount - 1].depth - 1 == self->elementDepth) {
        self->flushCurrentText();
        self->indentCount--;
      }
      self->blockDepth--;
      if (self->blockDepth <= 0) {
        self->blockDepth = 0;
        self->flushParagraph();
      } else {
        // A nested block ends its paragraph too. The source newline after </p> cannot be relied on: it
        // is dropped as leading whitespace when the text ended inside an inline element (Kobo books
        // wrap every sentence in a span). Also clears midParagraph after a streaming drain.
        self->flushParagraph();
      }
    }
  }

  static void XMLCALL characterData(void* userData, const char* s, int len) {
    auto* self = static_cast<TextExtractor*>(userData);
    self->checkHeap("characterData");
    self->yieldIfSliceOver();
    // Position bookkeeping first, and independent of every layout-side early return below:
    // the count must track the DOCUMENT, not what this layout chooses to render. Dropped
    // inter-tag whitespace and text past a forced split still occupy source positions, and
    // the horizontal parser counts them.
    const uint32_t offsetOfThisRun = self->visibleTextOffset;
    if (self->insideBody && self->skipDepth < 0 && !self->inRp) {
      const auto* p = reinterpret_cast<const unsigned char*>(s);
      const auto* end = p + len;
      while (p < end) {
        // Advance one UTF-8 sequence: a lead byte plus its continuation bytes.
        const auto* seq = p;
        p++;
        while (p < end && (*p & 0xC0) == 0x80) p++;
        self->visibleTextOffset++;
        // The only whitespace the count leaves out: ASCII, U+00A0 and U+3000.
        const bool whitespace = *seq == ' ' || *seq == '\t' || *seq == '\n' || *seq == '\r' ||
                                (p - seq == 2 && seq[0] == 0xC2 && seq[1] == 0xA0) ||
                                (p - seq == 3 && seq[0] == 0xE3 && seq[1] == 0x80 && seq[2] == 0x80);
        if (!self->inRt && !whitespace) self->readableTextChars++;
      }
    }
    if (self->skipDepth >= 0) return;
    if (self->inRp) return;
    if (self->inRt) {
      self->anchorsPending = 0;
      self->appendChecked(self->rubyAnnotation, s, static_cast<size_t>(len));
    } else if (self->inRuby) {
      self->anchorsPending = 0;
      if (self->boxOpenedAtDepth >= 0) self->boxHasText = true;  // a ruby word is the block's text too
      if (self->rubyBase.empty()) self->rubyBaseOffset = offsetOfThisRun;
      self->appendChecked(self->rubyBase, s, static_cast<size_t>(len));
    } else {
      // Forced split for markup-less mega-paragraphs; see MAX_PARAGRAPH_BYTES. (Not applied
      // inside <ruby> -- ruby runs are a handful of characters by nature.)
      if (self->currentText.size() + static_cast<size_t>(len) > MAX_PARAGRAPH_BYTES) {
        LOG_DBG("VSC", "MAX_PARAGRAPH_BYTES forced split at %u bytes", static_cast<unsigned>(self->currentText.size()));
        self->flushParagraph();
      }
      // Drop inter-tag whitespace (the "\n" text nodes between <p>/<div> in pretty-printed
      // xhtml): laid out as real paragraphs they produced phantom blank pages -- e.g. an
      // empty page BEFORE a cover chapter's image page. Only leading whitespace is dropped;
      // intentional blank lines arrive as explicit '\n' from <br/> in startElement, and
      // whitespace inside running text lands with currentText already non-empty.
      if (self->currentText.empty()) {
        int firstInk = 0;
        while (firstInk < len &&
               (s[firstInk] == '\n' || s[firstInk] == '\r' || s[firstInk] == '\t' || s[firstInk] == ' ')) {
          firstInk++;
        }
        if (firstInk == len) return;
        if (self->boxOpenedAtDepth >= 0) self->boxHasText = true;
        s += firstInk;
        len -= firstInk;
        // The dropped whitespace was counted above, so the surviving text starts that many
        // codepoints later. All of it is ASCII, so bytes and codepoints agree here.
        self->currentTextOffset = offsetOfThisRun + static_cast<uint32_t>(firstInk);
      }
      self->anchorsPending = 0;  // text that is laid out
      if (!self->appendChecked(self->currentText, s, static_cast<size_t>(len))) {
        // Hand the buffered text on (frees it, allocates nothing) and try once more before dropping.
        self->emitRuns(false);
        self->appendChecked(self->currentText, s, static_cast<size_t>(len));
      }
      // Streaming cadence: hand the buffered text onward as a seamless continuation well
      // before it grows large (see SOFT_FLUSH_BYTES).
      if (self->currentText.size() >= SOFT_FLUSH_BYTES) self->emitRuns(false);
    }
  }

  static void XMLCALL defaultHandler(void* userData, const char* s, int len) {
    if (len >= 4 && s[0] == '&') {
      auto* self = static_cast<TextExtractor*>(userData);
      std::string entity(s, static_cast<size_t>(len));
      std::string resolved;
      if (entity == "&nbsp;") {
        resolved = " ";
      } else if (entity == "&mdash;") {
        resolved = "\xe2\x80\x94";
      } else if (entity == "&ndash;") {
        resolved = "\xe2\x80\x93";
      } else if (entity == "&hellip;") {
        resolved = "\xe2\x80\xa6";
      } else if (entity == "&amp;") {
        resolved = "&";
      } else if (entity == "&lt;") {
        resolved = "<";
      } else if (entity == "&gt;") {
        resolved = ">";
      } else if (entity == "&quot;") {
        resolved = "\"";
      } else if (entity == "&apos;") {
        resolved = "'";
      } else {
        return;
      }

      if (self->inRp) return;
      self->anchorsPending = 0;
      if (self->inRt) {
        self->rubyAnnotation.append(resolved);
      } else if (self->inRuby) {
        self->beginRubyBaseIfEmpty();
        self->rubyBase.append(resolved);
      } else {
        self->beginTextRunIfEmpty();
        self->currentText.append(resolved);
      }
    }
  }
};

}  // namespace

namespace {

// ---- Page (de)serialization (cache format v37) -----------------------------------------------
// File layout:
//   header: u8 version, i32 fontId, u16 viewportWidth, u16 viewportHeight, u8 lineSpacing,
//           u8 furigana, i8 characterSpacing, u16 rightMargin, u16 pageCount, u32 indexOffset (pageCount/indexOffset
//           patched post-stream)
//   page records (variable length, written as pages are laid out)
//   footer at indexOffset: pageCount x u32 file offset of each page record
// The footer lets loadSectionFile() open a chapter by reading only the header + 4 bytes/page,
// and getPage() seek straight to one page -- pages are never all resident in RAM.

// The glyph and box field lists below are visited by BOTH the writer and the reader, so their order
// is defined exactly once. Two hand-maintained lists desync every record in the file on any
// divergence, and the bytes still parse, so the version stamp gives no warning -- pages simply come
// back scrambled. G is const on the write side, mutable on the read side.
struct PodReadArchive {
  HalFile& file;
  template <typename T>
  void operator()(T& v) {
    serialization::readPod(file, v);
  }
};
template <typename Sink>
struct PodWriteArchive {
  Sink& file;
  template <typename T>
  void operator()(const T& v) {
    serialization::writePod(file, v);
  }
};

// G is const on the write side, mutable on the read side.
template <typename Ar, typename G>
void visitGlyphFields(Ar& ar, G& g) {
  // The record keeps its full-width fields; VerticalGlyph packs some into bit-fields, which cannot
  // be bound to the archive's references, so they pass through locals.
  uint32_t codepoint = g.codepoint;
  uint16_t column = g.column;
  uint16_t row = g.row;
  uint32_t paragraphIndex = g.paragraphIndex;
  uint8_t renderKind = g.renderKind;
  uint8_t style = g.style;
  bool emphasis = g.emphasis;
  uint8_t lineHeadFlush = g.lineHeadFlush;
  uint8_t scale8 = g.scale8;
  uint8_t fontSlot = g.fontSlot;
  ar(codepoint);
  ar(column);
  ar(row);
  ar(g.x);
  ar(g.y);
  ar(paragraphIndex);
  ar(g.byteOffset);
  ar(renderKind);
  ar(style);
  ar(emphasis);
  ar(lineHeadFlush);
  ar(scale8);
  ar(fontSlot);
  ar(g.textId);
  if constexpr (!std::is_const_v<G>) {
    g.codepoint = codepoint;
    g.column = static_cast<uint8_t>(column);
    g.row = static_cast<uint8_t>(row);
    g.paragraphIndex = paragraphIndex;
    g.renderKind = renderKind;
    g.style = style;
    g.emphasis = emphasis;
    g.lineHeadFlush = lineHeadFlush;
    g.scale8 = scale8;
    g.fontSlot = fontSlot;
  }
}

template <typename Ar, typename R>
void visitBoxFields(Ar& ar, R& r) {
  ar(r.x);
  ar(r.y);
  ar(r.w);
  ar(r.h);
  ar(r.edges);
}

// Sink is HalFile (direct, the historical path) or serialization::BufWriter
// (whole page into RAM, flushed with one file.write) -- identical byte layout.
template <typename Sink>
bool writePage(Sink& file, const VerticalPage& page) {
  // First field, before the image/text split, so every page record carries it. Lets the reader
  // learn the current page's source position from the page it already loaded, with no extra
  // seek per turn (the reverse direction uses the index table -- see readPageStartOffsets).
  serialization::writePod(file, page.visibleTextOffset);
  const bool isImg = page.isImagePage();
  serialization::writePod(file, isImg);
  if (isImg) {
    serialization::writeString(file, page.imagePath);
    serialization::writeString(file, page.imageSrcPath);
    serialization::writePod(file, page.imageWidth);
    serialization::writePod(file, page.imageHeight);
    serialization::writePod(file, page.imageRotated);
    return true;
  }
  const auto glyphCount = static_cast<uint32_t>(page.glyphs.size());
  serialization::writePod(file, glyphCount);
  serialization::writePod(file, page.columnCount);
  serialization::writePod(file, page.rowsPerColumn);

  // Boxed-block border rects (v63+). Bounded small (a page holds at most a handful of boxes).
  const auto boxCount = static_cast<uint8_t>(std::min<size_t>(page.boxes.size(), 8));
  serialization::writePod(file, boxCount);
  PodWriteArchive<Sink> ar{file};
  for (uint8_t bi = 0; bi < boxCount; bi++) visitBoxFields(ar, page.boxes[bi]);

  for (const auto& g : page.glyphs) visitGlyphFields(ar, g);

  // Per-page text pool (v104): ruby annotations and run strings, referenced by textId.
  const auto textCount = static_cast<uint16_t>(page.texts.size());
  serialization::writePod(file, textCount);
  for (const auto& t : page.texts) {
    // Clamp instead of wrapping: a >64KB entry is impossible today (runs are bounded by the
    // 16KB paragraph cap), but a wrapped uint16_t would silently desync the record.
    const auto len = static_cast<uint16_t>(std::min<size_t>(t.size(), 0xFFFF));
    serialization::writePod(file, len);
    if (len > 0) {
      file.write(reinterpret_cast<const uint8_t*>(t.data()), len);
    }
  }
  return true;
}

// A read can fail two ways that callers must treat DIFFERENTLY: HeapRefused is transient (the
// glyph vector could not be reserved on the current low heap) and the on-disk record is fine,
// so the caller must NOT invalidate the cache -- retry later. Corrupt means the bytes are bad
// and a rebuild is warranted. Collapsing both to a bool let a momentary heap dip nuke a valid
// cache and trigger an expensive rebuild loop.
enum class ReadResult { Ok, HeapRefused, Corrupt };

ReadResult readPage(HalFile& file, VerticalPage& page) {
  serialization::readPod(file, page.visibleTextOffset);
  page.glyphs.clear();
  page.boxes.clear();
  page.texts.clear();
  page.imagePath.clear();
  page.imageSrcPath.clear();

  bool isImg = false;
  serialization::readPod(file, isImg);
  if (isImg) {
    serialization::readString(file, page.imagePath);
    serialization::readString(file, page.imageSrcPath);
    serialization::readPod(file, page.imageWidth);
    serialization::readPod(file, page.imageHeight);
    serialization::readPod(file, page.imageRotated);
    return page.imagePath.empty() ? ReadResult::Corrupt : ReadResult::Ok;
  }

  uint32_t glyphCount;
  serialization::readPod(file, glyphCount);
  serialization::readPod(file, page.columnCount);
  serialization::readPod(file, page.rowsPerColumn);

  uint8_t boxCount = 0;
  serialization::readPod(file, boxCount);
  if (boxCount > 8) {
    LOG_ERR("VSC", "Corrupt page record: %u boxes", boxCount);
    return ReadResult::Corrupt;
  }
  page.boxes.reserve(boxCount);
  PodReadArchive ar{file};
  for (uint8_t bi = 0; bi < boxCount; bi++) {
    VerticalBoxRect r;
    visitBoxFields(ar, r);
    page.boxes.push_back(r);
  }

  // One page is bounded by screen geometry (a few hundred cells); a corrupt count must not
  // drive a huge reserve on a heap that can't take it.
  constexpr uint32_t MAX_GLYPHS_PER_PAGE = 4096;
  if (glyphCount > MAX_GLYPHS_PER_PAGE) {
    LOG_ERR("VSC", "Corrupt page record: %u glyphs", glyphCount);
    return ReadResult::Corrupt;
  }
  // reserve() throws-and-ABORTS under -fno-exceptions; verify the block actually exists
  // first. A corrupt count within the format bound can still demand ~80KB -- observed on
  // device as an abort inside this exact reserve during a mid-build read-back. The margin
  // is deliberately small: the page is transient (rendered, then freed), and an over-strict
  // margin starved mid-build page-turn serves for entire dense stretches.
  const uint32_t glyphBytes = glyphCount * static_cast<uint32_t>(sizeof(VerticalGlyph));
  // Gate only when the vector must actually GROW: a caller passing a pre-reserved page (the
  // build's serve slot) reads with zero allocation and must not be refused. 2K margin, not
  // more: the render draws from a REFERENCE and the page is freed/reused right after; a 4K
  // margin permanently starved mid-build page turns against a stable 13.3K hole.
  if (page.glyphs.capacity() < glyphCount && ESP.getMaxAllocHeap() < glyphBytes + 2 * 1024) {
    LOG_ERR("VSC", "Page record needs %u bytes, maxAlloc=%u; refusing read", glyphBytes, ESP.getMaxAllocHeap());
    return ReadResult::HeapRefused;
  }
  page.glyphs.reserve(glyphCount);

  for (uint32_t gi = 0; gi < glyphCount; gi++) {
    VerticalGlyph g;
    visitGlyphFields(ar, g);
    page.glyphs.push_back(g);
  }

  // Per-page text pool (v104). Out-of-range textIds render as "no text" (glyphText bounds-
  // checks), so a short pool degrades visibly but safely.
  uint16_t textCount = 0;
  serialization::readPod(file, textCount);
  if (textCount > MAX_GLYPHS_PER_PAGE) {
    LOG_ERR("VSC", "Corrupt page record: %u pool texts", textCount);
    return ReadResult::Corrupt;
  }
  // Same discipline as the glyph reserve above: reserve()/resize() abort under
  // -fno-exceptions, and a valid on-disk record read on a momentarily tight heap must come
  // back as HeapRefused (retry later), never a crash and never a cache invalidation.
  const uint32_t textVecBytes = static_cast<uint32_t>(textCount) * sizeof(std::string);
  if (page.texts.capacity() < textCount && ESP.getMaxAllocHeap() < textVecBytes + 2 * 1024) {
    LOG_ERR("VSC", "Text pool needs %u bytes, maxAlloc=%u; refusing read", textVecBytes, ESP.getMaxAllocHeap());
    return ReadResult::HeapRefused;
  }
  page.texts.reserve(textCount);
  for (uint16_t ti = 0; ti < textCount; ti++) {
    uint16_t len = 0;
    serialization::readPod(file, len);
    std::string t;
    if (len > 0) {
      if (ESP.getMaxAllocHeap() < static_cast<uint32_t>(len) + 2 * 1024) {
        LOG_ERR("VSC", "Pool text %u needs %u bytes, maxAlloc=%u; refusing read", ti, len, ESP.getMaxAllocHeap());
        return ReadResult::HeapRefused;
      }
      t.resize(len);
      if (file.read(reinterpret_cast<uint8_t*>(t.data()), len) != static_cast<int>(len)) {
        LOG_ERR("VSC", "Corrupt page record: truncated pool text %u", ti);
        return ReadResult::Corrupt;
      }
    }
    page.texts.push_back(std::move(t));
  }
  return ReadResult::Ok;
}

// Streams the temp HTML once looking for "<rt", to decide ruby layout geometry (column gap /
// right padding) before the first paragraph is laid out. The old design scanned the fully
// accumulated paragraph list for ruby runs; a streaming pipeline has to know up front. A false
// positive (e.g. "<rt" inside a comment) merely pads columns slightly -- harmless.
bool fileContainsRubyTag(const std::string& path) {
  HalFile f;
  if (!Storage.openFileForRead("VSC", path, f)) return false;
  uint8_t buf[512];
  int state = 0;  // matched prefix length of "<rt"
  int n;
  while ((n = f.read(buf, sizeof(buf))) > 0) {
    for (int i = 0; i < n; i++) {
      const char c = static_cast<char>(buf[i]);
      if (state == 0) {
        state = (c == '<') ? 1 : 0;
      } else if (state == 1) {
        state = (c == 'r') ? 2 : (c == '<' ? 1 : 0);
      } else {
        if (c == 't') {
          f.close();
          return true;
        }
        state = (c == '<') ? 1 : 0;
      }
    }
  }
  f.close();
  return false;
}

// Concrete sink: feeds each extracted paragraph straight into the column layout, and whenever a
// batch of characters is buffered (or an image forces a boundary), lays out the batch and writes
// each resulting page to the cache file immediately. Nothing here is O(chapter): the layout
// stream, the produced pages, and the paragraph being extracted are all O(batch).
struct LayoutPageSink final : ParagraphSink {
  VerticalParsedText& layout;
  HalFile& out;
  std::vector<uint32_t>& pageOffsets;
  Epub& epub;
  GfxRenderer& renderer;
  const std::string& chapterDir;
  const std::string& imageBasePath;
  const uint16_t viewportWidth;
  const uint16_t viewportHeight;
  size_t imgIdx = 0;
  bool failed = false;
  // Per-book furigana glossary harvest: unique (base, ruby) pairs seen during this build,
  // merged into <cache>/ruby.bin after a successful parse (see RubyGlossary). Bounded by
  // RubyGlossary's per-section cap, so worst case is a few KB of short strings.
  std::vector<RubyGlossary::Pair> rubyHarvest;

  void onBlockStyleStart(const VerticalBlockParams& params) override { layout.markBlockStart(params); }
  void onBlockStyleSet(const VerticalBlockParams& params) override { layout.setOpenBlockParams(params); }
  void onBlockStyleEnd() override { layout.markBlockEnd(); }

  // ~1-2 screens of text per layout batch. A batch boundary lands between paragraphs, which
  // already force a fresh column, so the only observable effect is an occasional page that ends
  // at a paragraph boundary instead of mid-paragraph -- same behavior as an image boundary.
  //
  // Was 640. Confirmed on a real device that at 640, the stream_ buffer needed to hold one batch
  // (33-43KB for furigana-dense text, each RubyRun carrying its own PendingChar-per-character
  // cost) and layoutPages()'s own per-page glyph buffers (13824+ bytes each) are BOTH alive at
  // flush time -- stream_ isn't freed until after layoutPages() returns and reset() runs. Peak
  // memory is the SUM of both, and for dense chapters that sum exceeded available heap, dropping
  // glyphs on the hardest paragraphs even after the chunking fix bounded stream_'s own reserve.
  // Halving the batch roughly halves stream_'s peak size, leaving proportionally more headroom
  // for layoutPages() at the cost of more (individually smaller, safer) flush cycles. Was 640,
  // then 320 -- still measurably dropped glyphs on the single most furigana-dense paragraph in a
  // real test chapter (71 runs), on top of the chunk-sizing estimate bug fixed alongside this
  // (see onParagraph()). Halved again; the trend across both prior reductions has been strictly
  // more real content preserved with each halving.
  static constexpr size_t BATCH_CHARS = 160;

  // Early-first-render hook, forwarded from VerticalSection::setEarlyRenderHook(). The
  // initial target page and mid-build page turns share ONE mechanism: pageRequest holds the
  // newest wanted page (seeded with the initial target at build start), and writeOne serves
  // it whenever the heap allows.
  void (*earlyRenderFn)(void*, const VerticalPage&, int) = nullptr;
  void* earlyRenderCtx = nullptr;
  std::atomic<int>* pageRequest = nullptr;
  std::atomic<bool>* noticeFlag = nullptr;
  void (*buildNoticeFn)(void*) = nullptr;
  void* buildNoticeCtx = nullptr;
  // Speculative-build cancellation; see VerticalSection::setBuildCancelHook(). Polled in
  // writeOne, so once per laid-out page. `cancelled` rides alongside `failed` -- both stop the
  // build, but only `failed` means something went wrong.
  bool (*cancelFn)(const void*) = nullptr;
  const void* cancelCtx = nullptr;
  bool cancelled = false;
  uint64_t lastRefusedAttemptKey = 0;  // see servePageRequest()
  // See VerticalSection::setAnchor(). seedTarget is the page index the reader's position was
  // estimated at; requests made against it move to the real anchor page once that is known.
  uint32_t anchorOffset = UINT32_MAX;
  bool anchorPreviewOnly = false;
  bool anchorReached = false;
  int seedTarget = -1;
  void (*anchorPageFn)(void*, int) = nullptr;
  int fontReleasedForReq_ = -1;  // one font-cache release per starved request; see servePageRequest()

  // Reusable read-back slot for mid-build backward turns. It grows through readPage's guarded
  // on-demand reserve; preallocating a second full page here starved the actual layout page.
  VerticalPage servePage_;

  // Glyphs the font decompressor starved while a page was DRAWN mid-build. The build counts its
  // own starved measurements to judge whether its layout is approximate; a draw's misses are not
  // layout, and counting them stamped a correct chapter stale for a rebuild on the next open.
  uint32_t starvedWhileDrawing = 0;
  void renderEarly(const VerticalPage& page, const int pageIndex) {
    FontDecompressor* fd = nullptr;
    if (auto* fcm = renderer.getFontCacheManager()) fd = fcm->getDecompressor();
    const uint32_t before = fd ? fd->getStarvedGlyphCount() : 0;
    earlyRenderFn(earlyRenderCtx, page, pageIndex);
    if (fd) starvedWhileDrawing += fd->getStarvedGlyphCount() - before;
  }

  LayoutPageSink(VerticalParsedText& layout, HalFile& out, std::vector<uint32_t>& pageOffsets, Epub& epub,
                 GfxRenderer& renderer, const std::string& chapterDir, const std::string& imageBasePath,
                 uint16_t viewportWidth, uint16_t viewportHeight)
      : layout(layout),
        out(out),
        pageOffsets(pageOffsets),
        epub(epub),
        renderer(renderer),
        chapterDir(chapterDir),
        imageBasePath(imageBasePath),
        viewportWidth(viewportWidth),
        viewportHeight(viewportHeight) {}

  static size_t utf8Count(const std::string& s) {
    size_t n = 0;
    for (const char c : s) {
      if ((static_cast<unsigned char>(c) & 0xC0) != 0x80) n++;
    }
    return n;
  }

  // The page break before the anchor: pages so far are written, the next page starts here.
  void reachAnchor() {
    if (!anchorPreviewOnly) {
      // Written while anchorReached is still false, so none of these pages serves a request.
      flushText();
      VerticalPage pendingTail;
      if (!failed && layout.finalizePendingPage(pendingTail)) writeOne(pendingTail);
    }
    anchorReached = true;
    if (anchorPreviewOnly) return;
    // The callback moves page requests counted from the estimate onto the real numbering.
    if (anchorPageFn) anchorPageFn(earlyRenderCtx, static_cast<int>(pageOffsets.size()));
  }

  void onParagraph(std::vector<RubyRun>& runs, const bool continuesPrevious) override {
    if (failed) return;
    if (anchorOffset != UINT32_MAX && !anchorReached && !runs.empty()) {
      const RubyRun& last = runs.back();
      if (last.visibleTextOffset + utf8Count(last.baseText) <= anchorOffset) {
        if (anchorPreviewOnly) {
          runs.clear();
          return;
        }
      } else {
        // Split at the anchor: the runs before it, the break, then the rest as a continuation.
        // A ruby run is never split; one holding the anchor goes after the break whole.
        std::vector<RubyRun> before;
        size_t i = 0;
        while (i < runs.size()) {
          RubyRun& r = runs[i];
          const uint32_t len = static_cast<uint32_t>(utf8Count(r.baseText));
          if (r.visibleTextOffset >= anchorOffset) break;
          if (r.visibleTextOffset + len <= anchorOffset || !r.rubyText.empty()) {
            if (!r.rubyText.empty() && r.visibleTextOffset + len > anchorOffset) break;
            before.push_back(std::move(r));
            ++i;
            continue;
          }
          const uint32_t keep = anchorOffset - r.visibleTextOffset;
          size_t pos = 0;
          for (uint32_t cp = 0; pos < r.baseText.size();) {
            if ((static_cast<unsigned char>(r.baseText[pos]) & 0xC0) != 0x80) {
              if (cp == keep) break;
              ++cp;
            }
            ++pos;
          }
          RubyRun head = r;
          head.baseText = r.baseText.substr(0, pos);
          r.baseText.erase(0, pos);
          r.visibleTextOffset = anchorOffset;
          r.indentQuarters = 0;
          before.push_back(std::move(head));
          break;
        }
        runs.erase(runs.begin(), runs.begin() + static_cast<std::ptrdiff_t>(i));
        const bool splitMidParagraph = !before.empty();
        if (splitMidParagraph && !anchorPreviewOnly) onParagraphText(before, continuesPrevious);
        reachAnchor();
        if (failed) return;
        onParagraphText(runs, continuesPrevious || splitMidParagraph);
        return;
      }
    }
    onParagraphText(runs, continuesPrevious);
  }

  void onParagraphText(std::vector<RubyRun>& runs, const bool continuesPrevious) {
    if (failed) return;
    // (Furigana-glossary harvest happens in TextExtractor's ruby handlers, which also see
    // whole-<ruby>-element boundaries for mono-ruby pairs; rubyHarvest is only OWNED here.)
    // A single paragraph (one <p>/<div>, or many furigana-annotated RubyRuns) can itself hold
    // thousands of characters -- MAX_PARAGRAPH_BYTES (16KB, ~5000+ CJK chars) only bounds the
    // SAX-side accumulation buffers, not this batch's memory budget, and ordinary long-form prose
    // routinely exceeds BATCH_CHARS on its own without ever hitting that limit. Feeding the whole
    // paragraph to addAnnotatedParagraph() in one call let a single paragraph's stream_ growth
    // blow past the intended batch size entirely -- confirmed on a real device: a 71-run/12KB
    // paragraph needed a single ~160KB stream_ reserve, far more than the device's entire heap,
    // well before pendingCount() ever got a chance to trigger a flush. Chunking runs here gives
    // pendingCount() >= BATCH_CHARS a chance to fire (and flush) partway through a large paragraph
    // instead of only after the whole thing is already buffered. Splitting mid-paragraph this way
    // is the same accepted tradeoff as the existing MAX_PARAGRAPH_BYTES forced split (a stray
    // column break where none existed in the source -- harmless compared to the alternative, OOM).
    std::vector<RubyRun> chunk;
    size_t chunkEstimatedChars = 0;
    // Only the paragraph's FIRST chunk starts a new paragraph in the layout engine; later
    // chunks continue it (no break recorded), so a flush between chunks no longer decides
    // whether a stray column break appears -- see addAnnotatedParagraph's doc comment.
    // continuesPrevious: this whole call is itself a continuation (streaming cadence from
    // the extractor), so even its first chunk records no break.
    bool firstChunkOfParagraph = !continuesPrevious;
    auto utf8Chars = [](const std::string& s) {
      size_t n = 0;
      for (const char c : s) {
        if ((static_cast<unsigned char>(c) & 0xC0) != 0x80) n++;
      }
      return n;
    };
    auto pushRun = [&](RubyRun&& run) {
      // Only baseText contributes actual stream_ entries -- rubyText is folded into each base
      // character's PendingChar.rubyText field. Counting is EXACT (UTF-8 lead bytes): the old
      // bytes/3 estimate undercounted ASCII runs 3x, letting a chunk overshoot the batch cap
      // and stream_'s preallocated capacity (see preallocateStream()).
      const size_t runEstimatedChars = utf8Chars(run.baseText);
      chunk.push_back(std::move(run));
      chunkEstimatedChars += runEstimatedChars;
      if (layout.pendingCount() + chunkEstimatedChars >= BATCH_CHARS) {
        layout.addAnnotatedParagraph(chunk, !firstChunkOfParagraph);
        firstChunkOfParagraph = false;
        chunk.clear();
        chunkEstimatedChars = 0;
        if (layout.pendingCount() >= BATCH_CHARS) flushText();
      }
    };
    // Chunking can only split BETWEEN runs, but sparse-furigana prose delivers multi-KB
    // plain-text runs (one run spans everything between two ruby anchors -- or the whole
    // forced-split paragraph when a book has no ruby at all). One such run fed to
    // addAnnotatedParagraph() as a unit needs its whole PendingChar expansion (~12x the UTF-8
    // bytes) in stream_ at once: a 16KB paragraph demanded a 218KB stream on a real device and
    // strangled the heap until an unrelated small allocation aborted. Slice ruby-less runs at
    // UTF-8 boundaries so the BATCH_CHARS flush works as designed; ruby runs stay whole (their
    // base is a single annotated word -- slicing would detach the reading).
    // Sliced by CHARACTER count, not bytes: a byte cap lets a pure-ASCII slice carry 3x the
    // characters of a CJK one, overshooting the batch cadence and the stream_ preallocation.
    constexpr size_t RUN_SLICE_CHARS = 170;  // same order as BATCH_CHARS
    for (auto& run : runs) {
      if (failed) return;
      if (run.rubyText.empty() && utf8Chars(run.baseText) > RUN_SLICE_CHARS) {
        const std::string base = std::move(run.baseText);
        size_t pos = 0;
        // Codepoints of this run already emitted as earlier slices. addAnnotatedParagraph()
        // counts positions from the start of the run it is handed, so each slice must carry its
        // own start or they all claim the original run's.
        uint32_t cpConsumed = 0;
        while (pos < base.size() && !failed) {
          size_t end = pos;
          size_t chars = 0;
          while (end < base.size()) {
            if ((static_cast<unsigned char>(base[end]) & 0xC0) != 0x80) {
              if (chars == RUN_SLICE_CHARS) break;
              chars++;
            }
            end++;
          }
          RubyRun slice;
          slice.baseText = base.substr(pos, end - pos);
          slice.style = run.style;
          slice.emphasis = run.emphasis;
          slice.visibleTextOffset = run.visibleTextOffset + cpConsumed;
          cpConsumed += static_cast<uint32_t>(chars);
          pushRun(std::move(slice));
          pos = end;
        }
        continue;
      }
      pushRun(std::move(run));
    }
    if (failed) return;
    if (!chunk.empty()) {
      layout.addAnnotatedParagraph(chunk, !firstChunkOfParagraph);
    }
    runs.clear();  // free this paragraph's text now -- layout owns its own copy in the stream
    if (layout.pendingCount() >= BATCH_CHARS) flushText();
  }

  void onImage(const std::string& src, const uint32_t visibleTextOffset) override {
    if (failed) return;
    if (anchorOffset != UINT32_MAX && !anchorReached && visibleTextOffset >= anchorOffset) {
      reachAnchor();  // the reading position is this image page
      if (failed) return;
    }
    if (anchorPreviewOnly && !anchorReached) return;
    // Lay out any buffered text, then FINALIZE the in-progress page before the image page is
    // written. Without this, the image page was written while the half-filled text page stayed
    // pending: the pending page (whose content PRECEDES the image) landed in the cache AFTER
    // the image page, and post-image text silently merged onto it -- confirmed on a real device
    // as dialogue continuing mid-column across a scene-break graphic instead of starting fresh.
    layout.releaseRecycledPage();  // the extraction wants one contiguous 32KB inflate block
    VerticalPage imagePage = makeImagePage(src);
    if (failed) return;  // cancelled during the image extraction
    // An image narrow enough to sit among the columns flows with the text: it takes the columns
    // its width needs, upright, beside the text around it. A wider one gets its own page.
    if (imagePage.imageWidth > 0 && imagePage.imageHeight > 0) {
      int w = imagePage.imageWidth;
      int h = imagePage.imageHeight;
      ImageBlock::fitWithin(viewportWidth, viewportHeight, w, h);
      // Vertical text runs in columns, so "fits in the flow" is about width: a narrow image (a
      // heading strip, a small figure) sits in a few columns even at full height.
      if (w * 10 < viewportWidth * 4) {
        const int advance = std::max(1, layout.columnAdvancePx());
        const auto columns = static_cast<uint16_t>((w + advance - 1) / advance);
        char dims[24];
        snprintf(dims, sizeof(dims), "\t%d\t%d", w, h);
        layout.addInlineImage(imagePage.imagePath + "\t" + imagePage.imageSrcPath + dims, columns, w);
        return;
      }
    }
    flushText();
    VerticalPage pendingTail;
    if (layout.finalizePendingPage(pendingTail)) writeOne(pendingTail);
    imagePage.visibleTextOffset = visibleTextOffset;
    writeOne(imagePage);
  }

  static void writePageCallback(void* ctx, const VerticalPage& page) {
    static_cast<LayoutPageSink*>(ctx)->writeOne(page);
  }

  // isFinalFlush must be true ONLY for the chapter's true last flush (see the caller in
  // streamParseAndLayout(), after extractor.flushParagraph()) -- every mid-chapter call (the
  // BATCH_CHARS trigger below, onImage()'s pre-image flush) must pass false so a batch boundary
  // that lands mid-page continues that page on the next call instead of finalizing it early. See
  // VerticalParsedText::layoutPages()'s isFinalFlush doc comment for the full rationale.
  // True once the cancel hook has fired; latches `cancelled`/`failed` so every guarded path
  // (flushText, onImage, the parse loop) stops. Polled here as well as in writeOne because a
  // page can take seconds to lay out, and a cancel that only lands on page boundaries makes the
  // reader wait out the whole of the current page.
  bool checkCancelled() {
    if (failed) return true;
    if (!cancelFn || !cancelFn(cancelCtx)) return false;
    cancelled = true;
    failed = true;
    return true;
  }
  static bool cancelDuringExtraction(void* self) { return static_cast<LayoutPageSink*>(self)->checkCancelled(); }

  void flushText(bool isFinalFlush = false) {
    if (checkCancelled()) return;
    if (!isFinalFlush && layout.pendingCount() == 0) return;
    // Streaming pages out via callback as they're finalized keeps at most ~2 pages' worth of
    // glyph buffers resident at once instead of the whole batch's -- see PageReadyCallback in
    // VerticalParsedText.h for why this is safe (oikomi only ever looks one page back).
    auto pages = layout.layoutPages(this, &writePageCallback, isFinalFlush);
    layout.reset();
    for (auto& p : pages) {
      writeOne(p);
      layout.recyclePage(std::move(p));
    }
  }

  // Page serialization staging capacity: one file.write per page instead of ~10 mutexed
  // SD writes per GLYPH (measured: ~8.3s of a 23s 431-page build was writes). 12KB covers
  // a dense ruby page (~200 glyphs x ~30 bytes plus strings); larger pages fall back to
  // the direct field-wise path.
  static constexpr size_t kPageBufCap = 12 * 1024;

#ifdef BOARD_HAS_PSRAM
  // Pages serialized back to back in PSRAM and written in one SD call when the buffer fills, so
  // the card sees few large writes instead of one small write per page. Everything that reads
  // or seeks `out` mid-build calls flushPages() first.
  static constexpr size_t kPageBatchCap = 64 * 1024;
  HalMemory::PsramBuffer pageBatch_;
  size_t pageBatchLen_ = 0;
  bool pageBatchTried_ = false;

  // False when a write failed; the build is then failed.
  bool flushPages() {
    if (pageBatchLen_ == 0) return true;
    const size_t len = pageBatchLen_;
    pageBatchLen_ = 0;
    if (out.write(pageBatch_.get(), len) == len) return true;
    LOG_ERR("VSC", "Failed to write %u bytes of pages to cache", static_cast<unsigned>(len));
    failed = true;
    return false;
  }

  // Serializes `p` into the batch. False when the batch is unavailable or the page does not fit
  // even an empty batch; the caller then writes the page directly.
  bool batchPage(const VerticalPage& p, bool& ok) {
    if (!pageBatch_ && !pageBatchTried_) {
      pageBatchTried_ = true;
      pageBatch_ = HalMemory::allocatePsram(kPageBatchCap);
    }
    if (!pageBatch_) return false;
    for (int attempt = 0; attempt < 2; ++attempt) {
      serialization::BufWriter w(pageBatch_.get() + pageBatchLen_, kPageBatchCap - pageBatchLen_);
      if (writePage(w, p) && !w.overflow) {
        pageBatchLen_ += w.len;
        ok = true;
        return true;
      }
      if (pageBatchLen_ == 0) return false;  // larger than the whole batch
      if (!flushPages()) {
        ok = false;
        return true;
      }
    }
    return false;
  }
#else
  bool flushPages() { return true; }
#endif

  // Where the next page record starts in the file, counting pages still in the batch.
  size_t nextPageOffset() const {
#ifdef BOARD_HAS_PSRAM
    return out.position() + pageBatchLen_;
#else
    return out.position();
#endif
  }

  void writeOne(const VerticalPage& p) {
    if (failed) return;  // a cancel latched mid-batch: the rest of this batch is discarded too
    if (anchorPreviewOnly) {
      // The first page from the anchor is all a preview build makes: draw it and stop.
      if (!anchorReached) return;
      if (earlyRenderFn && !p.isImagePage()) renderEarly(p, std::max(0, seedTarget));
      cancelled = true;
      failed = true;
      return;
    }
    if (pageOffsets.size() == pageOffsets.capacity()) {
      // std::vector's automatic doubling throws/aborts when the heap is fragmented, so grow by a
      // bounded step that still leaves working headroom. Step down through smaller ones rather
      // than giving up on the first refusal: a smaller step costs extra reallocations, while
      // giving up costs the whole chapter -- every page after this one is lost and the reader
      // shows a page-load error. A long chapter of early-broken pages reaches this with the
      // generous step unaffordable and a modest one perfectly affordable.
      static constexpr size_t kGrowthSteps[] = {256, 64, 16};
      static constexpr uint32_t kHeadrooms[] = {4 * 1024, 1024, 512};
      static constexpr size_t kStepCount = sizeof(kGrowthSteps) / sizeof(kGrowthSteps[0]);
      bool grew = false;
      for (size_t i = 0; i < kStepCount; i++) {
        const size_t nextCapacity = pageOffsets.capacity() + kGrowthSteps[i];
        const size_t requestBytes = nextCapacity * sizeof(uint32_t);
        if (ESP.getMaxAllocHeap() >= requestBytes + kHeadrooms[i] &&
            ESP.getFreeHeap() >= requestBytes + kHeadrooms[i]) {
          pageOffsets.reserve(nextCapacity);
          grew = true;
          break;
        }
      }
      if (!grew) {
        LOG_ERR("VSC", "OOM: page offset index (%zu pages, maxAlloc=%u, free=%u)", pageOffsets.size(),
                ESP.getMaxAllocHeap(), ESP.getFreeHeap());
        failed = true;
        return;
      }
    }
    pageOffsets.push_back(static_cast<uint32_t>(nextPageOffset()));
#ifdef BOARD_HAS_PSRAM
    bool batchedOk = false;
    if (batchPage(p, batchedOk)) {
      if (!batchedOk) return;  // flushPages() failed the build
      if (checkCancelled()) return;
      servePageRequest(p, static_cast<int>(pageOffsets.size()) - 1);
      return;
    }
    if (!flushPages()) return;  // the direct write below must land after the batched pages
#endif
    // TRANSIENT staging buffer: allocated for this one write, freed before layout resumes.
    // Holding it resident across the whole build deepened the layout's low-heap dips by
    // roughly its own size (device evidence: maxAlloc bottoms 14324 without it vs
    // 9204-10740 with it resident) and made the layout drop glyphs -- content loss for a
    // speed buffer. As a per-page transient the layout never coexists with it, and the
    // same-size alloc/free per page reuses the same hole instead of fragmenting. If the
    // allocation fails at a tight moment, this page just takes the direct field-wise path.
    auto pageBuf = makeUniqueNoThrow<uint8_t[]>(kPageBufCap);
    bool ok = false;
    if (pageBuf) {
      serialization::BufWriter w(pageBuf.get(), kPageBufCap);
      if (writePage(w, p) && !w.overflow) {
        ok = out.write(pageBuf.get(), w.len) == w.len;
      } else if (w.overflow) {
        ok = writePage(out, p);  // page larger than the staging buffer: direct path
      }
    } else {
      ok = writePage(out, p);
    }
    if (!ok) {
      LOG_ERR("VSC", "Failed to write page %zu to cache", pageOffsets.size() - 1);
      failed = true;
    }

    if (!ok) return;
    // Poll BEFORE serving: a cancelled speculative build has no reader waiting on its pages.
    if (checkCancelled()) return;
    servePageRequest(p, static_cast<int>(pageOffsets.size()) - 1);
  }

  // Show-the-page-during-the-build engine, shared by the initial early first render (the
  // request is seeded with the reader's target page at build start) and mid-build page
  // turns: whenever a page finishes writing, serve the newest request -- directly if it IS
  // the page just written, else by reading the already-serialized record back from the
  // cache file. openFileForWrite opens O_RDWR, so the same handle seeks back for the read
  // and returns to the end so the build appends exactly where it left off. A request beyond
  // the built range stays pending and is re-checked after every page until the build reaches
  // it; a request for an image page is dropped (its multi-second decode cannot run
  // mid-build -- the page appears normally once the build completes).
  void servePageRequest(const VerticalPage& justWritten, const int lastBuilt) {
    if (!pageRequest || !earlyRenderFn) return;
    // A backward turn the build cannot serve. Drawn here rather than where the press is read:
    // the framebuffer has one owner, and mid-build that is this task.
    if (noticeFlag && noticeFlag->exchange(false, std::memory_order_relaxed) && buildNoticeFn) {
      buildNoticeFn(buildNoticeCtx);
    }
    if (anchorOffset != UINT32_MAX && !anchorReached) return;  // requests are still estimates
    const int req = pageRequest->load(std::memory_order_relaxed);
    if (req < 0 || req > lastBuilt) return;
    // Serving renders a page mid-build, and parts of that path allocate bare -- under
    // -fno-exceptions an OOM there ABORTS (observed on device: __terminate during a
    // mid-build page turn). The deep guards are in place (readPage refuses reads its glyph
    // reserve can't afford; renderVerticalPageBody skips the prewarm when tight), so this
    // outer gate only needs to cover the render's own working set. readPage() applies its own
    // allocation gate; 8K here covers the remaining render transients. A skipped serve stays
    // pending and retries after the next page.
    constexpr uint32_t SERVE_MIN_ALLOC = 8 * 1024;
    if (ESP.getMaxAllocHeap() < SERVE_MIN_ALLOC) {
      // The pending request is the page the reader is looking AT (initial early render or a
      // mid-build turn). Fonts reload lazily, so trade the font caches for the serve -- once
      // per request -- rather than leave it starved: a request whose direct-serve moment is
      // missed can only be satisfied by read-back, which needs MORE contiguous heap, so one
      // missed gate check starved the early render for an entire 32s build (observed: the
      // first page appeared when the build finished instead of ~2-3s in). Same trade
      // makeImagePage() below already makes mid-build.
      if (req != fontReleasedForReq_) {
        fontReleasedForReq_ = req;
        if (auto* fcm = renderer.getFontCacheManager()) fcm->releaseAllFontMemory();
      }
      if (ESP.getMaxAllocHeap() < SERVE_MIN_ALLOC) return;
    }
    if (req == lastBuilt) {
      pageRequest->store(-1, std::memory_order_relaxed);
      if (!justWritten.isImagePage()) renderEarly(justWritten, req);
      return;
    }
    // A refused read-back under an UNCHANGED heap state will be refused again -- don't
    // repeat the seek+read+log for every subsequent page (observed: one starved backward
    // turn produced a ~50Hz refusal stream for the rest of the build). Retry only when the
    // request changed or the largest free block moved by a 4KB step: keying on the exact
    // maxAlloc defeated the dedup, because build-time maxAlloc jitters between a handful of
    // nearby values every page (measured: 8.7-12.3KB), and each "retry" is a flush+seek+
    // header-read against the SD card mid-build -- one held backward turn hammered the card
    // for the whole build and stretched it from 18.5s to 36.4s while re-degrading pagination.
    const uint64_t attemptKey = (static_cast<uint64_t>(req) << 32) | (ESP.getMaxAllocHeap() >> 12);
    if (attemptKey == lastRefusedAttemptKey) return;
    if (!flushPages()) return;
    const size_t endPos = out.position();
    // Commit pending writes before reading earlier records through the same handle: without
    // the flush, a backward seek can hand back stale/garbage bytes for freshly written pages
    // (observed on device: a read-back returned a corrupt glyph count).
    out.flush();
    // A failed seek to the record would leave the handle at the append position, so readPage
    // would parse the just-written page's tail as a header -- garbage. Bail the serve (the
    // request stays pending) rather than render a corrupt page; the write cursor is still at
    // endPos, so the build continues correctly.
    if (!out.seek(pageOffsets[req])) {
      LOG_ERR("VSC", "Failed to seek to page %d for read-back", req);
      out.seek(endPos);
      return;
    }
    const ReadResult okRead = readPage(out, servePage_);
    if (!out.seek(endPos)) {
      LOG_ERR("VSC", "Failed to seek back to build position after page read-back");
      failed = true;
      return;
    }
    if (okRead != ReadResult::Ok) {  // heap-refused or corrupt: request stays pending, retried on heap change
      if (okRead == ReadResult::HeapRefused && req != fontReleasedForReq_) {
        // First heap refusal for this request: free the font caches and leave the dedup key
        // unset so the very next page write retries against the roomier heap.
        fontReleasedForReq_ = req;
        if (auto* fcm = renderer.getFontCacheManager()) fcm->releaseAllFontMemory();
        return;
      }
      if (okRead == ReadResult::HeapRefused) {
        // Even after the font release there is not enough contiguous heap, and there will not
        // be until the build ends -- the layout's working set is what is holding it. Leaving
        // the request here strands the reader on a blank screen for the whole chapter (device
        // log: three refusals at maxAlloc=10740 for a 10528-byte record, first page shown only
        // when the build finished, 19s in). Re-point to the page about to be laid out: it is
        // served from RAM as it is written, at no allocation, one page later than asked.
        pageRequest->store(lastBuilt + 1, std::memory_order_relaxed);
        return;
      }
      lastRefusedAttemptKey = attemptKey;
      return;
    }
    pageRequest->store(-1, std::memory_order_relaxed);
    if (!servePage_.isImagePage()) renderEarly(servePage_, req);
  }

  // Reads an already-extracted image's size from its header bytes alone, without a decoder.
  static bool probeCachedImage(const std::string& path, ImageDimensions& dims) {
    HalFile file;
    if (!Storage.exists(path.c_str()) || !Storage.openFileForRead("VSC", path, file) || file.size() == 0) {
      return false;
    }
    ImageDimsProbe probe;
    uint8_t buf[128];
    int n;
    while ((n = file.read(buf, sizeof(buf))) > 0) {
      if (probe.write(buf, static_cast<size_t>(n)) < static_cast<size_t>(n)) break;  // header found or unusable
    }
    return probe.getDimensions(dims);
  }

  VerticalPage makeImagePage(const std::string& src) {
    std::string resolvedSrc = FsHelpers::normalisePath(FsHelpers::decodeUriEscapes(chapterDir + src));

    // Determine extension and cached path
    std::string ext;
    const size_t extPos = resolvedSrc.rfind('.');
    if (extPos != std::string::npos) ext = resolvedSrc.substr(extPos);
    const std::string cachedPath = imageBasePath + std::to_string(imgIdx++) + ext;

    // Sizes come from the image's header -- the cached file when an earlier build or render
    // extracted it, otherwise the first few KB of its zip entry (an early-stopped inflate) -- the
    // way the horizontal parser gets them. The image itself is extracted on its page's first draw
    // (ImageBlock's lazy extractor, from imageSrcPath below). Extracting every image here (up to
    // megabytes each, through a 32KB inflate window) and opening a full JPEG decoder just to read
    // a size churned the heap mid-build until a chapter of illustrations could not finish at all:
    // device log, largest block 78KB at the start, 5.8KB when the build stalled for good.
    ImageDimensions dims = {0, 0};
    bool gotDims = probeCachedImage(cachedPath, dims);
    if (!gotDims) {
      ImageDimsProbe probe;
      epub.readItemContentsToStream(resolvedSrc, probe, 1024, /*allowEarlyStop=*/true);
      gotDims = probe.getDimensions(dims);
    }
    if (!gotDims) {
      // The inflate window did not fit the heap: the lent framebuffer holds it. Nothing draws
      // during the loan -- the early-render hook only fires at page boundaries.
      GfxRenderer::FrameBufferLoan loan(renderer);
      ImageDimsProbe probe;
      epub.readItemContentsToStream(resolvedSrc, probe, 1024, /*allowEarlyStop=*/true);
      gotDims = probe.getDimensions(dims);
    }
    if (!gotDims) {
      // No readable header (rare): extract the whole image and ask its decoder, as before.
      bool needsExtraction = true;
      if (Storage.exists(cachedPath.c_str())) {
        HalFile existingFile;
        if (Storage.openFileForRead("VSC", cachedPath, existingFile) && existingFile.size() > 0) {
          needsExtraction = false;
        }
      }
      if (needsExtraction) {
        // Extraction needs one contiguous 32KB block for the zip inflate window (InflateReader::
        // init(true)) -- confirmed on a real device that this fails on chapters with both many
        // images and dense text, where the font decompressor's hot-group buffer (regrown during
        // this same chapter's column-fitting measurements) is still resident and competing for that
        // headroom. Free it right before the allocation that actually needs it.
        if (auto* fcm = renderer.getFontCacheManager()) {
          fcm->releaseAllFontMemory();
        }
        HalFile cachedFile;
        if (Storage.openFileForWrite("VSC", cachedPath, cachedFile)) {
          bool extracted = false;
          {
            // ...and the reason freeing was not enough: the heap is FRAGMENTED, not full. Measured
            // at the moment of failure: 89992 bytes free but a largest block of 30708, against the
            // 32768 the window needs. Releasing more bytes cannot help when they come back in
            // pieces -- font reclaim moved maxAlloc by 0, and so did suspending the section build.
            //
            // InflateStream::init() already has the answer: it claims the lent framebuffer via
            // buildscratch (state ~11KB + window 32KB fit in 48KB) instead of the heap. That is why
            // the blocking full build's extractions succeed -- it holds a loan for its whole
            // duration -- while this path, which never took one, fails on the same book.
            //
            // Scoped to the extraction call alone: nothing may draw or display while the bytes are
            // lent, and the early-render hook only fires at page boundaries, never inside this call.
            // Restore hands back a white framebuffer, which the next page render repaints anyway;
            // the panel keeps showing its last refreshed image throughout (e-ink is persistent).
            const bool canLendFrameBuffer = renderer.hasFrameBuffer();
            GfxRenderer::FrameBufferLoan loan(renderer);
            // Prefer 16KB chunks when the framebuffer loan is available or the heap is already
            // roomy; SD write throughput is per-chunk-latency bound. 4KB remains the fallback.
            // The loan feeds InflateStream's 32KB window and state through buildscratch, but the
            // two chunkSize buffers readItemContentsToStream allocates (file read + inflate output)
            // are plain heap, so a loan alone does NOT make the fast path affordable. Require room
            // for both before choosing it: on device, at maxAlloc=31732 the first 16KB buffer
            // succeeded and the second failed, and the chapter then did not render at all --
            // "Failed to allocate memory for output buffer" -> "Failed to stream chapter HTML" ->
            // "Failed to build vertical section". The 4KB fallback would have loaded it fine.
            constexpr size_t kFastChunk = 16384;
            const bool useFastChunks = (canLendFrameBuffer || ESP.getMaxAllocHeap() >= 96 * 1024) &&
                                       ESP.getMaxAllocHeap() >= 2 * kFastChunk + 4 * 1024;
            const size_t chunkSize = useFastChunks ? kFastChunk : 4096;
            // A speculative build checks its cancel hook during the copy too: a full-page illustration
            // is often over 1 MB, seconds of SD writes that would otherwise hold a page turn.
            extracted = cancelFn ? epub.readItemContentsToStream(resolvedSrc, cachedFile, chunkSize, false,
                                                                 &cancelDuringExtraction, this)
                                 : epub.readItemContentsToStream(resolvedSrc, cachedFile, chunkSize);
          }
          cachedFile.flush();
          cachedFile.close();
          if (!extracted) {
            if (cancelled) {
              LOG_DBG("VSC", "Image extraction cancelled; removing partial cache file %s", cachedPath.c_str());
            } else {
              LOG_ERR("VSC", "Failed to extract image %s; removing partial cache file", resolvedSrc.c_str());
            }
            Storage.remove(cachedPath.c_str());
          }
        }
      }

      ImageToFramebufferDecoder* decoder = ImageDecoderFactory::getDecoder(cachedPath);
      if (!decoder || !decoder->getDimensions(cachedPath, dims)) dims = {0, 0};
    }

    // ImageBlock::render handles rotation, scaling, and centering itself, so the natural
    // (unrotated) size is stored.
    int displayW = viewportWidth;
    int displayH = viewportHeight;
    bool rotated = false;
    if (dims.width > 0 && dims.height > 0) {
      const bool viewportIsPortrait = (viewportHeight > viewportWidth);
      const bool imageIsLandscape = (dims.width > dims.height);
      // Rotated only when it fills the page; a smaller image stays upright at its own size.
      rotated = (viewportIsPortrait == imageIsLandscape) &&
                ImageBlock::fillsPage(dims.width, dims.height, viewportWidth, viewportHeight);
      displayW = dims.width;
      displayH = dims.height;
    }

    VerticalPage page;
    page.imagePath = cachedPath;
    // Recorded even when the extraction above succeeded: a cache can record that an artifact was
    // produced, never that it still exists. Costs one short string on image pages only.
    page.imageSrcPath = resolvedSrc;
    page.imageWidth = static_cast<int16_t>(displayW);
    page.imageHeight = static_cast<int16_t>(displayH);
    page.imageRotated = rotated;
    return page;
  }
};

// Byte offset of the pageCount field: everything createSectionFile writes ahead of it. Keep in step
// with that write order. This is a SEEK target, so a stale value silently overwrites the preceding
// field instead of failing -- adding the furigana flag without updating it wrote pageCount over the
// flag, and a chapter whose page count happened to equal the flag passed the parameter check and
// then read its page table from a shifted offset ("empty chapter").
constexpr size_t HEADER_PAGECOUNT_OFFSET = sizeof(uint8_t)      // version
                                           + sizeof(int)        // fontId
                                           + sizeof(uint16_t)   // viewportWidth
                                           + sizeof(uint16_t)   // viewportHeight
                                           + sizeof(uint8_t)    // lineSpacing
                                           + sizeof(uint8_t)    // furiganaFlag
                                           + sizeof(int8_t)     // characterSpacing
                                           + sizeof(uint16_t)   // rightMarginPx
                                           + sizeof(uint32_t);  // bookFontsSignature

}  // namespace

// Largest block the styled-block table needs before it is attempted. The table is all-or-nothing
// (a partial one silently drops whichever selectors sit late in the file), so it is skipped rather
// than truncated.
//
// collectVerticalStyles() reserves its cap in ONE allocation, so the contiguous requirement is
// exactly that reservation plus a little slack (it checks again right before reserving). The
// working room the rest of the build needs is free heap, not part of the same block.
constexpr size_t STYLED_BLOCK_TABLE_ENTRIES = 256;  // must match collectVerticalStyles()'s maxOut default
constexpr uint32_t STYLED_BLOCK_TABLE_BYTES =
    static_cast<uint32_t>(STYLED_BLOCK_TABLE_ENTRIES * sizeof(CssParser::VerticalBlockRule));
constexpr uint32_t MIN_MAX_ALLOC_FOR_STYLED_BLOCKS = STYLED_BLOCK_TABLE_BYTES + 2 * 1024;
constexpr uint32_t MIN_FREE_FOR_STYLED_BLOCKS = STYLED_BLOCK_TABLE_BYTES + 12 * 1024;

namespace {
uint32_t starvedGlyphCount(GfxRenderer& renderer) {
  if (auto* fcm = renderer.getFontCacheManager()) {
    if (auto* fd = fcm->getDecompressor()) return fd->getStarvedGlyphCount();
  }
  return 0;
}
}  // namespace

struct VerticalSection::BuildContext {
  BuildContext(VerticalSection& section, const ReaderRenderSpec& spec, std::string localPath, std::string tmpHtmlPath,
               std::string chapterDir, std::string imageBasePath)
      : spec(spec),
        localPath(std::move(localPath)),
        tmpHtmlPath(std::move(tmpHtmlPath)),
        chapterDir(std::move(chapterDir)),
        imageBasePath(std::move(imageBasePath)),
        layout(section.renderer, spec.fontId, spec.viewportWidth, spec.viewportHeight),
        sink(layout, out, section.pageOffsets_, *section.epub, section.renderer, this->chapterDir, this->imageBasePath,
             spec.viewportWidth, spec.viewportHeight) {}
  ~BuildContext() {
    if (parser) destroyXmlParser(parser);
  }
  BuildContext(const BuildContext&) = delete;
  BuildContext& operator=(const BuildContext&) = delete;

  ReaderRenderSpec spec;
  // Same reason as Section::buildSomeMore: a chapter layout outlasts IDLE_POWER_SAVING_MS, and the
  // throttle would otherwise land in the middle of it. Held from start to finish, across slices.
  HalPowerManager::Lock powerLock;
  HalFile out;  // the section file being written; declared before the sink that writes to it
  uint32_t buildStartMs = 0;
  uint32_t starvedGlyphsAtStart = 0;
  // Glyph measurements this build's own layout took without ink data (see buildSomeMore()).
  uint32_t starvedInLayout = 0;
  std::string localPath;
  std::string tmpHtmlPath;
  std::string chapterDir;
  std::string imageBasePath;
  VerticalParsedText layout;
  LayoutPageSink sink;
  std::vector<CssParser::VerticalBlockRule> blockStyles;
  TextExtractor extractor;
  std::vector<std::string> tocAnchors;
  XML_Parser parser = nullptr;
  HalFile htmlFile;
  bool firstChunk = true;  // the prolog is inspected once; see XhtmlDoctype.h
  bool parseDone = false;
  // A slice deadline suspended the parser mid-buffer; it is resumed before more is read.
  bool suspended = false;
  bool suspendedOnFinalBuffer = false;
};

VerticalSection::VerticalSection(const std::shared_ptr<Epub>& epub, const int spineIndex, GfxRenderer& renderer)
    : epub(epub),
      spineIndex(spineIndex),
      renderer(renderer),
      filePath(epub->getCachePath() + "/vsections/" + std::to_string(spineIndex) + ".bin") {}

VerticalSection::~VerticalSection() { abandonBuild(); }

void VerticalSection::abandonBuild() {
  if (!build_) return;
  const std::string tmpHtmlPath = build_->tmpHtmlPath;
  build_.reset();  // closes both files and frees the parser
  Storage.remove(tmpHtmlPath.c_str());
  Storage.remove(filePath.c_str());
  pageOffsets_.clear();
  pageCount = 0;
  loadedPageIndex_ = -1;
}

bool VerticalSection::createSectionFile(const ReaderRenderSpec& spec) {
  if (!startBuild(spec)) return false;
  BuildStep step;
  while ((step = buildSomeMore(0)) == BuildStep::InProgress) {
  }
  return step == BuildStep::Done;
}

bool VerticalSection::startBuild(const ReaderRenderSpec& spec) {
  abandonBuild();
  const int fontId = spec.fontId;
  const uint16_t viewportWidth = spec.viewportWidth;
  const uint16_t viewportHeight = spec.viewportHeight;
  const uint8_t lineSpacing = spec.lineSpacingLevel;
  const bool furiganaEnabled = spec.furiganaEnabled;
  const auto vsectionsDir = epub->getCachePath() + "/vsections";
  Storage.mkdir(vsectionsDir.c_str());

  pageOffsets_.clear();
  loadedPageIndex_ = -1;
  pageCount = 0;
  lastBuildCancelled_ = false;
  lastBuildDroppedForHeap_ = false;
  lastBuildUnstyledForHeap_ = false;

  const uint32_t buildStartMs = millis();
  // Kept for the stale-retry decision at the end: how much headroom THIS build had to work with.
  lastBuildStartMaxAlloc_ = ESP.getMaxAllocHeap();
  LOG_INF("VSC", "streamParseAndLayout start spine=%d free=%u maxAlloc=%u", spineIndex, ESP.getFreeHeap(),
          lastBuildStartMaxAlloc_);
  // Vertical placement measures each glyph's real ink extents (burasage, half-em pairing, the 3.8
  // squeeze deficits), and those measurements go through the font decompressor. A heap too tight for a
  // glyph group makes them fall back to nominal metrics silently, and the result is written to the
  // section cache where nothing re-examines it. Sample the starved count across the build and treat any
  // increase as heap degradation, which the stale stamp in finishBuild() turns into a rebuild.
  uint32_t starvedGlyphsAtStart = 0;
  if (auto* fcm = renderer.getFontCacheManager()) {
    if (auto* fd = fcm->getDecompressor()) starvedGlyphsAtStart = fd->getStarvedGlyphCount();
  }
  const auto localPath = epub->getSpineItem(spineIndex).href;
  const auto tmpHtmlPath = epub->getCachePath() + "/.tmp_v" + std::to_string(spineIndex) + ".html";

  bool success = false;
  for (int attempt = 0; attempt < 3 && !success; attempt++) {
    if (attempt > 0) {
      delay(50);
    }
    if (Storage.exists(tmpHtmlPath.c_str())) {
      Storage.remove(tmpHtmlPath.c_str());
    }
    HalFile tmpHtml;
    if (!Storage.openFileForWrite("VSC", tmpHtmlPath, tmpHtml)) {
      continue;
    }
    // The chapter HTML is fully on SD before parsing or early rendering starts, so temporarily
    // lend the framebuffer to InflateStream. This keeps the fast 16KB path available when the
    // loan is held or the heap is roomy; the popup remains on the e-ink panel during the loan.
    {
      const bool canLendFrameBuffer = renderer.hasFrameBuffer();
      GfxRenderer::FrameBufferLoan loan(renderer);
      // Same reasoning as the image path above: the loan does not cover the two chunkSize heap
      // buffers, so ask for them explicitly rather than inferring affordability from the loan.
      constexpr size_t kFastChunk = 16384;
      const bool useFastChunks = (canLendFrameBuffer || ESP.getMaxAllocHeap() >= 96 * 1024) &&
                                 ESP.getMaxAllocHeap() >= 2 * kFastChunk + 4 * 1024;
      const size_t chunkSize = useFastChunks ? kFastChunk : PARSE_BUFFER_SIZE;
      success = epub->readItemContentsToStream(localPath, tmpHtml, chunkSize);
    }
    tmpHtml.close();
    if (!success && Storage.exists(tmpHtmlPath.c_str())) {
      Storage.remove(tmpHtmlPath.c_str());
    }
  }

  if (!success) {
    LOG_ERR("VSC", "Failed to stream chapter HTML");
    return false;
  }
  // Diagnostic: bisecting a ~10KB drop seen between chapter start and the first paragraph flush --
  // isolates whether it's the HTML-to-tempfile copy (zip inflate window), the ruby-tag scan, or
  // XML_ParserCreate's own setup.
  LOG_DBG("VSC", "after readItemContentsToStream: maxAlloc=%u", ESP.getMaxAllocHeap());

  // Resolve image paths relative to the chapter's directory in the EPUB.
  std::string chapterDir;
  {
    const size_t slash = localPath.rfind('/');
    if (slash != std::string::npos) chapterDir = localPath.substr(0, slash + 1);
  }
  std::string imageBasePath = epub->getCachePath() + "/img_v" + std::to_string(spineIndex) + "_";

  // Heap, not the render task's stack: the build now outlives this call, across slices. One
  // allocation for the objects streamParseAndLayout() used to keep on its stack.
  build_ = makeUniqueNoThrow<BuildContext>(*this, spec, localPath, tmpHtmlPath, std::move(chapterDir),
                                           std::move(imageBasePath));
  if (!build_) {
    LOG_ERR("VSC", "OOM: build context");
    Storage.remove(tmpHtmlPath.c_str());
    return false;
  }
  BuildContext& b = *build_;
  b.buildStartMs = buildStartMs;
  b.starvedGlyphsAtStart = starvedGlyphsAtStart;

  if (!Storage.openFileForWrite("VSC", filePath, b.out)) {
    abandonBuild();
    return false;
  }
  // Header with placeholders; pageCount and the offset-table location aren't known until all
  // pages have been streamed out, so finishBuild() patches them by seeking back. The write mode
  // is O_RDWR (not append), so the seek-back write lands in place.
  serialization::writePod(b.out, VSECTION_FILE_VERSION);
  serialization::writePod(b.out, fontId);
  serialization::writePod(b.out, viewportWidth);
  serialization::writePod(b.out, viewportHeight);
  serialization::writePod(b.out, lineSpacing);
  const uint8_t furiganaFlag = furiganaCacheByte(spec);
  serialization::writePod(b.out, furiganaFlag);
  serialization::writePod(b.out, spec.characterSpacing);
  serialization::writePod(b.out, spec.rightMarginPx);
  serialization::writePod(b.out, spec.bookFontsSignature);
  const uint16_t pageCountPlaceholder = 0;
  const uint32_t indexOffsetPlaceholder = 0;
  serialization::writePod(b.out, pageCountPlaceholder);
  serialization::writePod(b.out, indexOffsetPlaceholder);
  const uint32_t textTotalPlaceholder = 0;
  serialization::writePod(b.out, textTotalPlaceholder);  // visibleChars
  serialization::writePod(b.out, textTotalPlaceholder);  // readableChars

  b.layout.preallocateStream();
  // Column gap (行間) in EMS -- the unit the constraint is stated in. Ruby is half an em (JLREQ
  // 3.3.3) and is drawn in this gap beside its base column, so with furigana ON the floor is half
  // an em, and the settings span the half-to-full em Japanese body text conventionally uses. With
  // furigana OFF nothing is drawn there, so every setting tightens by a quarter em. (Line height
  // would be the wrong yardstick: it carries Latin leading, 42px against a 28px em here.) A
  // Furigana Size above half widens the gap to at least the ruby (ruby::verticalColumnGapPx).
  // 漢 sets the em; あ the first-column ruby room below. Both must be resident before measuring, or
  // a not-yet-streamed glyph falls back and the fallback layout is cached.
  renderer.ensureSdCardFontReady(fontId, "\xe6\xbc\xa2\xe3\x81\x82", 0x01);  // 漢あ
  const int emPx = std::max(1, renderer.getTextAdvanceX(fontId, "\xe6\xbc\xa2", static_cast<EpdFontFamily::Style>(0)));
  const int clampedLineSpacing = std::clamp<int>(lineSpacing, 0, 2);
  static constexpr int kGapQuarterEmsWithRuby[] = {2, 3, 4};  // Tight 1/2, Normal 3/4, Wide 1 em
  static constexpr int kGapQuarterEmsPlain[] = {1, 2, 3};     // Tight 1/4, Normal 1/2, Wide 3/4 em
  const int gapQuarterEms =
      furiganaEnabled ? kGapQuarterEmsWithRuby[clampedLineSpacing] : kGapQuarterEmsPlain[clampedLineSpacing];
  const uint16_t rubyScale = spec.rubyScale;
  b.layout.setColumnGapPx(ruby::verticalColumnGapPx(emPx, gapQuarterEms, furiganaEnabled, rubyScale));
  b.layout.setCharacterSpacingPx(spec.characterSpacing);
  b.layout.setRubyShown(furiganaEnabled);
  b.layout.setRubyScale(rubyScale);
  // The first column's ruby sits in the right margin (JLREQ Fig 2.37). The bezel inset is part of
  // that margin but hidden, so only the screen margin counts. Where it is narrower than the ruby's
  // ink (a wide kana at body size, scaled as ruby draws it), the layout moves the columns left by the
  // shortfall, taken from the width left over after whole columns (see layoutPages).
  if (furiganaEnabled) {
    int insetTop = 0, insetRight = 0, insetBottom = 0, insetLeft = 0;
    renderer.getOrientedViewableTRBL(&insetTop, &insetRight, &insetBottom, &insetLeft);
    const int visibleMarginPx = std::max(0, static_cast<int>(spec.rightMarginPx) - insetRight);
    int rubyReachPx = ruby::partUp(emPx, rubyScale);
    GlyphInk ink;
    if (measureGlyphInk(renderer, fontId, 0x3042, 0, &ink) && ink.width > 0) {  // あ
      rubyReachPx = ruby::partUp(ink.left + ink.width, rubyScale);
    }
    b.layout.setRightPaddingPx(std::max(0, rubyReachPx - visibleMarginPx));
  }

  b.sink.earlyRenderFn = earlyRenderFn_;
  b.sink.earlyRenderCtx = earlyRenderCtx_;
  // Seed the shared page-request slot with the initial early-render target; page turns
  // recorded while the build runs simply overwrite it (latest wins).
  // The full build after an anchor preview keeps the request: a turn pressed while the preview
  // page was drawn is in it, counted from the same estimate.
  const bool keepRequest =
      anchorOffset_ != UINT32_MAX && !anchorPreviewOnly_ && buildPageRequest_.load(std::memory_order_relaxed) >= 0;
  if (!keepRequest) {
    buildPageRequest_.store(earlyRenderFn_ ? earlyRenderTargetPage_ : -1, std::memory_order_relaxed);
  }
  b.sink.pageRequest = &buildPageRequest_;
  b.sink.noticeFlag = &buildNoticePending_;
  b.sink.buildNoticeFn = buildNoticeFn_;
  b.sink.buildNoticeCtx = buildNoticeCtx_;
  b.sink.cancelFn = cancelFn_;
  b.sink.cancelCtx = cancelCtx_;
  b.sink.anchorOffset = anchorOffset_;
  b.sink.anchorPreviewOnly = anchorPreviewOnly_;
  b.sink.seedTarget = earlyRenderFn_ ? earlyRenderTargetPage_ : -1;
  b.sink.anchorPageFn = anchorPageFn_;
  // One build only: a later startBuild() without setAnchor() lays out from the start.
  anchorOffset_ = UINT32_MAX;
  anchorPreviewOnly_ = false;
  anchorPageFn_ = nullptr;

  // Styled blocks (borders, start offsets, hanging indents, centering, gaps): collect the
  // vertical-relevant selectors. Streams the on-disk CSS cache -- does NOT materialize the
  // rule map (heap!). The table lives for the whole build (~10-15KB for a full EBPAJ book),
  // so under heap pressure it is bounded down or skipped entirely: correct TEXT layout beats
  // styling fidelity on a tight (X3) heap, and the release below reclaims font memory first.
  if (epub->getCssParser()) {
    if (ESP.getMaxAllocHeap() < 64 * 1024) {
      if (auto* fcm = renderer.getFontCacheManager()) {
        LOG_INF("VSC", "Low heap before styled-block collect (maxAlloc=%u); releasing font memory",
                ESP.getMaxAllocHeap());
        fcm->releaseAllFontMemory();
      }
    }
    // Binary decision, no partial cap: the collector fills in CACHE order, so a reduced cap
    // silently drops whichever selectors happen to sit late in the file (confirmed earlier:
    // .k-solid boxes vanishing at a 64-entry cap). Either the full table fits, or the build
    // runs unstyled -- text-complete and still cached, see lastBuildUnstyledForHeap_.
    const uint32_t maxAllocNow = ESP.getMaxAllocHeap();
    const uint32_t freeNow = ESP.getFreeHeap();
    LOG_DBG("VSC", "styled-block table needs %u bytes contiguous (%u entries x %u); maxAlloc=%u free=%u",
            static_cast<unsigned>(MIN_MAX_ALLOC_FOR_STYLED_BLOCKS), static_cast<unsigned>(STYLED_BLOCK_TABLE_ENTRIES),
            static_cast<unsigned>(sizeof(CssParser::VerticalBlockRule)), maxAllocNow, freeNow);
    if (maxAllocNow < MIN_MAX_ALLOC_FOR_STYLED_BLOCKS || freeNow < MIN_FREE_FOR_STYLED_BLOCKS) {
      LOG_ERR("VSC", "Heap too tight for styled blocks (maxAlloc=%u, free=%u); building unstyled", maxAllocNow,
              freeNow);
      lastBuildUnstyledForHeap_ = true;
    } else {
      const CssParser::StylesheetFilter stylesheets = epub->stylesheetFilterFor(b.tmpHtmlPath, b.localPath);
      epub->getCssParser()->collectVerticalStyles(b.blockStyles, STYLED_BLOCK_TABLE_ENTRIES, &stylesheets);
      if (b.blockStyles.capacity() < STYLED_BLOCK_TABLE_ENTRIES) {
        LOG_ERR("VSC", "Styled-block table refused at reserve (maxAlloc=%u); building unstyled", ESP.getMaxAllocHeap());
        lastBuildUnstyledForHeap_ = true;
      } else if (const size_t own = epub->getCssParser()->appendChapterVerticalStyles(b.tmpHtmlPath, b.blockStyles)) {
        // The chapter's own <style> blocks, after the book's stylesheets.
        LOG_DBG("VSC", "%u styled-block selectors from the chapter's <style>", static_cast<unsigned>(own));
      }
      if (!b.blockStyles.empty()) {
        LOG_DBG("VSC", "%u styled-block selectors active", static_cast<unsigned>(b.blockStyles.size()));
      }
    }
  }

  b.extractor.sink = &b.sink;
  b.extractor.rubyHarvest = &b.sink.rubyHarvest;
  b.extractor.blockStyles = &b.blockStyles;
  buildAnchors_.clear();
  b.extractor.anchors = &buildAnchors_;
  // This spine's TOC targets (a handful: one per TOC entry pointing into the file).
  if (const int firstToc = epub->getTocIndexForSpineIndex(spineIndex); firstToc >= 0) {
    b.tocAnchors.reserve(8);
    for (int i = firstToc; i < epub->getTocItemsCount(); i++) {
      auto entry = epub->getTocItem(i);
      if (entry.spineIndex != spineIndex) break;
      if (!entry.anchor.empty()) b.tocAnchors.push_back(std::move(entry.anchor));
    }
  }
  b.extractor.tocAnchors = &b.tocAnchors;
  // Pin every buffer that lives across the whole build to its worst case NOW, while the heap
  // is freshest -- mid-build growth (doubling alloc-copy-free) plants persistent blocks in
  // the region the per-flush transients need, shredding the largest contiguous block over the
  // chapter (observed live: maxAlloc 77K -> 4K -> abort on a novel shipped as one 238KB
  // file). The streaming cadence (SOFT_FLUSH_BYTES/SOFT_FLUSH_RUNS) keeps these worst cases
  // small; same rationale as VerticalParsedText::preallocateStream().
  b.extractor.currentText.reserve(TextExtractor::SOFT_FLUSH_BYTES + 512);
  b.extractor.currentRuns.reserve(TextExtractor::SOFT_FLUSH_RUNS + 8);
  b.extractor.rubyBase.reserve(TextExtractor::RUBY_RESERVE_HINT);
  b.extractor.rubyAnnotation.reserve(TextExtractor::RUBY_RESERVE_HINT);
  // Initial allocation is guarded for the same reason as LayoutPageSink::writeOne()'s growth.
  constexpr size_t kInitialOffsetCapacity = 640;  // 2.5KB; a 240KB chapter yields ~500 pages
  constexpr size_t kOffsetHeadroom = 4 * 1024;
  constexpr size_t kInitialOffsetBytes = kInitialOffsetCapacity * sizeof(uint32_t);
  if (pageOffsets_.capacity() < kInitialOffsetCapacity &&
      ESP.getMaxAllocHeap() >= kInitialOffsetBytes + kOffsetHeadroom &&
      ESP.getFreeHeap() >= kInitialOffsetBytes + kOffsetHeadroom) {
    pageOffsets_.reserve(kInitialOffsetCapacity);
  }
  // The anchor list lives across the build too. A typical chapter has a few dozen ids; reserving
  // for those keeps its doubling growth out of the build's first flushes, and the full 1024-entry
  // cap (~28KB of pairs) is too much to pin up front.
  constexpr size_t kInitialAnchorCapacity = 64;
  constexpr size_t kInitialAnchorBytes = kInitialAnchorCapacity * sizeof(std::pair<std::string, uint32_t>);
  if (ESP.getMaxAllocHeap() >= kInitialAnchorBytes + kOffsetHeadroom &&
      ESP.getFreeHeap() >= kInitialAnchorBytes + kOffsetHeadroom) {
    buildAnchors_.reserve(kInitialAnchorCapacity);
  }

  b.parser = XML_ParserCreate(nullptr);
  if (!b.parser) {
    LOG_ERR("VSC", "OOM: XML parser");
    abandonBuild();
    return false;
  }
  LOG_DBG("VSC", "after XML_ParserCreate: maxAlloc=%u", ESP.getMaxAllocHeap());

  XML_SetDefaultHandlerExpand(b.parser, TextExtractor::defaultHandler);
  XML_SetUserData(b.parser, &b.extractor);
  XML_SetElementHandler(b.parser, TextExtractor::startElement, TextExtractor::endElement);
  XML_SetCharacterDataHandler(b.parser, TextExtractor::characterData);
  b.extractor.parser = b.parser;

  if (!Storage.openFileForRead("VSC", b.tmpHtmlPath, b.htmlFile)) {
    abandonBuild();
    return false;
  }
  b.starvedInLayout = starvedGlyphCount(renderer) - b.starvedGlyphsAtStart;
  return true;
}

VerticalSection::BuildStep VerticalSection::buildSomeMore(const uint32_t maxMillis, bool (*yieldNow)()) {
  if (!build_) return BuildStep::Failed;
  BuildContext& b = *build_;
  const uint32_t sliceStart = millis();
  const auto sliceOver = [&] {
    return maxMillis != 0 && (millis() - sliceStart >= maxMillis || (yieldNow && yieldNow()));
  };
  b.extractor.yieldNow = maxMillis != 0 ? yieldNow : nullptr;
  b.extractor.sliceDeadlineMs = maxMillis != 0 ? std::max<uint32_t>(1, sliceStart + maxMillis) : 0;
  // The starved-glyph counter is global: between slices the reader draws pages too (a menu, a
  // turn), and inside one the early render does. Only what this slice's layout measured counts.
  const uint32_t starvedBefore = starvedGlyphCount(renderer);
  const uint32_t drawnBefore = b.sink.starvedWhileDrawing;
  const auto accountStarved = [&] {
    b.starvedInLayout += (starvedGlyphCount(renderer) - starvedBefore) - (b.sink.starvedWhileDrawing - drawnBefore);
  };
  const auto inProgress = [&] {
    accountStarved();
    pageCount = static_cast<uint16_t>(pageOffsets_.size());
    return BuildStep::InProgress;
  };

  bool parseOk = true;
  if (b.suspended) {
    const XML_Status status = XML_ResumeParser(b.parser);
    if (status == XML_STATUS_SUSPENDED) return inProgress();
    b.suspended = false;
    if (status == XML_STATUS_ERROR) {
      LOG_ERR("VSC", "XML parse error at line %lu: %s", XML_GetCurrentLineNumber(b.parser),
              XML_ErrorString(XML_GetErrorCode(b.parser)));
      parseOk = false;
    } else if (b.suspendedOnFinalBuffer) {
      b.parseDone = true;
    }
  }

  // A cancelled or failed sink drops every page the rest of this file would produce, so parsing
  // on is pure waste -- and for a cancel the whole point is to hand the task back.
  while (parseOk && !b.parseDone && !b.sink.failed) {
    if (sliceOver()) return inProgress();
    void* const buf = XML_GetBuffer(b.parser, PARSE_BUFFER_SIZE);
    if (!buf) {
      LOG_ERR("VSC", "OOM: parse buffer");
      parseOk = false;
      break;
    }
    const int got = b.htmlFile.read(buf, PARSE_BUFFER_SIZE);
    if (got < 0 || (got == 0 && b.htmlFile.available() > 0)) {
      LOG_ERR("VSC", "File read error");
      parseOk = false;
      break;
    }
    const size_t len = static_cast<size_t>(got);
    const int done = b.htmlFile.available() == 0;
    if (b.firstChunk) {
      b.firstChunk = false;
      const auto patch = xhtml::findDoctypePatch(static_cast<const char*>(buf), len);
      if (patch.inject) {
        // The buffer's tail is dropped with this call; the file resumes after the old DOCTYPE.
        // No slice deadline in here: a suspension mid-prolog would leave the DOCTYPE unsent.
        const uint32_t deadline = b.extractor.sliceDeadlineMs;
        b.extractor.sliceDeadlineMs = 0;
        if (XML_ParseBuffer(b.parser, static_cast<int>(patch.keep), 0) == XML_STATUS_ERROR ||
            XML_Parse(b.parser, xhtml::kExternalDoctype, sizeof(xhtml::kExternalDoctype) - 1, 0) == XML_STATUS_ERROR ||
            !b.htmlFile.seek(patch.keep + patch.skip)) {
          LOG_ERR("VSC", "XML parse error in prolog: %s", XML_ErrorString(XML_GetErrorCode(b.parser)));
          parseOk = false;
          break;
        }
        b.extractor.sliceDeadlineMs = deadline;
        continue;
      }
    }
    const XML_Status status = XML_ParseBuffer(b.parser, static_cast<int>(len), done);
    if (status == XML_STATUS_ERROR) {
      LOG_ERR("VSC", "XML parse error at line %lu: %s", XML_GetCurrentLineNumber(b.parser),
              XML_ErrorString(XML_GetErrorCode(b.parser)));
      parseOk = false;
      break;
    }
    if (status == XML_STATUS_SUSPENDED) {
      b.suspended = true;
      b.suspendedOnFinalBuffer = done != 0;
      return inProgress();
    }
    if (done) b.parseDone = true;
  }
  accountStarved();
  return finishBuild(parseOk) ? BuildStep::Done : BuildStep::Failed;
}

bool VerticalSection::finishBuild(const bool parseOk) {
  BuildContext& b = *build_;
  b.htmlFile.close();
  destroyXmlParser(b.parser);
  b.parser = nullptr;
  b.extractor.parser = nullptr;
  Storage.remove(b.tmpHtmlPath.c_str());

  if (!parseOk) {
    abandonBuild();
    return false;
  }

  b.extractor.flushParagraph();
  b.sink.flushText(/*isFinalFlush=*/true);
  b.sink.flushPages();  // sets failed on a write error

  if (b.sink.cancelled && b.sink.anchorPreviewOnly) {
    LOG_DBG("VSC", "Anchor preview done (spine=%d)", spineIndex);
    abandonBuild();
    return false;
  }
  if (b.sink.cancelled) {
    lastBuildCancelled_ = true;
    LOG_INF("VSC", "Speculative build cancelled after %zu pages (spine=%d)", pageOffsets_.size(), spineIndex);
    abandonBuild();
    return false;
  }
  if (b.sink.failed) {
    abandonBuild();
    return false;
  }

  // OR, don't assign: the styled-block collect above may already have flagged this build
  // (unstyled fallback under heap pressure).
  // Emergency page splits count as heap degradation too: no content is lost, but pages end at
  // arbitrary fill levels, so the same usable-now/rebuild-next-open path applies (and the same
  // rebuildingFromStale_ guard breaks the loop when a retry degrades again).
  lastBuildDroppedForHeap_ = lastBuildDroppedForHeap_ || b.layout.everDroppedForHeap() || b.layout.everSplitForHeap() ||
                             b.extractor.droppedTextForHeap;
  if (b.extractor.droppedTextForHeap) LOG_ERR("VSC", "Text dropped on low heap; chapter is incomplete");
  // A page drawn between slices leaves the layout unchanged; only starved measurements make it stale.
  if (b.starvedInLayout > 0) {
    LOG_ERR("VSC", "%u glyph(s) measured without ink data on low heap; layout is approximate", b.starvedInLayout);
    lastBuildDroppedForHeap_ = true;
  }
  // Persist harvested furigana pairs; runs after the parse buffers are freed, so the
  // transient merge buffer doesn't compete with layout's peak memory.
  RubyGlossary::merge(epub->getCachePath(), b.sink.rubyHarvest);
  LOG_INF("VSC", "streamParseAndLayout: %u ms", millis() - b.buildStartMs);
  LOG_INF("VSC", "streamParseAndLayout end spine=%d pages=%zu free=%u", spineIndex, pageOffsets_.size(),
          ESP.getFreeHeap());

  HalFile& file = b.out;
  const auto indexOffset = static_cast<uint32_t>(file.position());
  for (const uint32_t off : pageOffsets_) {
    serialization::writePod(file, off);
  }
  anchorTableOffset_ = static_cast<uint32_t>(file.position());
  const auto anchorCount = static_cast<uint16_t>(buildAnchors_.size());
  serialization::writePod(file, anchorCount);
  for (const auto& [id, offset] : buildAnchors_) {
    serialization::writeString(file, id);
    serialization::writePod(file, offset);
  }
  std::vector<std::pair<std::string, uint32_t>>().swap(buildAnchors_);

  pageCount = static_cast<uint16_t>(pageOffsets_.size());
  if (!file.seek(HEADER_PAGECOUNT_OFFSET)) {
    abandonBuild();
    return false;
  }
  serialization::writePod(file, pageCount);
  serialization::writePod(file, indexOffset);
  visibleChars = b.extractor.visibleTextOffset;
  readableChars = b.extractor.readableTextChars;
  serialization::writePod(file, visibleChars);
  serialization::writePod(file, readableChars);
  // Styling was skipped but every character is present, so the file stays valid for this and later
  // opens. It is still best-effort: record the headroom like a degraded build, so an open with
  // clearly more room rebuilds it styled. Restamping it stale instead would rebuild on every open,
  // which never wins while a large SD CJK font is resident.
  if (lastBuildUnstyledForHeap_ && !lastBuildDroppedForHeap_) {
    LOG_INF("VSC", "Chapter cached without block styling (text complete); styled rebuild when heap allows");
    HalFile deg;
    const uint32_t headroom = lastLoadMaxAlloc_ ? lastLoadMaxAlloc_ : lastBuildStartMaxAlloc_;
    if (Storage.openFileForWrite("VSC", degradedPath(), deg)) serialization::writePod(deg, headroom);
  }

  // A build that dropped content on low heap produced sparse pages. Keep the file usable for
  // THIS session (offsets are in RAM, pages read back fine) but stamp version 0 so the next
  // open hits the version-mismatch path in loadSectionFile and rebuilds the chapter -- with,
  // ideally, a healthier heap -- instead of the truncation being persisted as a valid cache.
  if (lastBuildDroppedForHeap_ && !rebuildingFromStale_) {
    LOG_ERR("VSC", "Build degraded on low heap (maxAlloc=%u at start); marking section stale for rebuild",
            lastBuildStartMaxAlloc_);
    if (file.seek(0)) {
      const uint8_t staleVersion = 0;
      serialization::writePod(file, staleVersion);
    }
  } else if (lastBuildDroppedForHeap_) {
    // Kept best-effort, but not for good: record the headroom this attempt had, measured where
    // the next open measures it (the cache load that precedes a build), and retry once an open
    // finds clearly more. A retry that degrades again records its own, higher, figure.
    HalFile deg;
    const uint32_t headroom = lastLoadMaxAlloc_ ? lastLoadMaxAlloc_ : lastBuildStartMaxAlloc_;
    if (Storage.openFileForWrite("VSC", degradedPath(), deg)) serialization::writePod(deg, headroom);
    // The retry ALSO dropped. Comparing the retry's headroom against the failed build's was tried
    // and reverted: on a repeatable path (open book, switch to vertical) the heap is IDENTICAL each
    // time, so "did the heap improve" answered no forever and every open rebuilt the chapter --
    // 9.8s before the reader would even respond. Keep the best-effort cache: a few missing glyphs
    // on the densest pages beat re-indexing on every single open.
    LOG_ERR("VSC", "Stale rebuild degraded on low heap again; keeping best-effort cache to break the rebuild loop");
  }
  file.close();
  build_.reset();
  if (!lastBuildDroppedForHeap_ && !lastBuildUnstyledForHeap_ && Storage.exists(degradedPath().c_str())) {
    Storage.remove(degradedPath().c_str());
  }

  // Last page's source position. The horizontal build logs the same number ("SCT: chapter
  // spans"), and the two counters are supposed to agree character for character -- if these
  // diverge by more than roughly one page's worth of text, the two parsers have drifted and
  // cross-mode position restore is silently landing on the wrong page.
  const auto lastStart = getVisibleTextOffsetForPage(static_cast<int>(pageCount) - 1);
  LOG_DBG("VSC", "Cached %u vertical pages (streamed); chapter spans %u chars, %u anchors", pageCount,
          lastStart.value_or(0), anchorCount);
  return true;
}

bool VerticalSection::loadSectionFile(const ReaderRenderSpec& spec, const bool retryDegraded) {
  const int fontId = spec.fontId;
  const uint16_t viewportWidth = spec.viewportWidth;
  const uint16_t viewportHeight = spec.viewportHeight;
  const uint8_t lineSpacing = spec.lineSpacingLevel;
  const bool furiganaEnabled = spec.furiganaEnabled;
  // A missing cache file is the NORMAL case here, not an error: the book-progress counter probes
  // every spine's section on each page turn, and unbuilt chapters simply don't have one yet.
  // openFileForRead would print "File does not exist" per spine per probe -- pure log spam.
  lastLoadMaxAlloc_ = ESP.getMaxAllocHeap();
  if (!Storage.exists(filePath.c_str())) return false;
  // A best-effort cache from a low-heap build: rebuild once this open has clearly more room than
  // the build that produced it had at the same point.
  if (retryDegraded && Storage.exists(degradedPath().c_str())) {
    uint32_t degradedAt = 0;
    {
      HalFile deg;
      if (Storage.openFileForRead("VSC", degradedPath(), deg)) serialization::readPod(deg, degradedAt);
    }
    if (lastLoadMaxAlloc_ >= degradedAt + DEGRADED_RETRY_MARGIN) {
      LOG_INF("VSC", "Best-effort cache built at maxAlloc=%u; now %u, rebuilding", degradedAt, lastLoadMaxAlloc_);
      rebuildingFromStale_ = true;  // a retry that degrades again is kept, with its own figure
      clearCache();
      return false;
    }
  }
  HalFile file;
  if (!Storage.openFileForRead("VSC", filePath, file)) {
    return false;
  }

  uint8_t version;
  serialization::readPod(file, version);
  if (version != VSECTION_FILE_VERSION) {
    file.close();
    LOG_DBG("VSC", "Version mismatch: %u vs %u", version, VSECTION_FILE_VERSION);
    // Version 0 is the stale stamp from a build that dropped glyphs on low heap. Remember it:
    // if the RETRY build drops again, the conditions are deterministic (same book, same heap
    // shape) and re-stamping would rebuild the chapter on every open forever -- observed live
    // as a ~30s "Indexing" on each open of a whole-book-in-one-file novel.
    if (version == 0) rebuildingFromStale_ = true;
    clearCache();
    return false;
  }

  int cachedFontId;
  uint16_t cachedWidth, cachedHeight;
  uint8_t cachedLineSpacing;
  uint8_t cachedFurigana;
  serialization::readPod(file, cachedFontId);
  serialization::readPod(file, cachedWidth);
  serialization::readPod(file, cachedHeight);
  serialization::readPod(file, cachedLineSpacing);
  serialization::readPod(file, cachedFurigana);
  int8_t cachedCharacterSpacing;
  serialization::readPod(file, cachedCharacterSpacing);
  uint16_t cachedRightMargin;
  serialization::readPod(file, cachedRightMargin);
  uint32_t cachedBookFonts;
  serialization::readPod(file, cachedBookFonts);

  if (cachedFontId != fontId || cachedWidth != viewportWidth || cachedHeight != viewportHeight ||
      cachedLineSpacing != lineSpacing || cachedFurigana != furiganaCacheByte(spec) ||
      cachedCharacterSpacing != spec.characterSpacing || cachedRightMargin != spec.rightMarginPx ||
      cachedBookFonts != spec.bookFontsSignature) {
    file.close();
    LOG_DBG("VSC", "Parameter mismatch, clearing cache");
    clearCache();
    return false;
  }

  uint16_t cachedPageCount;
  uint32_t indexOffset;
  serialization::readPod(file, cachedPageCount);
  serialization::readPod(file, indexOffset);
  serialization::readPod(file, visibleChars);
  serialization::readPod(file, readableChars);

  pageOffsets_.clear();
  loadedPageIndex_ = -1;

  // finishBuild() always patches in a real index offset, even for a chapter with no pages. Zero is
  // the header's placeholder: the build never finished (power cut, reset), or is still running.
  // Not cleared here -- a build in progress owns the file; the caller's rebuild overwrites it.
  if (indexOffset == 0) {
    file.close();
    LOG_ERR("VSC", "Unfinished cache (no page index), rebuilding");
    return false;
  }

  if (cachedPageCount > 0) {
    const size_t indexBytes = static_cast<size_t>(cachedPageCount) * sizeof(uint32_t);
    if (indexOffset > file.fileSize() || file.fileSize() - indexOffset < indexBytes || !file.seek(indexOffset)) {
      file.close();
      LOG_ERR("VSC", "Bad page index offset in cache");
      clearCache();
      return false;
    }
    pageOffsets_.resize(cachedPageCount);
    const size_t want = static_cast<size_t>(cachedPageCount) * sizeof(uint32_t);
    const size_t got = file.read(reinterpret_cast<uint8_t*>(pageOffsets_.data()), want);
    if (got != want) {
      pageOffsets_.clear();
      file.close();
      LOG_ERR("VSC", "Truncated page index in cache");
      clearCache();
      return false;
    }
  }

  file.close();
  pageCount = cachedPageCount;
  anchorTableOffset_ = indexOffset + static_cast<uint32_t>(cachedPageCount) * sizeof(uint32_t);
  LOG_DBG("VSC", "Opened cache: %u vertical pages (index only, %u bytes resident)", pageCount,
          static_cast<unsigned>(pageOffsets_.size() * sizeof(uint32_t)));
  return true;
}

bool VerticalSection::clearCache() const {
  if (Storage.exists(degradedPath().c_str())) Storage.remove(degradedPath().c_str());
  if (!Storage.exists(filePath.c_str())) {
    return true;
  }
  if (!Storage.remove(filePath.c_str())) {
    LOG_ERR("VSC", "Failed to clear cache");
    return false;
  }
  LOG_DBG("VSC", "Cache cleared");
  return true;
}

std::optional<uint32_t> VerticalSection::getVisibleTextOffsetForPage(const int page) const {
  if (page < 0 || page >= static_cast<int>(pageOffsets_.size())) return std::nullopt;
  // Already resident: the loaded page carries the value, no SD access at all. This is the
  // common case (the reader asks about the page it is showing, on every progress save).
  if (loadedPageIndex_ == page) return loadedPage_.visibleTextOffset;
  HalFile file;
  if (!Storage.openFileForRead("VSC", filePath, file)) return std::nullopt;
  if (!file.seek(pageOffsets_[static_cast<size_t>(page)])) return std::nullopt;
  uint32_t offset = 0;
  if (file.read(reinterpret_cast<uint8_t*>(&offset), sizeof(offset)) != static_cast<int>(sizeof(offset))) {
    return std::nullopt;
  }
  return offset;
}

std::optional<int> VerticalSection::getPageForAnchor(const std::string& anchor) const {
  if (anchor.empty() || anchorTableOffset_ == 0 || pageCount == 0) return std::nullopt;
  HalFile file;
  if (!Storage.openFileForRead("VSC", filePath, file) || !file.seek(anchorTableOffset_)) return std::nullopt;
  // A short read is a truncated cache: fail rather than resolve the anchor to offset 0.
  uint16_t count = 0;
  if (!serialization::readPod(file, count)) return std::nullopt;
  std::string id;
  for (uint16_t i = 0; i < count; i++) {
    uint32_t offset = 0;
    if (!serialization::readString(file, id) || !serialization::readPod(file, offset)) return std::nullopt;
    if (id == anchor) {
      return getPageForVisibleTextOffset(offset & ~ANCHOR_BEFORE_IMAGE, (offset & ANCHOR_BEFORE_IMAGE) != 0);
    }
  }
  return std::nullopt;
}

void VerticalSection::findAnchorPages(const std::vector<std::string>& anchors, std::vector<int>& pages) const {
  pages.assign(anchors.size(), -1);
  if (anchors.empty() || anchorTableOffset_ == 0 || pageCount == 0) return;
  // Offsets first, pages after: getPageForVisibleTextOffset() reads the file too.
  std::vector<uint32_t> offsets(anchors.size(), UINT32_MAX);
  {
    HalFile file;
    if (!Storage.openFileForRead("VSC", filePath, file) || !file.seek(anchorTableOffset_)) return;
    uint16_t count = 0;
    if (!serialization::readPod(file, count)) return;
    std::string id;
    size_t unresolved = anchors.size();
    for (uint16_t n = 0; n < count && unresolved > 0; n++) {
      uint32_t offset = 0;
      if (!serialization::readString(file, id) || !serialization::readPod(file, offset)) break;
      for (size_t i = 0; i < anchors.size(); i++) {
        if (offsets[i] == UINT32_MAX && id == anchors[i]) {
          offsets[i] = offset;
          unresolved--;
        }
      }
    }
  }
  for (size_t i = 0; i < anchors.size(); i++) {
    if (offsets[i] == UINT32_MAX) continue;
    const auto page =
        getPageForVisibleTextOffset(offsets[i] & ~ANCHOR_BEFORE_IMAGE, (offsets[i] & ANCHOR_BEFORE_IMAGE) != 0);
    if (page) pages[i] = *page;
  }
}

std::optional<int> VerticalSection::getPageForVisibleTextOffset(const uint32_t offset,
                                                                const bool preferFirstAtOffset) const {
  if (pageOffsets_.empty()) return std::nullopt;
  HalFile file;
  if (!Storage.openFileForRead("VSC", filePath, file)) return std::nullopt;
  // Reads the first field of one page record. Returns nullopt on a bad read so a truncated
  // file degrades to "cannot resolve" (the caller falls back) rather than to a wrong page.
  auto pageStart = [&](const int page) -> std::optional<uint32_t> {
    if (!file.seek(pageOffsets_[static_cast<size_t>(page)])) return std::nullopt;
    uint32_t v = 0;
    if (file.read(reinterpret_cast<uint8_t*>(&v), sizeof(v)) != static_cast<int>(sizeof(v))) return std::nullopt;
    return v;
  };
  // Page starts are non-decreasing (pages are laid out in document order), so a plain binary
  // search finds the last page starting at or before `offset`.
  int lo = 0;
  int hi = static_cast<int>(pageOffsets_.size()) - 1;
  int best = 0;
  while (lo <= hi) {
    const int mid = lo + (hi - lo) / 2;
    const auto start = pageStart(mid);
    if (!start) return std::nullopt;
    if (*start <= offset) {
      best = mid;
      lo = mid + 1;
    } else {
      hi = mid - 1;
    }
  }
  if (preferFirstAtOffset) {
    // Pages sharing this exact start: image pages, then the text page after them. Take the first.
    while (best > 0) {
      const auto here = pageStart(best);
      const auto before = pageStart(best - 1);
      if (!here || !before) return std::nullopt;
      if (*here != offset || *before != offset) break;
      best--;
    }
  }
  return best;
}

bool VerticalSection::abandonBuildKeepingPage(const int pageIndex, VerticalPage& page) {
  bool kept = false;
  if (pageIndex == loadedPageIndex_) {
    page = std::move(loadedPage_);
    kept = true;
  }
  if (build_) {
    const std::string tmpHtmlPath = build_->tmpHtmlPath;
    build_.reset();                           // closes (and so flushes) the section file, frees the parser
    if (!kept) loadedPage_ = VerticalPage();  // another page's buffers must not sit beside the read
    if (!kept && pageIndex >= 0 && pageIndex < static_cast<int>(pageOffsets_.size())) {
      HalFile file;
      if (Storage.openFileForRead("VSC", filePath, file) && file.seek(pageOffsets_[static_cast<size_t>(pageIndex)])) {
        kept = readPage(file, page) == ReadResult::Ok;
      }
    }
    Storage.remove(tmpHtmlPath.c_str());
    Storage.remove(filePath.c_str());
  }
  pageOffsets_.clear();
  pageCount = 0;
  loadedPageIndex_ = -1;
  return kept;
}

const VerticalPage* VerticalSection::getPage() const { return getPage(currentPage); }

const VerticalPage* VerticalSection::getPage(int pageIndex) const {
  if (pageIndex < 0 || pageIndex >= static_cast<int>(pageOffsets_.size())) {
    return nullptr;
  }
  if (pageIndex == loadedPageIndex_) {
    return &loadedPage_;
  }

  // Fault the page in from the SD cache. The previous pointer returned by getPage() is
  // invalidated here -- all callers fetch-and-render one page at a time.
  loadedPageIndex_ = -1;
  ReadResult result;
  if (build_) {
    // Mid-build the section file is still open for writing: read the page back through that
    // handle, as the sink's mid-build page serving does, and return the cursor to the end.
    HalFile& out = build_->out;
    if (!build_->sink.flushPages()) return nullptr;
    const size_t endPos = out.position();
    out.flush();  // pending writes first, or a backward seek reads stale bytes
    if (!out.seek(pageOffsets_[static_cast<size_t>(pageIndex)])) {
      out.seek(endPos);
      return nullptr;
    }
    result = readPage(out, loadedPage_);
    if (!out.seek(endPos)) {
      LOG_ERR("VSC", "Failed to seek back to build position after page read-back");
      build_->sink.failed = true;  // the write cursor is lost; the next slice fails the build cleanly
      return nullptr;
    }
  } else {
    HalFile file;
    if (!Storage.openFileForRead("VSC", filePath, file)) {
      return nullptr;
    }
    if (!file.seek(pageOffsets_[static_cast<size_t>(pageIndex)])) {
      file.close();
      return nullptr;
    }
    result = readPage(file, loadedPage_);
    file.close();
  }
  // Tell the reader whether a nullptr means "transient low heap, keep the cache" or a genuine
  // failure worth clearing/rebuilding -- see lastReadHeapRefused().
  lastReadHeapRefused_ = (result == ReadResult::HeapRefused);
  if (result != ReadResult::Ok) {
    LOG_ERR("VSC", "Failed to read page %d from cache (%s)", pageIndex,
            result == ReadResult::HeapRefused ? "low heap" : "corrupt");
    return nullptr;
  }
  loadedPageIndex_ = pageIndex;
  return &loadedPage_;
}
