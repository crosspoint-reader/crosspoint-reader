#include "Section.h"

#include <ComplexShaper.h>
#include <FontCacheManager.h>
#include <GfxRenderer.h>
#include <HalStorage.h>
#include <Logging.h>
#include <Memory.h>
#include <Serialization.h>

#include <algorithm>
#include <optional>

#include "Epub/FootnoteHrefIo.h"
#include "Epub/RubyGlossary.h"
#include "Epub/css/CssParser.h"
#include "Page.h"

namespace {
// Stream an (X)HTML file and collect its distinct class-attribute tokens (case-insensitive,
// bounded). Rolling prefix matching handles `class="` split across read-chunk boundaries.
// Used to filter the CSS cache load down to the chapter's actual vocabulary.
void collectHtmlClasses(const std::string& path, std::vector<std::string>& out, const size_t maxOut) {
  out.clear();
  HalFile f;
  if (!HalStorage::getInstance().openFileForRead("SCT", path, f)) return;
  constexpr char NEEDLE[] = "class=\"";
  constexpr size_t NLEN = sizeof(NEEDLE) - 1;
  constexpr size_t READ_CHUNK = 512;
  // Heap, not stack: 512 bytes is twice the project's stack-local ceiling, and this
  // runs on the ActivityManagerRender task, which also carries full page rendering
  // (GfxRenderer, font cache, SD I/O) in the same 8 KB. A crash dump from a chapter
  // build showed this buffer's contents live on that stack.
  auto buf = makeUniqueNoThrow<uint8_t[]>(READ_CHUNK);
  if (!buf) {
    LOG_ERR("SCT", "OOM: %u bytes for class scan", static_cast<unsigned>(READ_CHUNK));
    return;  // out stays empty: the caller then loads the CSS cache unfiltered, as before
  }
  size_t matched = 0;
  bool inValue = false;
  std::string token;
  auto commit = [&]() {
    if (token.empty()) return;
    for (const auto& u : out) {
      if (u.size() == token.size() && strcasecmp(u.c_str(), token.c_str()) == 0) {
        token.clear();
        return;
      }
    }
    if (out.size() < maxOut) out.push_back(token);
    token.clear();
  };
  // Signed: HalFile::read() returns -1 on a read error, and an unsigned n would turn
  // that into 0xFFFFFFFF -- passing the `> 0` test and sending the inner loop 4 GB
  // past a 512-byte buffer.
  int n;
  while ((n = f.read(buf.get(), READ_CHUNK)) > 0 && out.size() < maxOut) {
    for (int i = 0; i < n; i++) {
      const char c = static_cast<char>(buf[i]);
      if (inValue) {
        if (c == '"') {
          commit();
          inValue = false;
        } else if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
          commit();
        } else if (token.size() < 48) {
          token.push_back(c);
        }
        continue;
      }
      if (c == NEEDLE[matched]) {
        matched++;
        if (matched == NLEN) {
          inValue = true;
          matched = 0;
        }
      } else {
        matched = (c == NEEDLE[0]) ? 1 : 0;
      }
    }
  }
  if (n < 0) {
    // A partial list is worse than none: the caller filters the CSS cache on it, so
    // missing classes drop rules and the chapter gets cached UNSTYLED -- one bad read
    // frozen into a permanent layout. Fall back to unfiltered, as the OOM path does.
    LOG_ERR("SCT", "class scan read failed, discarding partial list: %s", path.c_str());
    out.clear();
  }
}
}  // namespace
#include "hyphenation/Hyphenator.h"
#include "parsers/ChapterHtmlSlimParser.h"

namespace {
// v28: text decoration bits now include line-through in serialized wordStyles.
// v29: TextBlock word data stored as one flat arena (offset table + NUL-terminated
// text blob) instead of length-prefixed strings and per-field arrays.
// v30: Arabic shaping changed both drawing and measurement (getTextAdvanceX now
//      measures the shaped visual text); cached word positions from v29 no longer
//      match what drawText renders.
// v32: ImageBlock serializes the book-internal source href after the cache path
//      (lazy extraction: images are header-probed at build time and extracted on
//      first render).
// v33: Support <ruby> and <rt> tags. Skip <rp> tags
// -- fork versions continue above upstream's numbering --
// v46: "Book side margins" setting (honor vs ignore book CSS horizontal insets) is a layout
// input; it joins the header match params and widens the header by one bool.
// v47: text-emphasis (bouten as synthetic ruby), small-caps transform, and
// list-style-type markers change parsed section content.
// v48: gaiji inline images emit replacement text instead of image blocks.
// v49: CSS cache v12 parses per-side borders + font shorthand; sections built
// against v11 rules lack those edges/styles.
// v50: force re-parse so the furigana glossary (ruby.bin) harvests existing books.
// v51: merge of upstream 1.5.0 -- arena TextBlock, ruby group distribution, lazy image
// extraction and the incremental/partial build format all land at once.
// v52: images whose build-time extraction failed are laid out with a recoverable ImageBlock
// instead of being dropped to alt text. The byte layout is unchanged -- the bump exists to
// rebuild caches that recorded the drop, which no amount of re-rendering can undo.
// v53: aspect-mismatched images are fitted upright rather than marked rotated. A v52 cache has
// their natural dimensions baked into the block, which render() rejects as out of bounds, so
// those pages must be re-laid-out to become visible.
// v54: render() implements rotation, so those images go back to being stored rotated (natural
// dims, fitted in the rotated frame at draw time) and fill the screen again. v53 caches hold the
// upright fit and would keep showing the small version.
// v55: ImageBlock serializes `rotated` + reserveMargin_. They were never persisted, so a cached
// rotated image loaded as unrotated-with-natural-dims and drew nothing at all.
// v56: ruby lines no longer get the ruby shift baked into their cached y (render applies it),
// which was collapsing the leading after every furigana-carrying line.
// v57: bouten marks carry an ideographic space per mark so the SUP-scaled ruby run matches the
// width of the text it marks; without it the marks bunched into the middle at half width.
// v58: CSS font-size is honoured, so every TextBlock stores the font id it was laid out with
// (BlockStyle::fontId, 4 bytes after directionDefined). A v57 record has neither the field nor
// the heading-sized line positions.
// v59: CSS color/background-color become an ink mode. Every TextBlock stores it (2 bytes after
// fontId) and every PageBox stores a fill flag, so a v58 record is one byte short per box and
// mis-frames the block that follows; inverted blocks also gain a panel element a v58 page lacks.
// v60: CSS page-break-{before,after,inside} are honoured, so blocks land on different pages than
// a v59 build put them on. The byte layout is unchanged -- the bump exists because the PAGINATION
// changed, and a cached section would otherwise keep showing chapters running together.
// v61: descendant (`.callout p`) and child (`blockquote > p`) selectors match, so rules that
// were dropped for the whole life of this engine now apply -- different fonts, spacing,
// alignment and page breaks than a v60 build laid out. The byte layout is unchanged; the bump
// exists because a cached section would otherwise keep showing the unstyled result.
// v62: CSS line-height scales each block's leading, so every line after the first styled block
// sits at a different y. The byte layout is unchanged (the leading is consumed during the build
// and what is stored is the resulting positions); the bump exists because a v61 section would
// keep drawing the old spacing forever.
// v63: CSS text-transform and hyphens:none change laid-out words and line breaks; letter-spacing
// changes every tracked word position and adds one serialized byte to BlockStyle.
// v64: the PageBox border byte now packs dotted/dashed style and thickness, bottom-only borders
// are emitted at element close, and inline-block heading rules shrink to their content.
// v65: partial-border spacing now collapses adjacent vertical margins instead of adding the
// full-box clearance after headings, quotes and empty worksheet rules.
// v66: Word gaps are only suppressed for tokens glued in the source, so spaces between
//      Hangul words survive again; ruby element boundaries carry the continuation flag
//      instead.
// v67: <br> handling changed layout — a <br> after text is now a margin-stripped
//      line break (browser-like) and only a <br> whose block stays empty injects
//      the scene-break gap, so cached pages laid out by older versions no longer
//      match. Keeps <br>-per-paragraph books (common CJK formatting) from
//      re-adding container spacing at every paragraph.
// v68: aside/section/article/figure/figcaption became block tags, so their block CSS
//      (margins, padding, text-align, borders -- e.g. <aside class="box"> call-out frames)
//      now lays out. Byte layout unchanged; a v67 section was built without those boxes
//      and would keep rendering unframed forever.
// v69: TextBlock gained an optional per-word font array (inline font-size on spans) -- the
//      arena layout and its flags byte changed, so a v68 arena mis-parses under v69 framing.
//      ol/ul and td/th also route their block CSS through fromCssStyle now, and sup/sub
//      forward their tags' own font-style/weight, all of which move cached word positions.
// v70: upstream merge (their v35): the header gains a fifth uint32 offset and every page
//      records its visible-text start offset in a per-page LUT (content-based positions).
// v71: upstream merge (their v36): ruby start/end overhang reservation moved into
//      calculateRubyExtraStartOffset/EndOffset, which no longer let the adjacent word absorb
//      the overhang -- that word is on the neighbouring LINE and cannot. Line breaks move, so
//      cached pages laid out by v70 no longer match.
// v72: no format change -- CssPropertyFlags::anySet() omitted `border`, so every border-only
//      rule was discarded before it was stored and no bordered block ever picked up its edges.
//      Cached pages were laid out without those borders.
// v73: the header records whether furigana is on, and a ruby-carrying line only reserves the
//      leading its annotation needs when it is. With furigana off, pages now hold more lines,
//      so the toggle re-lays the chapter out instead of only suppressing the annotations.
// v74: a negative text-indent is bounded by the left inset in force. A hanging indent whose
//      paired margin-left was dropped (Book Margins off) drew the first line off the left edge
//      of the screen with its first character clipped; cached pages hold those positions.
// v75: a font-size on <html>/<body> is ignored -- it restates the base size, which IS the
//      reader's own font here, so honouring it sized whole books off the user's setting.
//      Cached pages hold the shrunken layout and its line positions.
// v76: upstream merge (their v37): FootnoteEntry::href grew from 96 to 256 bytes for long
//      calibre paths, so every cached footnote record shifts by 160 bytes and a v75 file
//      mis-parses under v76 framing.
// v77: upstream merge (their v38): Focus Reading line breaking changed — a visible hyphen/dash inside a word is now a
//      break opportunity, and hyphenation of a focus-split word considers the whole word
//      instead of only its regular-weight suffix. Pages cached by older versions were laid
//      out with the previous, more restrictive break set and no longer match.
// v78: upstream merge (their v39): image top margin is clamped so a full-viewport-height
//      image cannot overflow the page bottom; older caches can hold placements that panels
//      with no bottom inset refuse to draw.
// v79: upstream merge (their v40): a group ruby no longer allows a break inside it
//      (wordNoSpaceBefore cleared) and a text block no longer soft-flushes while the
//      parser is inside <ruby>. Both change where lines break, so pages cached by
//      older versions no longer match.
// v80: a ruby base wrapped in a styleless inline element (Calibre's
//      <ruby><span class="xhtml_rb">base</span><rt>...</rt></ruby> rendering of <rb>) is now
//      flushed at that element's close, so the annotation attaches to its own base instead of
//      to the preceding word. Annotated words reserve leading for their ruby, so lines move and
//      pages cached under v79 hold the wrong positions -- and the wrong furigana.
// v81: upstream merge (their v41): simple HTML table rows are laid out as positioned columns
//      instead of flattened paragraphs with synthetic row/cell labels, so any cached page
//      holding a table has the wrong geometry.
// v82: upstream merge (their v42): a text block restarted at a block element's close drops the
//      parent style's top and bottom margins, so paragraph positions shift on any page whose
//      blocks nest.
// v83: upstream merge (their v43 and v44): paragraph base direction no longer follows a
//      direction change on an inline element, and each page now stores the internal-link
//      rectangles touch navigation taps. The first moves RTL lines, the second extends the
//      serialized page body, so older caches neither match nor parse.
// v84: keeps the v83 serialized layout unchanged. In French books, a word ending in a hyphenated
//      subject pronoun ("songeai-je", "pense-t-il") is now split into extra word tokens so the
//      verb and pronoun are independently selectable for dictionary lookup, changing the token
//      count and positions on any cached page containing one.
// v85: each text block's record gains a drop cap trailer (codepoint, ink origin, glyph scale;
//      zeroed on every line that has none), and a paragraph whose CSS declares
//      `::first-letter { font-size: ... }` now reserves a column for the enlarged letter, so
//      its opening lines are broken to a narrower width and their words sit at new positions.
// v86: `::first-letter` is now also recognised in its CSS 2.1 one-colon spelling, so a book that
//      uses it gains drop caps -- and with them the reserved column and the reflowed opening
//      lines a v85 cache was built without.
// v87: a paragraph opened by an enlarged single-letter span (`<p><span class="let">L</span>...`)
//      is treated as an initial too, which is how many trade EPUBs mark one up instead of using
//      a pseudo-element at all. Its own version rather than an amendment to v86: v86 was already
//      built and run, so a v86 section on disk was laid out by a parser that did not know about
//      the span form, and reusing it would leave those books looking exactly as unfixed as
//      before -- with nothing to indicate why.
// v88: the initial no longer has to be the paragraph's FIRST token -- a French chapter opening
//      (`--<nbsp><span class="let">L</span>`) tokenizes the dash and the space ahead of it, and
//      those paragraphs now get the reserved column and reflowed opening lines too.
// v89: the drop cap record gains the opening mark's codepoint (u32, 0 when there is none), so
//      the record grew by 4 bytes and a v88 record cannot be read with the v89 framing. The mark
//      a paragraph opens with (`--` before a lettrine) now leaves the text flow WITH the initial
//      and is drawn at body size beside it, so those opening lines are broken differently too.
// v90: an inline font-size the font ladder cannot serve (a single-size SD-card reader font has
//      no 12/14/16/18pt siblings) is now honoured by scaling the glyph bitmap, snapped to an
//      eighth. `<small>` runs that used to render at body size are narrower, so every line
//      holding one breaks and positions differently. The per-word font slot carries the scale as
//      a negative tag, so the framing is unchanged.
// v91: a bordered block's closing edge is no longer pulled up past the bottom of the last line
//      inside it, so a block with little or no trailing spacing gets a slightly taller box.
//      PageBox height is computed at layout time and stored, so cached geometry must be rebuilt.
//      The framing is unchanged.
// v92: a drop cap is sized against the vertical advance its neighbouring lines are actually
//      emitted with (reader line spacing and the block's CSS line-height) instead of the raw
//      font leading. Tighter leading used to make the letter taller than the column it reserved,
//      so it ran through the first full-width line below it. The framing is unchanged.
// v93: a line's advance is floored at the ink its glyphs occupy plus a minimum gap, so a face
//      whose advanceY is under its own ascender + descender no longer lets a descender meet the
//      ascender below it. Line heights are computed at layout time and stored, so cached geometry
//      must be rebuilt. The framing is unchanged.
// v94: upstream merge (their v45 to v48). Internal EPUB links keep CSS super/subscript
//      positioning; ordered lists number their items and `list-style-type: none` suppresses
//      markers; the header gains signed characterSpacing (px) and unsigned wordSpacingPercent,
//      both part of cache validation, with each BlockStyle storing only characterSpacing; and
//      Hangul no longer breaks between syllables -- Korean wraps at spaces, justifies on word
//      spaces alone, and with hyphenation on may split where the CJK rules allow. The header
//      grew and line breaking moved, so a v93 cache neither parses nor matches.
// v95/v96: an image that does not fill the page flows inline with the text, upright; only one that
//      fills it in either dimension (at no more than its own size) gets its own page and the rotation.
// v97: upstream merge (their v49 and v50). The header gains paragraphIndentSpaces after
//      extraParagraphSpacing, part of cache validation, and a paragraph's first-line indent is
//      that many spaces wide rather than fixed. The header grew, so a v96 cache does not parse.
// v98: upstream merge (their v51). A long paragraph that is laid out in several chunks keeps
//      its first-line indent and its top spacing to the first chunk, instead of repeating them
//      mid-paragraph. Lines move on any page holding such a paragraph. The framing is unchanged.
// v99: upstream merge (their v52 to v55). Each TextBlock arena starts with one source range per
//      word (chapter-visible codepoint offsets, NFC-absorbed codepoints included) and the block
//      header gains paragraphStartWord after textBytes, both for clippings; the style byte's high
//      bit marks a discretionary hyphen. The page body grew, so a v98 cache does not parse.
// v100: upstream merge (their v56). In standard reading mode a word is split after an inner hyphen
//      or dash ("foo—bar" into "foo—" and "bar"), so lines may break there and the token count
//      changes. The framing is unchanged.
// v101: the built-in 16 and 18pt reader faces are the 14pt face enlarged, so headings and those
//      sizes lay out with new glyph metrics. The framing is unchanged.
// v102: upstream merge (their v57): widow/orphan control and headings kept with the next block,
//      forced CSS page breaks honoured again, <pre>/white-space: pre, nested em sizes, repeated
//      <br> lines, cell borders for bordered tables, and a light-gray PageBox fill for shaded
//      blocks (PageBox's fill byte is now a kind: 0 none, 1 black, 2 light gray). Pages move, so
//      older sections are rebuilt.
// v103: upstream merge (their v60): text that runs straight into a block or heading start
//      stays in its own paragraph instead of joining the new block's first word. The framing is
//      unchanged.
// v104: bordered blocks nest: a bordered block inside another draws its own frame, inset in the
//      outer one, and the content around it moves to make room. The framing is unchanged.
// v105: a PageBox stores one border spec per side (four bytes where it stored one), so each edge
//      keeps its own CSS style and width.
// v106: upstream merge (their v63/v64): static GIF images are laid out like JPEG and PNG instead
//       of being skipped, and `font-weight`/`font-style: inherit` keep the parent's emphasis
//       instead of resetting it, so lines holding either move. The framing is unchanged.
// v107: a block's font-size on an SD-card font scales its words (headings were body size).
// v108: upstream merge (their v65 to v67): justification counts a literal space after a hyphen
//       or ellipsis, and after visual reordering only a space that continues into a word; a
//       no-break space carried across a soft wrap no longer indents the next line.
// v109: emphasis dots (bouten) sit on each character of the marked run.
// v110: upstream merge (their v69 to v71): line spacing multiplies the font size instead of its
//       advanceY, SD-font layout rounds each glyph advance to pixels as drawing does, and focus
//       split offsets follow the visual run order in RTL words. Lines move. The framing is unchanged.
// v111: upstream merge (their v72 and v73): ruby layout reserves room for an overhanging
//       annotation and spaces the base under a wider one, as Chromium does; TrueType fonts
//       advance .notdef for missing glyphs. Lines move. The framing is unchanged.
// v113: upstream merge (their v74): TrueType glyph advances keep their fraction until pixel
//       placement instead of being rounded twice, so lines set in a vector font move. The framing
//       is unchanged.
// v114: upstream merge (their v75): headings are not hyphenated, so a heading that used to break
//       inside a word now wraps whole. The framing is unchanged.
// v115: IPA letters, the bullet operator and stars that no reader font has draw from the built-in
//       symbol face instead of a replacement glyph, so lines holding them move. The framing is
//       unchanged.
// v117: upstream merge (their v76): Indic text is measured as shaped glyphs (OpenType conjuncts,
//      reph, positioned marks, in the book's language; reordered vowel signs for fonts without
//      shaping data), and TextBlocks store each complex-script word's drawn form so page turns
//      never shape. The display-text flag is bit 2 here: bit 1 is the per-word font array.
// v119: the furigana byte is half the ruby scale when furigana is on (was 1); ruby size
//      sets the room above ruby lines and the ruby widths.
constexpr uint8_t SECTION_FILE_VERSION = 120;
// Written into the version field while a build is in progress; patched to
// SECTION_FILE_VERSION only when the build is finalized. An abandoned /
// crash-interrupted .bin therefore carries version 0, which loadSectionFile rejects
// as unknown and clears -- so an incomplete file is never mistaken for a valid one.
constexpr uint8_t SECTION_FILE_INCOMPLETE_VERSION = 0;
// Written when a build is suspended partway (reader exited or device slept mid-build).
// The file carries valid pages 0..pageCount-1, all LUTs, and a trailer with the parse
// watermark (bytesConsumed, totalBytes) appended after the li LUT. loadSectionFile
// accepts it so a resume shows those pages instantly; the reader extends it by
// rebuilding in the background. Uses the same header layout as SECTION_FILE_VERSION,
// so finalized files are untouched by this feature; older firmware treats the sentinel
// as an unknown version and rebuilds, which is a safe downgrade.
// MUST change in lockstep with SECTION_FILE_VERSION: the sentinel IS the partial's
// format version, so a stale-format partial otherwise passes the header check and
// only fails (noisily, via the block-decode error path) when a page is loaded.
// Derived so the pairing can't be forgotten: 0xFE for v28, 0xFD for v29, ...
constexpr uint8_t SECTION_FILE_PARTIAL_VERSION = 0xFE - (SECTION_FILE_VERSION - 28);
constexpr uint32_t HEADER_SIZE =
    sizeof(uint8_t) + sizeof(int) + sizeof(float) + sizeof(bool) + sizeof(uint8_t) + sizeof(uint16_t) +
    sizeof(uint16_t) + sizeof(uint16_t) + sizeof(bool) + sizeof(bool) + sizeof(uint8_t) + sizeof(bool) + sizeof(bool) +
    sizeof(bool) + sizeof(uint32_t) + sizeof(uint32_t) + sizeof(uint32_t) + sizeof(uint32_t) + sizeof(uint32_t) +
    sizeof(int8_t) + sizeof(uint8_t) + sizeof(uint8_t) + sizeof(uint8_t) + sizeof(uint32_t);
}  // namespace

// Out-of-line so the unique_ptr<ChapterHtmlSlimParser> in BuildContext can be
// constructed/destroyed where the parser's full definition is visible.
Section::Section(const std::shared_ptr<Epub>& epub, const int spineIndex, GfxRenderer& renderer)
    : epub(epub),
      spineIndex(spineIndex),
      renderer(renderer),
      filePath(epub->getCachePath() + "/sections/" + std::to_string(spineIndex) + ".bin") {}

// Suspend any in-progress build so every section.reset() / navigation / sleep path
// persists the pages already laid out as a partial .bin instead of discarding them
// (no-op once a build has completed or never started).
Section::~Section() { suspendBuild(); }

uint32_t Section::onPageComplete(std::unique_ptr<Page> page) {
  if (!file) {
    LOG_ERR("SCT", "File not open for writing page %d", builtPageCount_);
    return 0;
  }

  const uint32_t position = file.position();
  if (!page->serialize(file)) {
    LOG_ERR("SCT", "Failed to serialize page %d", builtPageCount_);
    return 0;
  }
  LOG_DBG("SCT", "Page %d processed", builtPageCount_);

  builtPageCount_++;
  // pageCount is the pages available to read: a rebuild over a partial only raises it
  // once it has laid out more pages than the partial already covers.
  if (builtPageCount_ > pageCount) {
    pageCount = builtPageCount_;
  }
  return position;
}

void Section::writeSectionFileHeader(const ReaderRenderSpec& spec) {
  if (!file) {
    LOG_DBG("SCT", "File not open for writing header");
    return;
  }
  static_assert(
      HEADER_SIZE == sizeof(SECTION_FILE_VERSION) + sizeof(spec.fontId) + sizeof(spec.lineCompression) +
                         sizeof(spec.extraParagraphSpacing) + sizeof(spec.paragraphIndentSpaces) +
                         sizeof(spec.paragraphAlignment) + sizeof(spec.viewportWidth) + sizeof(spec.viewportHeight) +
                         sizeof(pageCount) + sizeof(spec.hyphenationEnabled) + sizeof(spec.embeddedStyle) +
                         sizeof(spec.imageRendering) + sizeof(spec.focusReadingEnabled) + sizeof(spec.honorBookInsets) +
                         sizeof(spec.furiganaEnabled) + sizeof(spec.characterSpacing) +
                         sizeof(spec.wordSpacingPercent) + sizeof(uint8_t) + sizeof(spec.bookFontsSignature) +
                         sizeof(uint32_t) + sizeof(uint32_t) + sizeof(uint32_t) + sizeof(uint32_t) + sizeof(uint32_t),
      "Header size mismatch");
  // Written as the incomplete sentinel; finalizeBuild() patches it to
  // SECTION_FILE_VERSION as the last step, committing the file.
  serialization::writePod(file, SECTION_FILE_INCOMPLETE_VERSION);
  serialization::writePod(file, spec.fontId);
  serialization::writePod(file, spec.lineCompression);
  serialization::writePod(file, spec.extraParagraphSpacing);
  serialization::writePod(file, spec.paragraphIndentSpaces);
  serialization::writePod(file, spec.paragraphAlignment);
  serialization::writePod(file, spec.viewportWidth);
  serialization::writePod(file, spec.viewportHeight);
  serialization::writePod(file, spec.hyphenationEnabled);
  serialization::writePod(file, spec.embeddedStyle);
  serialization::writePod(file, spec.imageRendering);
  serialization::writePod(file, spec.focusReadingEnabled);
  serialization::writePod(file, spec.honorBookInsets);
  serialization::writePod(file, furiganaCacheByte(spec));
  serialization::writePod(file, spec.characterSpacing);
  serialization::writePod(file, spec.wordSpacingPercent);
  // Patterns change the layout, and a pack can be installed (or fail to load) after a build.
  serialization::writePod(file, static_cast<uint8_t>(Hyphenator::hasPatterns()));
  serialization::writePod(file, spec.bookFontsSignature);
  serialization::writePod(file, pageCount);  // Placeholder for page count (will be initially 0, patched later)
  serialization::writePod(file, static_cast<uint32_t>(0));  // Placeholder for LUT offset (patched later)
  serialization::writePod(file, static_cast<uint32_t>(0));  // Placeholder for anchor map offset (patched later)
  serialization::writePod(file, static_cast<uint32_t>(0));  // Placeholder for paragraph LUT offset (patched later)
  serialization::writePod(file, static_cast<uint32_t>(0));  // Placeholder for li LUT offset (patched later)
  serialization::writePod(file, static_cast<uint32_t>(0));  // Placeholder for visible-offset LUT (patched later)
}

bool Section::loadSectionFile(const ReaderRenderSpec& spec) {
  // Missing cache file is the normal case for unbuilt chapters (the book-progress counter
  // probes every spine per page turn) -- check silently instead of logging per probe.
  if (!Storage.exists(filePath.c_str())) return false;
  if (!Storage.openFileForRead("SCT", filePath, file)) {
    return false;
  }

  // Match parameters
  bool filePartial = false;
  {
    uint8_t version;
    serialization::readPod(file, version);
    if (version != SECTION_FILE_VERSION && version != SECTION_FILE_PARTIAL_VERSION) {
      // Explicit close() required: member variable persists beyond function scope
      file.close();
      LOG_ERR("SCT", "Deserialization failed: Unknown version %u", version);
      clearCache();
      return false;
    }
    filePartial = (version == SECTION_FILE_PARTIAL_VERSION);

    int fileFontId;
    uint16_t fileViewportWidth, fileViewportHeight;
    float fileLineCompression;
    bool fileExtraParagraphSpacing;
    uint8_t fileParagraphIndentSpaces;
    uint8_t fileParagraphAlignment;
    bool fileHyphenationEnabled;
    bool fileEmbeddedStyle;
    uint8_t fileImageRendering;
    bool fileFocusReadingEnabled;
    bool fileHonorBookInsets;
    uint8_t fileFurigana;
    int8_t fileCharacterSpacing;
    uint8_t fileWordSpacingPercent;
    uint8_t fileHyphenationPatterns;
    uint32_t fileBookFontsSignature;
    serialization::readPod(file, fileFontId);
    serialization::readPod(file, fileLineCompression);
    serialization::readPod(file, fileExtraParagraphSpacing);
    serialization::readPod(file, fileParagraphIndentSpaces);
    serialization::readPod(file, fileParagraphAlignment);
    serialization::readPod(file, fileViewportWidth);
    serialization::readPod(file, fileViewportHeight);
    serialization::readPod(file, fileHyphenationEnabled);
    serialization::readPod(file, fileEmbeddedStyle);
    serialization::readPod(file, fileImageRendering);
    serialization::readPod(file, fileFocusReadingEnabled);
    serialization::readPod(file, fileHonorBookInsets);
    serialization::readPod(file, fileFurigana);
    serialization::readPod(file, fileCharacterSpacing);
    serialization::readPod(file, fileWordSpacingPercent);
    serialization::readPod(file, fileHyphenationPatterns);
    serialization::readPod(file, fileBookFontsSignature);
    Hyphenator::setPreferredLanguage(epub->getLanguage(), spec.hyphenationEnabled);
    const uint8_t hyphenationPatterns = Hyphenator::hasPatterns() ? 1 : 0;

    if (spec.fontId != fileFontId || spec.lineCompression != fileLineCompression ||
        spec.extraParagraphSpacing != fileExtraParagraphSpacing ||
        spec.paragraphIndentSpaces != fileParagraphIndentSpaces || spec.paragraphAlignment != fileParagraphAlignment ||
        spec.viewportWidth != fileViewportWidth || spec.viewportHeight != fileViewportHeight ||
        spec.hyphenationEnabled != fileHyphenationEnabled || spec.embeddedStyle != fileEmbeddedStyle ||
        spec.imageRendering != fileImageRendering || spec.focusReadingEnabled != fileFocusReadingEnabled ||
        spec.honorBookInsets != fileHonorBookInsets || furiganaCacheByte(spec) != fileFurigana ||
        spec.characterSpacing != fileCharacterSpacing || spec.wordSpacingPercent != fileWordSpacingPercent ||
        spec.bookFontsSignature != fileBookFontsSignature || hyphenationPatterns != fileHyphenationPatterns) {
      // Name the field(s). A mismatch here throws the whole chapter away and rebuilds it, and on a
      // build long enough to be SUSPENDED (which persists a partial) an unexplained rejection is
      // indistinguishable from an infinite rebuild loop -- reported in #209 as the orientation
      // flip "indexing" three times, with the persisted page count going 164 -> 138 -> 126 as each
      // restart discarded work it already had. Which field disagrees is the whole diagnosis, and
      // it cost nothing to record.
      char why[224];
      size_t at = 0;
      const auto note = [&](const char* name, const long long want, const long long got) {
        if (at + 1 >= sizeof(why)) return;
        const int n = snprintf(why + at, sizeof(why) - at, "%s %lld!=%lld ", name, want, got);
        if (n > 0) at += static_cast<size_t>(n) < sizeof(why) - at ? static_cast<size_t>(n) : sizeof(why) - at - 1;
      };
      if (spec.fontId != fileFontId) note("fontId", spec.fontId, fileFontId);
      if (spec.lineCompression != fileLineCompression) {
        if (at + 1 < sizeof(why)) {
          const int n = snprintf(why + at, sizeof(why) - at, "lineCompression %.3f!=%.3f ",
                                 static_cast<double>(spec.lineCompression), static_cast<double>(fileLineCompression));
          if (n > 0) at += static_cast<size_t>(n) < sizeof(why) - at ? static_cast<size_t>(n) : sizeof(why) - at - 1;
        }
      }
      if (spec.extraParagraphSpacing != fileExtraParagraphSpacing)
        note("extraParagraphSpacing", spec.extraParagraphSpacing, fileExtraParagraphSpacing);
      if (spec.paragraphAlignment != fileParagraphAlignment)
        note("paragraphAlignment", spec.paragraphAlignment, fileParagraphAlignment);
      if (spec.viewportWidth != fileViewportWidth) note("viewportWidth", spec.viewportWidth, fileViewportWidth);
      if (spec.viewportHeight != fileViewportHeight) note("viewportHeight", spec.viewportHeight, fileViewportHeight);
      if (spec.hyphenationEnabled != fileHyphenationEnabled)
        note("hyphenation", spec.hyphenationEnabled, fileHyphenationEnabled);
      if (spec.embeddedStyle != fileEmbeddedStyle) note("embeddedStyle", spec.embeddedStyle, fileEmbeddedStyle);
      if (spec.imageRendering != fileImageRendering) note("imageRendering", spec.imageRendering, fileImageRendering);
      if (spec.focusReadingEnabled != fileFocusReadingEnabled)
        note("focusReading", spec.focusReadingEnabled, fileFocusReadingEnabled);
      if (spec.honorBookInsets != fileHonorBookInsets)
        note("honorBookInsets", spec.honorBookInsets, fileHonorBookInsets);
      if (furiganaCacheByte(spec) != fileFurigana) note("furigana", furiganaCacheByte(spec), fileFurigana);
      if (spec.characterSpacing != fileCharacterSpacing)
        note("characterSpacing", spec.characterSpacing, fileCharacterSpacing);
      if (spec.wordSpacingPercent != fileWordSpacingPercent)
        note("wordSpacing", spec.wordSpacingPercent, fileWordSpacingPercent);
      if (spec.bookFontsSignature != fileBookFontsSignature)
        note("bookFonts", spec.bookFontsSignature, fileBookFontsSignature);
      if (hyphenationPatterns != fileHyphenationPatterns)
        note("hyphenationPatterns", hyphenationPatterns, fileHyphenationPatterns);
      why[at] = '\0';
      file.close();
      LOG_ERR("SCT", "Cache rejected (%s): want!=file %s", filePartial ? "partial" : "complete", why);
      clearCache();
      return false;
    }
  }

  serialization::readPod(file, pageCount);

  if (filePartial) {
    // A partial's pageCount is the watermark of a suspended build. Read the watermark
    // trailer (appended after the visible-offset LUT) so estimatedTotalPages can extrapolate.
    uint32_t liLutOffset = 0;
    file.seek(HEADER_SIZE - sizeof(uint32_t) * 2);
    serialization::readPod(file, liLutOffset);
    uint32_t visibleLutOffset = 0;
    file.seek(HEADER_SIZE - sizeof(uint32_t));
    serialization::readPod(file, visibleLutOffset);
    const uint32_t trailerOffset = visibleLutOffset + static_cast<uint32_t>(pageCount) * sizeof(uint32_t);
    const bool trailerValid = pageCount > 0 && liLutOffset >= HEADER_SIZE && visibleLutOffset > liLutOffset &&
                              trailerOffset + 2 * sizeof(uint32_t) <= file.size();
    if (!trailerValid) {
      file.close();
      LOG_ERR("SCT", "Deserialization failed: malformed partial section");
      clearCache();
      pageCount = 0;
      return false;
    }
    file.seek(trailerOffset);
    serialization::readPod(file, partialBytesConsumed_);
    serialization::readPod(file, partialTotalBytes_);
    partial_ = true;
    partialPageCount_ = pageCount;
  }

  visibleChars = 0;
  readableChars = 0;
  if (!filePartial) {
    uint32_t visibleLutOffset = 0;
    file.seek(HEADER_SIZE - sizeof(uint32_t));
    serialization::readPod(file, visibleLutOffset);
    if (visibleLutOffset >= HEADER_SIZE + 2 * sizeof(uint32_t) && visibleLutOffset <= file.size()) {
      file.seek(visibleLutOffset - 2 * sizeof(uint32_t));
      serialization::readPod(file, visibleChars);
      serialization::readPod(file, readableChars);
    }
  }

  // Explicit close() required: member variable persists beyond function scope
  file.close();
  // A 0-page section is never legitimate for a real chapter -- it means a build went wrong.
  // Treating it as valid would show an empty chapter forever (cache poisoning); rebuild instead.
  if (pageCount == 0) {
    LOG_ERR("SCT", "Cached section has 0 pages; discarding for rebuild");
    clearCache();
    return false;
  }
  LOG_DBG("SCT", "Deserialization succeeded: %d pages%s", pageCount, filePartial ? " (partial)" : "");
  return true;
}

// Your updated class method (assuming you are using the 'SD' object, which is a wrapper for a specific filesystem)
bool Section::clearCache() const {
  const std::string tmpBin = binTmpPath();
  if (Storage.exists(tmpBin.c_str())) {
    Storage.remove(tmpBin.c_str());
  }
  if (!Storage.exists(filePath.c_str())) {
    LOG_DBG("SCT", "Cache does not exist, no action needed");
    return true;
  }

  if (!Storage.remove(filePath.c_str())) {
    LOG_ERR("SCT", "Failed to clear cache");
    return false;
  }

  LOG_DBG("SCT", "Cache cleared successfully");
  return true;
}

bool Section::createSectionFile(const ReaderRenderSpec& spec, const std::function<void()>& popupFn) {
  // One-shot build: start, then lay out the whole section in a single pass.
  if (!startBuild(spec, popupFn)) {
    return false;
  }
  if (!buildSomeMore(0)) {  // 0 = build to completion
    return false;
  }
  return buildComplete_;
}

bool Section::startBuild(const ReaderRenderSpec& spec, const std::function<void()>& popupFn) {
  if (build_) {
    LOG_ERR("SCT", "startBuild called while a build is already active");
    return false;
  }
  // Reclaim rebuildable font caches before CSS and layout allocations. Upstream calls
  // releaseSdFontCaches() here; this fork renamed and widened that to releaseAllFontMemory(),
  // which additionally surrenders the FontDecompressor glyph slab (~24KB) -- strictly more of
  // what this call site wants, and what the fork's other heap-critical paths already use.
  if (auto* fontCache = renderer.getFontCacheManager()) {
    fontCache->releaseAllFontMemory();
  }
  buildComplete_ = false;
  builtPageCount_ = 0;
  // Pages from a loaded partial stay readable (from filePath) while this build writes
  // to the tmp .bin, so availability never drops below the partial's watermark.
  pageCount = partial_ ? partialPageCount_ : 0;

  // Remove a stale tmp .bin from a crash-interrupted build; this build recreates it.
  {
    const std::string staleTmp = binTmpPath();
    if (Storage.exists(staleTmp.c_str())) {
      Storage.remove(staleTmp.c_str());
    }
  }

  const auto localPath = epub->getSpineItem(spineIndex).href;
  const auto htmlDir = epub->getCachePath() + "/html";
  const auto htmlPath = htmlDir + "/" + std::to_string(spineIndex) + ".html";
  const auto tmpHtmlPath = htmlDir + "/.tmp_" + std::to_string(spineIndex) + ".html";

  // Create cache directory if it doesn't exist
  {
    const auto sectionsDir = epub->getCachePath() + "/sections";
    Storage.mkdir(sectionsDir.c_str());
  }

  // Reuse the previously unzipped HTML if we already have it. The unzipped HTML is keyed only on the
  // book (it lives in the per-book cache dir), not on render settings, so it survives the invalidation
  // that wipes the layout (.bin) caches when font/margin/orientation change -- rebuilds then skip zip
  // inflation entirely. It's promoted by an atomic rename as soon as the inflate succeeds (below), so
  // even a window-only giant spine -- whose .bin never finalizes -- still caches its HTML, letting a
  // reopen skip the multi-second inflate. If htmlPath exists it is known-complete.
  const bool reusedHtml = Storage.exists(htmlPath.c_str());
  bool htmlCached = reusedHtml;
  if (reusedHtml) {
    LOG_DBG("SCT", "Reusing cached HTML %s", htmlPath.c_str());
  } else {
    Storage.mkdir(htmlDir.c_str());

    // Retry logic for SD card timing issues
    bool streamed = false;
    uint32_t fileSize = 0;
    for (int attempt = 0; attempt < 3 && !streamed; attempt++) {
      if (attempt > 0) {
        LOG_DBG("SCT", "Retrying stream (attempt %d)...", attempt + 1);
        delay(50);  // Brief delay before retry
      }

      // Remove any incomplete file from previous attempt before retrying
      if (Storage.exists(tmpHtmlPath.c_str())) {
        Storage.remove(tmpHtmlPath.c_str());
      }

      HalFile tmpHtml;
      if (!Storage.openFileForWrite("SCT", tmpHtmlPath, tmpHtml)) {
        continue;
      }
      // Larger chunks mean far fewer SD writes inflating the HTML; a 1KB chunk turned a 584KB
      // single-spine novel into ~570 tiny writes (multi-second). 8KB keeps the transient buffers
      // small while cutting the write count 8x.
      {
        // No block for the 32KB inflate window: lend the framebuffer to InflateStream, as the
        // vertical build does. The page stays on the panel; the loan marks the buffer stale.
        std::optional<GfxRenderer::FrameBufferLoan> loan;
        if (ESP.getMaxAllocHeap() < INFLATE_HEAP_NEEDED && renderer.hasFrameBuffer()) loan.emplace(renderer);
        streamed = epub->readItemContentsToStream(localPath, tmpHtml, 8192);
      }
      fileSize = tmpHtml.size();
      // Explicitly close() file before calling Storage.remove()
      tmpHtml.close();

      // If streaming failed, remove the incomplete file immediately
      if (!streamed && Storage.exists(tmpHtmlPath.c_str())) {
        Storage.remove(tmpHtmlPath.c_str());
        LOG_DBG("SCT", "Removed incomplete temp file after failed attempt");
      }
    }

    if (!streamed) {
      LOG_ERR("SCT", "Failed to stream item contents to temp file after retries");
      return false;
    }

    LOG_DBG("SCT", "Streamed temp HTML to %s (%d bytes)", tmpHtmlPath.c_str(), fileSize);

    // Promote to the persistent HTML cache immediately -- the inflate is complete and the bytes are
    // valid regardless of whether the layout build finishes, so reopening (even a window-only spine
    // that never finalizes its .bin) skips re-inflation. If the rename fails we just parse the temp.
    if (Storage.rename(tmpHtmlPath.c_str(), htmlPath.c_str())) {
      htmlCached = true;
    } else {
      LOG_DBG("SCT", "Failed to promote HTML cache; parsing from temp");
    }
  }

  if (!Storage.openFileForWrite("SCT", binTmpPath(), file)) {
    if (!reusedHtml) Storage.remove(tmpHtmlPath.c_str());
    return false;
  }
  // Before the header, which records whether the language's patterns loaded.
  Hyphenator::setPreferredLanguage(epub->getLanguage(), spec.hyphenationEnabled);
  // Header is written with the incomplete-version sentinel; finalizeBuild() commits it.
  writeSectionFileHeader(spec);

  auto ctx = makeUniqueNoThrow<BuildContext>();
  if (!ctx) {
    LOG_ERR("SCT", "OOM: BuildContext");
    file.close();
    Storage.remove(binTmpPath().c_str());
    if (!reusedHtml) Storage.remove(tmpHtmlPath.c_str());
    return false;
  }
  // htmlCached == "htmlPath is the live cache" (reused, or just promoted). finalizeBuild/abandonBuild
  // then leave the cached HTML alone; only an un-promoted temp (rename failed) is theirs to clean up.
  ctx->reusedHtml = htmlCached;
  ctx->htmlPath = htmlPath;
  ctx->tmpHtmlPath = tmpHtmlPath;
  ctx->parsePath = htmlCached ? htmlPath : tmpHtmlPath;

  // Derive the content base directory and image cache path prefix for the parser
  const size_t lastSlash = localPath.find_last_of('/');
  ctx->contentBase = (lastSlash != std::string::npos) ? localPath.substr(0, lastSlash + 1) : "";
  ctx->imageBasePath = epub->getCachePath() + "/img_" + std::to_string(spineIndex) + "_";

  if (spec.embeddedStyle) {
    ctx->cssParser = epub->getCssParser();
    if (ctx->cssParser) {
      // The rule map needs tens of KB of small allocations; mid-session the font caches
      // usually hold the largest blocks. Release them first (they reload lazily) instead of
      // letting the load abort and the build retry forever.
      if (ESP.getMaxAllocHeap() < 64 * 1024) {
        if (auto* fcm = renderer.getFontCacheManager()) {
          LOG_INF("SCT", "Low heap before CSS load (maxAlloc=%u); releasing font memory", ESP.getMaxAllocHeap());
          fcm->releaseAllFontMemory();
        }
      }
      // Load only the rules this chapter can actually use: the HTML is already on disk, so
      // scan its class attributes and filter the cache load on them. The full EBPAJ table
      // (observed at the 1500-rule cap) cannot fit mid-session; a chapter's own vocabulary is
      // a few dozen classes.
      std::vector<std::string> usedClasses;
      collectHtmlClasses(ctx->parsePath, usedClasses, 64);
      LOG_DBG("SCT", "%u distinct classes in chapter html", static_cast<unsigned>(usedClasses.size()));
      // ...and only the stylesheets it links: rules from a stylesheet meant for other pages (an
      // image page's centred body) must not apply here.
      const CssParser::StylesheetFilter stylesheets = epub->stylesheetFilterFor(ctx->parsePath, localPath);
      if (!ctx->cssParser->loadFromCache(&usedClasses, &stylesheets)) {
        LOG_ERR("SCT", "Failed to load CSS from cache");
        // Low heap is the one failure where retrying can succeed: the cache file is VALID, the
        // rule table just doesn't fit right now. Building anyway would persist this chapter
        // UNSTYLED as a valid section -- permanent wrong layout. Abort; the next open retries.
        // A genuinely missing/absent cache (flag false) still builds unstyled, as before.
        if (ctx->cssParser->cacheLoadFailedForHeap()) {
          LOG_ERR("SCT", "CSS cache didn't fit in heap; aborting section build for retry");
          ctx->cssParser->clear();
          file.close();
          Storage.remove(binTmpPath().c_str());
          if (!reusedHtml) Storage.remove(tmpHtmlPath.c_str());
          return false;
        }
      }
      // The chapter's own <style> blocks, after the book's stylesheets.
      if (ctx->cssParser->loadStyleBlocks(ctx->parsePath)) {
        LOG_DBG("SCT", "Chapter <style> blocks loaded (%u rules in all)",
                static_cast<unsigned>(ctx->cssParser->ruleCount()));
      }
    }
  }

  // Collect TOC anchors for this spine so the parser can insert page breaks at chapter boundaries
  std::vector<std::string> tocAnchors;
  const int startTocIndex = epub->getTocIndexForSpineIndex(spineIndex);
  if (startTocIndex >= 0) {
    for (int i = startTocIndex; i < epub->getTocItemsCount(); i++) {
      auto entry = epub->getTocItem(i);
      if (entry.spineIndex != spineIndex) break;
      if (!entry.anchor.empty()) {
        tocAnchors.push_back(std::move(entry.anchor));
      }
    }
  }

  // The parser stores the path/contentBase/imageBasePath by reference, so they must
  // live in the BuildContext (which outlives the parser). The page-complete callback
  // captures the BuildContext pointer to append to its in-RAM LUT; build_ owns the
  // context for the parser's whole lifetime.
  BuildContext* ctxPtr = ctx.get();
  // Ruby widths and the room above ruby lines are measured at this scale (RubySize.h).
  renderer.setRubyScale(spec.rubyScale);
  ctx->parser = makeUniqueNoThrow<ChapterHtmlSlimParser>(
      epub, ctxPtr->parsePath, renderer, spec.fontId, spec.lineCompression, spec.extraParagraphSpacing,
      spec.paragraphAlignment, spec.viewportWidth, spec.viewportHeight, spec.hyphenationEnabled,
      spec.focusReadingEnabled, spec.furiganaEnabled,
      [this, ctxPtr](std::unique_ptr<Page> page, const uint16_t paragraphIndex, const uint16_t listItemIndex,
                     const uint32_t visibleTextOffset) {
        // An empty page in the LUT reads back as a blank screen the reader can't skip past.
        if (page && !page->elements.empty()) {
          ctxPtr->lut.push_back(
              {this->onPageComplete(std::move(page)), paragraphIndex, listItemIndex, visibleTextOffset});
        }
      },
      spec.embeddedStyle, ctxPtr->contentBase, ctxPtr->imageBasePath, spec.imageRendering, std::move(tocAnchors),
      popupFn, ctxPtr->cssParser, spec.honorBookInsets);
  if (!ctx->parser) {
    LOG_ERR("SCT", "OOM: ChapterHtmlSlimParser");
    if (ctx->cssParser) ctx->cssParser->clear();
    file.close();
    Storage.remove(binTmpPath().c_str());
    if (!reusedHtml) Storage.remove(tmpHtmlPath.c_str());
    return false;
  }

  ctx->parser->setTextSpacing(spec.characterSpacing, spec.wordSpacingPercent);
  ctx->parser->setParagraphIndentSpaces(spec.paragraphIndentSpaces);
  ComplexShaper::setDocumentLanguage(epub->getLanguage().c_str());
  build_ = std::move(ctx);

  if (!build_->parser->beginParse()) {
    LOG_ERR("SCT", "Failed to begin parse");
    abandonBuild();
    return false;
  }
  build_->totalBytes = build_->parser->parseTotalBytes();
  return true;
}

bool Section::buildSomeMore(const int maxPages, const uint32_t maxMillis, bool (*yieldNow)()) {
  if (!build_ || !build_->parser) {
    LOG_ERR("SCT", "buildSomeMore with no active build");
    return false;
  }
  // Pace on pages laid out by THIS build, not pageCount: during a rebuild over a partial,
  // pageCount stays pinned at the partial's watermark until the build passes it, which
  // would otherwise turn one "small" chunk into a blocking rebuild of the whole watermark.
  const int startCount = builtPageCount_;
  const uint32_t startMs = millis();
  for (;;) {
    const auto status = build_->parser->parseStep();
    if (status == ChapterHtmlSlimParser::ParseStatus::Error) {
      LOG_ERR("SCT", "Parse error during incremental build");
      // A cached extraction that does not parse is poison, not truth: a chapter HTML write
      // cut short leaves a file that "exists" and is then reused on every open, failing at
      // line 1 forever. Delete it so the next attempt re-extracts from the EPUB. Fresh
      // extractions parse from tmpHtmlPath and stay abandonBuild's to clean.
      const bool parsedCachedHtml = build_->parsePath == build_->htmlPath;
      const std::string poisoned = build_->htmlPath;
      abandonBuild();
      if (parsedCachedHtml && Storage.exists(poisoned.c_str())) {
        LOG_ERR("SCT", "Deleting unparseable cached HTML %s", poisoned.c_str());
        Storage.remove(poisoned.c_str());
      }
      return false;
    }
    if (status == ChapterHtmlSlimParser::ParseStatus::Done) {
      return finalizeBuild();
    }
    // ParseStatus::More: yield once we've laid out the requested number of pages, once the
    // caller's time budget is spent, or as soon as the caller has something more urgent to do.
    // One parse step is the floor: a single slow page still runs to completion.
    if ((maxPages > 0 && (builtPageCount_ - startCount) >= maxPages) || (yieldNow && yieldNow())) {
      build_->bytesConsumed = build_->parser->parseBytesConsumed();
      return true;
    }
    if (maxMillis > 0 && millis() - startMs >= maxMillis) {
      build_->bytesConsumed = build_->parser->parseBytesConsumed();
      return true;
    }
  }
}

bool Section::hasHtmlCache() const {
  const std::string htmlPath = epub->getCachePath() + "/html/" + std::to_string(spineIndex) + ".html";
  return Storage.exists(htmlPath.c_str());
}

std::optional<uint16_t> Section::findAnchorDuringBuild(const std::string& anchor) const {
  if (!build_ || !build_->parser) return std::nullopt;
  for (const auto& [key, page] : build_->parser->getAnchors()) {
    if (key == anchor) return page;
  }
  return std::nullopt;
}

std::optional<uint16_t> Section::findAnchor(const std::string& anchor) const {
  if (const auto page = findAnchorDuringBuild(anchor)) {
    return page;
  }
  // Fall back to the on-disk anchor map: a finalized section, or a partial whose map
  // covers everything up to its watermark (nullopt past it -- build further and retry).
  return getPageForAnchor(anchor);
}

void Section::findAnchorPages(const std::vector<std::string>& anchors, std::vector<int>& pages) const {
  pages.assign(anchors.size(), -1);
  size_t unresolved = anchors.size();
  if (build_ && build_->parser) {
    for (const auto& [key, page] : build_->parser->getAnchors()) {
      for (size_t i = 0; i < anchors.size(); i++) {
        if (pages[i] < 0 && key == anchors[i]) {
          pages[i] = page;
          unresolved--;
        }
      }
    }
  }
  if (unresolved == 0) return;

  HalFile f;
  if (!openCommittedFile(f)) return;
  const uint32_t fileSize = f.size();
  f.seek(HEADER_SIZE - sizeof(uint32_t) * 4);
  uint32_t anchorMapOffset;
  serialization::readPod(f, anchorMapOffset);
  if (anchorMapOffset == 0 || anchorMapOffset >= fileSize) return;
  f.seek(anchorMapOffset);
  uint16_t count;
  serialization::readPod(f, count);
  std::string key;
  for (uint16_t n = 0; n < count && unresolved > 0; n++) {
    uint16_t page;
    serialization::readString(f, key);
    serialization::readPod(f, page);
    for (size_t i = 0; i < anchors.size(); i++) {
      if (pages[i] < 0 && key == anchors[i]) {
        pages[i] = page;
        unresolved--;
      }
    }
  }
}

uint16_t Section::estimatedTotalPages() const {
  // Extrapolation from a suspended session's watermark trailer. A static snapshot, so no EMA
  // damping is needed. Also the best guess while a rebuild is running but hasn't laid out
  // enough pages yet to extrapolate from its own progress.
  const auto partialEstimate = [this]() -> uint16_t {
    if (!partial_ || partialBytesConsumed_ == 0 || partialTotalBytes_ <= partialBytesConsumed_) {
      return pageCount;
    }
    const uint64_t est = static_cast<uint64_t>(partialPageCount_) * partialTotalBytes_ / partialBytesConsumed_;
    if (est <= pageCount) return pageCount;
    return est > 60000 ? 60000 : static_cast<uint16_t>(est);
  };

  if (!build_) {
    return partial_ ? partialEstimate() : pageCount;  // partial -> extrapolate, finalized -> exact
  }
  const uint32_t consumed = build_->bytesConsumed;
  const uint32_t total = build_->totalBytes;
  if (builtPageCount_ == 0 || consumed == 0 || total <= consumed) return partialEstimate();

  // Raw extrapolation: scale the pages built so far by the fraction of HTML still unparsed. This
  // re-derives from a growing, non-uniform sample, so it jitters up and down as the build crosses
  // dense vs sparse regions of the chapter.
  const uint64_t raw = static_cast<uint64_t>(builtPageCount_) * total / consumed;

  // Damp that jitter with an exponential moving average. Step it once per build advance (keyed on
  // bytesConsumed) rather than per status-bar redraw, so the smoothing rate doesn't depend on how
  // often we repaint. As the build nears the end, consumed -> total and raw -> the built count, so
  // the average settles onto the true count (and finalizeBuild then returns the exact pageCount).
  constexpr float ALPHA = 0.25f;  // weight of each new sample; lower = steadier but slower to settle
  if (build_->smoothedEstimate <= 0) {
    build_->smoothedEstimate = static_cast<float>(raw);  // seed on the first estimate
  } else if (consumed != build_->smoothedAtConsumed) {
    build_->smoothedEstimate += ALPHA * (static_cast<float>(raw) - build_->smoothedEstimate);
  }
  build_->smoothedAtConsumed = consumed;

  const uint64_t est = static_cast<uint64_t>(build_->smoothedEstimate + 0.5f);
  if (est <= pageCount) return pageCount;  // never fewer than the pages already available
  return est > 60000 ? 60000 : static_cast<uint16_t>(est);
}

// Write the LUTs and anchor map into the open tmp .bin, patch the header with the built
// page count and table offsets, stamp `version` as the commit point, then swap the tmp
// file over filePath. For SECTION_FILE_PARTIAL_VERSION a watermark trailer
// (bytesConsumed, totalBytes) is appended after the li LUT so a later open can estimate
// the total page count. The parser must still be alive (anchors are read from it).
// On failure the tmp is removed and any pre-existing file at filePath is left intact.
bool Section::commitBuildFile(const uint8_t version, const uint32_t bytesConsumed, const uint32_t totalBytes) {
  const bool asPartial = (version == SECTION_FILE_PARTIAL_VERSION);

  const auto failCommit = [this]() {
    // Explicit close() required before remove (member variable, O_RDWR handle).
    file.close();
    Storage.remove(binTmpPath().c_str());
    return false;
  };

  const uint32_t lutOffset = file.position();
  for (const auto& entry : build_->lut) {
    if (entry.fileOffset == 0) {
      LOG_ERR("SCT", "Failed to write LUT due to invalid page positions");
      return failCommit();
    }
    serialization::writePod(file, entry.fileOffset);
  }

  // Write anchor-to-page map for fragment navigation (e.g. footnote targets). For a
  // partial, skip anchors that landed on the incomplete trailing page the suspend drops.
  const uint32_t anchorMapOffset = file.position();
  const auto& anchors = build_->parser->getAnchors();
  uint16_t anchorCount = 0;
  for (const auto& [anchor, page] : anchors) {
    if (!asPartial || page < builtPageCount_) anchorCount++;
  }
  serialization::writePod(file, anchorCount);
  for (const auto& [anchor, page] : anchors) {
    if (asPartial && page >= builtPageCount_) continue;
    serialization::writeString(file, anchor);
    serialization::writePod(file, page);
  }

  const uint32_t paragraphLutOffset = file.position();
  serialization::writePod(file, static_cast<uint16_t>(build_->lut.size()));
  for (const auto& entry : build_->lut) {
    serialization::writePod(file, entry.paragraphIndex);
  }

  const uint32_t liLutFileOffset = static_cast<uint32_t>(file.position());
  for (const auto& entry : build_->lut) {
    serialization::writePod(file, entry.listItemIndex);
  }

  // Chapter text totals, read back from the 8 bytes ahead of the visible-offset LUT. A partial
  // has not seen the chapter's end, so it stores zeros.
  visibleChars = asPartial ? 0 : build_->parser->getVisibleTextChars();
  readableChars = asPartial ? 0 : build_->parser->getReadableTextChars();
  serialization::writePod(file, visibleChars);
  serialization::writePod(file, readableChars);

  const uint32_t visibleLutFileOffset = static_cast<uint32_t>(file.position());
  for (const auto& entry : build_->lut) {
    serialization::writePod(file, entry.visibleTextOffset);
  }

  if (asPartial) {
    // Watermark trailer, located on load immediately after the visible-offset LUT.
    serialization::writePod(file, bytesConsumed);
    serialization::writePod(file, totalBytes);
  }

  // Section-wide footnote table: every footnote reference in the chapter with the page it
  // appears on, so the footnote panel can show the whole chapter's notes (not just the
  // current page's). Located via its offset in the file's FINAL 4 bytes -- appending instead
  // of widening the header keeps every HEADER_SIZE-relative seek untouched, and keeps the
  // partial watermark trailer (located from liLutOffset) where loadSectionFile expects it.
  {
    const uint32_t footnoteTableOffset = static_cast<uint32_t>(file.position());
    const auto& sectionFootnotes = build_->parser->getSectionFootnotes();
    uint16_t footnoteCount = 0;
    for (const auto& [pageIdx, fn] : sectionFootnotes) {
      (void)fn;
      if (!asPartial || pageIdx < builtPageCount_) footnoteCount++;
    }
    serialization::writePod(file, footnoteCount);
    for (const auto& [pageIdx, fn] : sectionFootnotes) {
      if (asPartial && pageIdx >= builtPageCount_) continue;
      serialization::writePod(file, pageIdx);
      file.write(reinterpret_cast<const uint8_t*>(fn.number), sizeof(fn.number));
      writeFootnoteHref(file, fn.href);
    }
    serialization::writePod(file, footnoteTableOffset);
  }

  // Patch header with the built page count and section offsets...
  file.seek(HEADER_SIZE - sizeof(uint32_t) * 5 - sizeof(builtPageCount_));
  serialization::writePod(file, builtPageCount_);
  serialization::writePod(file, lutOffset);
  serialization::writePod(file, anchorMapOffset);
  serialization::writePod(file, paragraphLutOffset);
  serialization::writePod(file, liLutFileOffset);
  serialization::writePod(file, visibleLutFileOffset);
  // ...then commit by overwriting the sentinel version with the real one. Writing the
  // version last makes it the commit point: a crash before here leaves version 0.
  file.seek(0);
  serialization::writePod(file, version);
  // Explicit close() required: member variable persists beyond function scope
  file.close();

  // Swap into place. A crash between remove and rename loses the old file but keeps a
  // fully-committed tmp; the next build just removes it and rebuilds.
  //
  // remove()'s result must be checked: SdFat's rename() won't overwrite an existing
  // destination, so falling through to rename() after a failed remove() would just fail
  // rename() too -- and the failure branch below discards the freshly-built tmp as cleanup,
  // silently throwing away a successful rebuild while leaving the old (usually already-corrupt,
  // since that's typically why a rebuild was triggered) file in place. Every subsequent load
  // would then re-detect the same corruption, retrigger the same rebuild, and hit the same
  // stuck remove() again -- a loop that never makes progress. Bail out here instead so the
  // failure is reported once rather than repeated forever.
  if (Storage.exists(filePath.c_str()) && !Storage.remove(filePath.c_str())) {
    LOG_ERR("SCT", "Failed to remove stale section before swap");
    Storage.remove(binTmpPath().c_str());
    return false;
  }
  if (!Storage.rename(binTmpPath().c_str(), filePath.c_str())) {
    LOG_ERR("SCT", "Failed to move built section into place");
    Storage.remove(binTmpPath().c_str());
    return false;
  }
  return true;
}

bool Section::finalizeBuild() {
  // Flush the trailing page (emits the last page via the completePageFn into the LUT).
  // A false return means layout dropped content (OOM); committing would persist a
  // section cache with holes in the text, so abandon the build instead.
  if (!build_->parser->finishParse()) {
    LOG_ERR("SCT", "Parse finalize failed; abandoning section build");
    abandonBuild();
    return false;
  }

  // Persist harvested furigana pairs for the per-book glossary (see RubyGlossary); runs
  // after the parse so the transient merge buffer doesn't compete with layout's peak memory.
  RubyGlossary::merge(epub->getCachePath(), build_->parser->rubyHarvest);

  if (!build_->reusedHtml) {
    // Parse succeeded: promote the freshly unzipped HTML to the persistent cache so future
    // rebuilds skip zip inflation. If promotion fails, drop the temp -- the build still succeeded.
    if (!Storage.rename(build_->tmpHtmlPath.c_str(), build_->htmlPath.c_str())) {
      LOG_DBG("SCT", "Failed to promote HTML cache, removing temp");
      Storage.remove(build_->tmpHtmlPath.c_str());
    }
  }

  // See the matching "chapter spans" line in VerticalSection: these two numbers come from
  // independent parsers that must count visible characters identically.
  if (build_ && !build_->lut.empty()) {
    LOG_DBG("SCT", "Chapter spans %u chars over %u pages", build_->lut.back().visibleTextOffset, pageCount);
  }
  const bool committed = commitBuildFile(SECTION_FILE_VERSION, 0, 0);
  if (build_->cssParser) build_->cssParser->releasePools();
  build_.reset();
  if (!committed) {
    // commitBuildFile removed filePath before the failed swap, so nothing valid remains.
    partial_ = false;
    partialPageCount_ = 0;
    pageCount = 0;
    builtPageCount_ = 0;
    return false;
  }
  buildComplete_ = true;
  partial_ = false;
  partialPageCount_ = 0;
  pageCount = builtPageCount_;
  // Drop caches grown beside parser allocations so prewarming can reuse the freed space.
  if (auto* fontCache = renderer.getFontCacheManager()) {
    fontCache->releaseAllFontMemory();  // upstream's releaseSdFontCaches()
  }
  return true;
}

bool Section::suspendBuild() {
  if (!build_) return pageCount > 0;

  // Only worth persisting if this build produced pages a pre-existing partial doesn't
  // already cover; otherwise keep the older (bigger) partial and just drop the tmp.
  const bool worthKeeping = builtPageCount_ > 0 && (!partial_ || builtPageCount_ > partialPageCount_);

  bool committed = false;
  if (worthKeeping) {
    // Capture the parse watermark and commit before tearing the parser down (the anchor
    // map is read from it). The incomplete trailing page is intentionally not flushed:
    // only fully laid-out pages are persisted, and the rebuild re-derives the rest.
    const uint32_t consumed = static_cast<uint32_t>(build_->parser->parseBytesConsumed());
    committed = commitBuildFile(SECTION_FILE_PARTIAL_VERSION, consumed, build_->totalBytes);
    if (committed) {
      partial_ = true;
      partialPageCount_ = builtPageCount_;
      partialBytesConsumed_ = consumed;
      partialTotalBytes_ = build_->totalBytes;
      LOG_INF("SCT", "Suspended build: %u pages persisted", builtPageCount_);
    } else if (partial_ && !Storage.exists(filePath.c_str())) {
      // The swap removes the old partial before its rename, so a failed rename loses it too.
      partial_ = false;
      partialPageCount_ = 0;
    }
  }

  if (build_->parser) build_->parser->abortParse();
  if (build_->cssParser) build_->cssParser->releasePools();
  if (!committed && file) {
    // Explicit close() required before remove (member variable, O_RDWR handle).
    file.close();
    Storage.remove(binTmpPath().c_str());
  }
  if (!build_->reusedHtml && Storage.exists(build_->tmpHtmlPath.c_str())) {
    Storage.remove(build_->tmpHtmlPath.c_str());
  }
  build_.reset();
  buildComplete_ = false;
  pageCount = partial_ ? partialPageCount_ : 0;
  builtPageCount_ = 0;
  return pageCount > 0;
}

void Section::abandonBuild() {
  if (!build_) return;
  if (build_->parser) build_->parser->abortParse();
  if (build_->cssParser) build_->cssParser->releasePools();
  if (file) {
    // Explicit close() required before remove (member variable, O_RDWR handle).
    file.close();
    Storage.remove(binTmpPath().c_str());
  }
  // A parse error would recur against the same HTML, so drop any partial too -- resuming
  // from it would just re-enter the failing build every open.
  if (Storage.exists(filePath.c_str())) {
    Storage.remove(filePath.c_str());
  }
  if (!build_->reusedHtml && Storage.exists(build_->tmpHtmlPath.c_str())) {
    Storage.remove(build_->tmpHtmlPath.c_str());
  }
  build_.reset();
  buildComplete_ = false;
  partial_ = false;
  partialPageCount_ = 0;
  pageCount = 0;
  builtPageCount_ = 0;
}

std::unique_ptr<Page> Section::loadPageDuringBuild(const int page) {
  if (!build_ || page < 0 || page >= static_cast<int>(build_->lut.size()) || !file) {
    return nullptr;
  }
  const uint32_t pos = build_->lut[page].fileOffset;
  if (pos == 0) {
    return nullptr;
  }
  // The .bin is open O_RDWR for the build. Read the already-written page, then restore
  // the write cursor so the next onPageComplete keeps appending where it left off.
  const uint32_t writePos = file.position();
  const uint32_t fileSize = static_cast<uint32_t>(file.size());
  file.seek(pos);
  auto p = Page::deserialize(file);
  file.seek(writePos);
  if (p) {
    p->visibleTextOffset = build_->lut[page].visibleTextOffset;
  }
  // A page read back out of the tmp .bin should never come up empty: the offset comes from the
  // build's own LUT and those bytes were written earlier in this same build. Empty means either
  // the handle cannot read (it must be opened O_RDWR) or the file is damaged, and the reader
  // would otherwise just draw a blank page with no clue why.
  if (!p || p->elements.empty()) {
    LOG_ERR("SCT", "Build-time page read empty: page %d at %u (file %u bytes)", page, pos, fileSize);
  }
  return p;
}

// Read a page from the committed file at filePath (finalized section or partial from a
// previous session). Uses a local handle so it is safe while a build holds the member
// `file` open on the tmp .bin.
// Open the committed section file for one of the read-only probes below.
//
// A missing file is the NORMAL case for these, not an error: the chapter may never have been
// built, or its build may still be running with nothing committed yet. SDCardManager's
// openFileForRead prints unconditionally on failure (raw Serial, so it is not even filtered by
// the log level), which turned every such probe into console noise. Check first and stay quiet,
// exactly as loadSectionFile() already does for the same reason.
bool Section::openCommittedFile(HalFile& f) const {
  if (!Storage.exists(filePath.c_str())) return false;
  return Storage.openFileForRead("SCT", filePath, f);
}

std::unique_ptr<Page> Section::loadPageAt(const int page) const {
  HalFile f;
  if (!openCommittedFile(f)) {
    return nullptr;
  }

  // Bound by the committed file's own page count, not the caller's: during a build the reader's
  // pageCount runs ahead of a partial on disk, and an index past the LUT reads a garbage position.
  f.seek(HEADER_SIZE - sizeof(uint32_t) * 5 - sizeof(uint16_t));
  uint16_t filePageCount;
  serialization::readPod(f, filePageCount);
  if (page < 0 || page >= filePageCount) {
    return nullptr;
  }
  uint32_t lutOffset;
  serialization::readPod(f, lutOffset);
  // A truncated or damaged file can point anywhere: keep both reads inside the file.
  const size_t fileSize = f.size();
  const size_t lutEntry = static_cast<size_t>(lutOffset) + sizeof(uint32_t) * page;
  if (lutOffset < HEADER_SIZE || lutEntry + sizeof(uint32_t) > fileSize || !f.seek(lutEntry)) {
    LOG_ERR("SCT", "Page %d: LUT entry outside section file", page);
    return nullptr;
  }
  uint32_t pagePos;
  serialization::readPod(f, pagePos);
  if (pagePos < HEADER_SIZE || pagePos >= fileSize) {
    LOG_ERR("SCT", "Page %d: page offset outside section file", page);
    return nullptr;
  }

  // Read this page's visible-codepoint start offset from the visible-offset LUT (last header slot)
  // in the same open handle, so the reader can persist progress without reopening the section file
  // on every page turn (see Page::visibleTextOffset). A malformed/old file leaves it at 0.
  f.seek(HEADER_SIZE - sizeof(uint32_t));
  uint32_t visibleLutOffset;
  serialization::readPod(f, visibleLutOffset);
  uint32_t visibleTextOffset = 0;
  const uint32_t visibleEntry = visibleLutOffset + sizeof(uint32_t) * page;
  if (visibleLutOffset >= HEADER_SIZE && visibleEntry + sizeof(uint32_t) <= fileSize) {
    f.seek(visibleEntry);
    serialization::readPod(f, visibleTextOffset);
  }

  if (!f.seek(pagePos)) {
    return nullptr;
  }
  auto p = Page::deserialize(f);
  if (p) {
    p->visibleTextOffset = visibleTextOffset;
  }
  return p;
  // No f.close() needed -- DESTRUCTOR_CLOSES_FILE=1 handles it at scope exit
}

std::unique_ptr<Page> Section::loadPage(const int page) {
  if (page < 0) {
    return nullptr;
  }
  if (build_ && page < static_cast<int>(build_->lut.size())) {
    return loadPageDuringBuild(page);
  }
  // Not (yet) in the active build: serve from the file on disk -- a finalized section,
  // or a partial from a previous session whose pages the rebuild hasn't reached again.
  const int onDisk = partial_ ? partialPageCount_ : (build_ ? 0 : pageCount);
  if (page >= onDisk) {
    return nullptr;
  }
  return loadPageAt(page);
}

std::string Section::getTextFromSectionFile() {
  std::string fullText;
  auto p = loadPage(currentPage);
  if (p) {
    for (const auto& el : p->elements) {
      if (el->getTag() == TAG_PageLine) {
        const auto& line = static_cast<const PageLine&>(*el);
        if (line.getBlock()) {
          const auto& block = *line.getBlock();
          for (uint16_t i = 0; i < block.wordCount(); i++) {
            if (!fullText.empty()) fullText += " ";
            fullText += block.wordText(i);
          }
        }
      }
    }
  }
  return fullText;
}

std::optional<uint16_t> Section::getCachedPageCount() const {
  HalFile f;
  if (!openCommittedFile(f)) {
    return std::nullopt;
  }

  const uint32_t fileSize = f.size();
  if (fileSize < HEADER_SIZE) {
    return std::nullopt;
  }

  // Only a finalized section's count is the chapter total; a partial's count is just the
  // suspended build's watermark, which would skew progress mapping. Callers fall back to
  // their own estimates.
  uint8_t version;
  serialization::readPod(f, version);
  if (version != SECTION_FILE_VERSION) {
    return std::nullopt;
  }

  f.seek(HEADER_SIZE - sizeof(uint32_t) * 5 - sizeof(uint16_t));
  uint16_t count;
  serialization::readPod(f, count);
  return count;
}

std::optional<uint16_t> Section::getPageForAnchor(const std::string& anchor) const {
  HalFile f;
  if (!openCommittedFile(f)) {
    return std::nullopt;
  }

  const uint32_t fileSize = f.size();
  f.seek(HEADER_SIZE - sizeof(uint32_t) * 4);
  uint32_t anchorMapOffset;
  serialization::readPod(f, anchorMapOffset);
  if (anchorMapOffset == 0 || anchorMapOffset >= fileSize) {
    return std::nullopt;
  }

  f.seek(anchorMapOffset);
  uint16_t count;
  serialization::readPod(f, count);
  for (uint16_t i = 0; i < count; i++) {
    std::string key;
    uint16_t page;
    serialization::readString(f, key);
    serialization::readPod(f, page);
    if (key == anchor) {
      return page;
    }
  }

  return std::nullopt;
}

std::optional<uint16_t> Section::getPageForParagraphIndex(const uint16_t pIndex) const {
  HalFile f;
  if (!openCommittedFile(f)) {
    return std::nullopt;
  }

  const uint32_t fileSize = f.size();
  f.seek(HEADER_SIZE - sizeof(uint32_t) * 3);
  uint32_t paragraphLutOffset;
  serialization::readPod(f, paragraphLutOffset);
  if (paragraphLutOffset == 0 || paragraphLutOffset >= fileSize) {
    return std::nullopt;
  }

  f.seek(paragraphLutOffset);
  uint16_t count;
  serialization::readPod(f, count);
  if (count == 0) {
    return std::nullopt;
  }

  const uint32_t lutEnd = paragraphLutOffset + sizeof(uint16_t) + count * sizeof(uint16_t);
  if (lutEnd > fileSize) {
    return std::nullopt;
  }

  uint16_t resultPage = count - 1;
  for (uint16_t i = 0; i < count; i++) {
    uint16_t pagePIdx;
    serialization::readPod(f, pagePIdx);
    if (pagePIdx >= pIndex) {
      resultPage = i;
      break;
    }
  }

  return resultPage;
}

std::optional<uint16_t> Section::getParagraphIndexForPage(const uint16_t page) const {
  HalFile f;
  if (!openCommittedFile(f)) {
    return std::nullopt;
  }

  const uint32_t fileSize = f.size();
  f.seek(HEADER_SIZE - sizeof(uint32_t) * 3);
  uint32_t paragraphLutOffset;
  serialization::readPod(f, paragraphLutOffset);
  if (paragraphLutOffset == 0 || paragraphLutOffset >= fileSize) {
    return std::nullopt;
  }

  f.seek(paragraphLutOffset);
  uint16_t count;
  serialization::readPod(f, count);
  if (count == 0 || page >= count) {
    return std::nullopt;
  }

  const uint32_t entryEnd = paragraphLutOffset + sizeof(uint16_t) + (page + 1) * sizeof(uint16_t);
  if (entryEnd > fileSize) {
    return std::nullopt;
  }

  f.seek(paragraphLutOffset + sizeof(uint16_t) + page * sizeof(uint16_t));
  uint16_t pIdx;
  serialization::readPod(f, pIdx);
  return pIdx;
}

std::optional<uint16_t> Section::getPageForListItemIndex(const uint16_t liIndex) const {
  HalFile f;
  if (!openCommittedFile(f)) {
    return std::nullopt;
  }

  const uint32_t fileSize = f.size();
  f.seek(HEADER_SIZE - sizeof(uint32_t) * 2);
  uint32_t liLutOffset;
  serialization::readPod(f, liLutOffset);
  if (liLutOffset == 0 || liLutOffset >= fileSize) {
    return std::nullopt;
  }

  // The li LUT shares count with the paragraph LUT; read count from paragraphLutOffset
  f.seek(HEADER_SIZE - sizeof(uint32_t) * 3);
  uint32_t paragraphLutOffset;
  serialization::readPod(f, paragraphLutOffset);
  if (paragraphLutOffset == 0 || paragraphLutOffset >= fileSize) {
    return std::nullopt;
  }

  f.seek(paragraphLutOffset);
  uint16_t count;
  serialization::readPod(f, count);
  if (count == 0) {
    return std::nullopt;
  }

  const uint32_t lutEnd = liLutOffset + count * sizeof(uint16_t);
  if (lutEnd > fileSize) {
    return std::nullopt;
  }

  f.seek(liLutOffset);
  uint16_t resultPage = count - 1;
  for (uint16_t i = 0; i < count; i++) {
    uint16_t pageLiIdx;
    serialization::readPod(f, pageLiIdx);
    if (pageLiIdx >= liIndex) {
      resultPage = i;
      break;
    }
  }

  return resultPage;
}

bool Section::loadSectionFootnotes(std::vector<std::pair<uint16_t, FootnoteEntry>>& out) {
  out.clear();
  HalFile f;
  if (!openCommittedFile(f)) return false;
  const size_t fileSize = f.size();
  if (fileSize < sizeof(uint32_t)) return false;
  f.seek(fileSize - sizeof(uint32_t));
  uint32_t tableOffset = 0;
  serialization::readPod(f, tableOffset);
  if (tableOffset == 0 || tableOffset >= fileSize - sizeof(uint32_t)) return false;
  f.seek(tableOffset);
  uint16_t count = 0;
  serialization::readPod(f, count);
  constexpr uint16_t MAX_ENTRIES = 128;  // mirrors the parser-side cap
  if (count > MAX_ENTRIES) return false;
  out.reserve(count);
  for (uint16_t i = 0; i < count; i++) {
    uint16_t pageIdx = 0;
    FootnoteEntry fn;
    serialization::readPod(f, pageIdx);
    if (f.read(reinterpret_cast<uint8_t*>(fn.number), sizeof(fn.number)) != sizeof(fn.number) ||
        !readFootnoteHref(f, fn.href)) {
      out.clear();
      return false;
    }
    fn.number[sizeof(fn.number) - 1] = '\0';
    out.push_back({pageIdx, std::move(fn)});
  }
  return true;
}

std::optional<uint32_t> Section::getVisibleTextOffsetForPage(const uint16_t page) const {
  if (build_ && page < build_->lut.size()) {
    return build_->lut[page].visibleTextOffset;
  }

  HalFile f;
  if (!openCommittedFile(f) || f.size() < HEADER_SIZE) {
    return std::nullopt;
  }

  uint8_t version;
  serialization::readPod(f, version);
  if (version != SECTION_FILE_VERSION && version != SECTION_FILE_PARTIAL_VERSION) {
    return std::nullopt;
  }

  f.seek(HEADER_SIZE - sizeof(uint32_t) * 5 - sizeof(uint16_t));
  uint16_t count;
  serialization::readPod(f, count);
  if (page >= count) {
    return std::nullopt;
  }

  f.seek(HEADER_SIZE - sizeof(uint32_t));
  uint32_t visibleLutOffset;
  serialization::readPod(f, visibleLutOffset);
  const uint32_t entryOffset = visibleLutOffset + static_cast<uint32_t>(page) * sizeof(uint32_t);
  if (visibleLutOffset < HEADER_SIZE || entryOffset + sizeof(uint32_t) > f.size()) {
    return std::nullopt;
  }

  f.seek(entryOffset);
  uint32_t result;
  serialization::readPod(f, result);
  return result;
}

std::optional<uint16_t> Section::getPageForVisibleTextOffset(const uint32_t offset,
                                                             const bool preferFirstAtOffset) const {
  const auto findInEntries = [offset, preferFirstAtOffset](const auto& entries) -> std::optional<uint16_t> {
    if (entries.empty()) return std::nullopt;
    uint16_t result = 0;
    for (size_t i = 0; i < entries.size(); i++) {
      const uint32_t pageStart = entries[i].visibleTextOffset;
      if (preferFirstAtOffset && pageStart == offset) {
        return static_cast<uint16_t>(i);
      }
      if (pageStart > offset) break;
      result = static_cast<uint16_t>(i);
    }
    return result;
  };

  if (build_ && !build_->lut.empty()) {
    // Resolve within the active build's known range. Later offsets may still be
    // covered by an on-disk partial that the resumed build has not reached yet.
    if (offset <= build_->lut.back().visibleTextOffset) {
      return findInEntries(build_->lut);
    }
  }

  HalFile f;
  if (!openCommittedFile(f) || f.size() < HEADER_SIZE) {
    return std::nullopt;
  }

  uint8_t version;
  serialization::readPod(f, version);
  if (version != SECTION_FILE_VERSION && version != SECTION_FILE_PARTIAL_VERSION) {
    return std::nullopt;
  }
  const bool partial = version == SECTION_FILE_PARTIAL_VERSION;

  f.seek(HEADER_SIZE - sizeof(uint32_t) * 5 - sizeof(uint16_t));
  uint16_t count;
  serialization::readPod(f, count);
  if (count == 0) {
    return std::nullopt;
  }

  f.seek(HEADER_SIZE - sizeof(uint32_t));
  uint32_t visibleLutOffset;
  serialization::readPod(f, visibleLutOffset);
  if (visibleLutOffset < HEADER_SIZE || visibleLutOffset + static_cast<uint32_t>(count) * sizeof(uint32_t) > f.size()) {
    return std::nullopt;
  }

  if (!f.seek(visibleLutOffset)) {
    LOG_ERR("SCT", "Failed to seek visible-text LUT");
    return std::nullopt;
  }
  uint16_t result = 0;
  uint32_t lastPageStart = 0;
  constexpr uint32_t BATCH_PAGE_COUNT = 32;
  uint32_t starts[BATCH_PAGE_COUNT];  // 128-byte stack buffer; offsets stay in file order for ties.
  for (uint32_t base = 0; base < count; base += BATCH_PAGE_COUNT) {
    const uint32_t batch = std::min<uint32_t>(BATCH_PAGE_COUNT, count - base);
    const size_t bytes = batch * sizeof(uint32_t);
    if (f.read(starts, bytes) != static_cast<int>(bytes)) {
      LOG_ERR("SCT", "Failed to read visible-text LUT batch");
      return std::nullopt;
    }
    for (uint32_t i = 0; i < batch; ++i) {
      lastPageStart = starts[i];
      if (lastPageStart > offset) return result;
      result = static_cast<uint16_t>(base + i);
      if (preferFirstAtOffset && lastPageStart == offset) return result;
    }
  }
  if (partial && offset > lastPageStart) {
    return std::nullopt;
  }
  return result;
}
