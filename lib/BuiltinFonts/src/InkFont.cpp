#include "InkFont.h"

#include <HalMemory.h>
#include <HalStorage.h>
#include <Logging.h>
#include <Utf8.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <new>
#include <span>
#include <utility>

#include "BuiltinFonts.h"
#include "DrawnLetters.h"
#include "FontScratch.h"
#include "FreeInkNoto.h"
#include "InkFontFile.h"

namespace inktype = freeink::inktype;
namespace cardFile = freeink::noto::card;

namespace {
bool fullWidthQuote(const uint32_t cp) { return cp - 0x201Cu < 2 && builtinFonts::usesChinesePunctuation(); }

// Only SD glyphs need their measured bounds in the cache. A set flag means
// that a mask precedes each group of eight bytes, omitting transparent bytes.
struct SavedGlyph {
  int16_t left, top;
  uint8_t width, height, flags;

  static unsigned pack(const uint8_t* in, const unsigned size, uint8_t* out) {
    const unsigned limit = size - size / 8;
    unsigned used = 0;
    for (unsigned i = 0; i < size; i += 8) {
      if (used + 9 > limit) return 0;
      unsigned mask = 0;
      const unsigned at = used++;
      for (unsigned bit = 0; bit < 8 && i + bit < size; ++bit) {
        if (!in[i + bit]) continue;
        mask |= 1u << bit;
        out[used++] = in[i + bit];
      }
      out[at] = static_cast<uint8_t>(mask);
    }
    return used;
  }

  static const SavedGlyph* find(const uint32_t key) {
    return reinterpret_cast<const SavedGlyph*>(drawnLetters.find(key));
  }

  const uint8_t* pixels() const {
    const auto* in = reinterpret_cast<const uint8_t*>(this + 1);
    if (!flags) return in;
    auto* out = builtinFonts::canvas();
    const unsigned size = (width * height + 3) / 4;
    for (unsigned i = 0; i < size; i += 8) {
      const unsigned mask = *in++;
      for (unsigned bit = 0; bit < 8 && i + bit < size; ++bit) out[i + bit] = mask >> bit & 1 ? *in++ : 0;
    }
    return out;
  }
};

// Recent kerning values. The high bit distinguishes card fonts from empty entries.
struct Pair {
  uint32_t letters;
  uint16_t font;
  int8_t value;
} pairs[256];

// The outline that was read last. Neighbours in the file are read with it if they are needed next.
struct OutlineBuffer {
  std::unique_ptr<uint32_t[]> data;
  uint32_t key = 0;
  unsigned length = 0, at = 0;
  // What data holds: whole sectors, because the card reads those in one go.
  static constexpr unsigned SECTOR = 512, CAPACITY = 5 * SECTOR;
  static_assert(SECTOR + inktype::CardFace::MAX_RECORD <= CAPACITY);
  uint32_t font = 0, from = 0;
  unsigned span = 0;
  const uint8_t* bytes() const { return reinterpret_cast<const uint8_t*>(data.get()) + at; }
} outline;

// Draws complex letters in one pass. Only there while the letters of a page are drawn.
std::unique_ptr<inktype::LargeWorkspace> large;

// Letters to draw once the page has been scanned, as style << 16 | glyph.
struct Pending {
  static constexpr unsigned STYLES = 16, LETTERS = 640;
  const void* styles[STYLES];
  std::unique_ptr<uint32_t[]> letters;
  unsigned styleCount = 0, count = 0;
} pending;

}  // namespace

const inktype::CardFace& InkFont::Style::card() const { return file->faces[number]; }

InkFont::~InkFont() {
  for (unsigned i = 0; i < pending.styleCount; ++i) {
    for (const auto& style : styles_) {
      if (pending.styles[i] == &style) {
        pending = {};
        return;
      }
    }
  }
}

void InkFont::releaseCaches() {
  pending = {};
  std::fill(std::begin(pairs), std::end(pairs), Pair{});
  drawnLetters.clear();
  outline.data.reset();
  outline.key = 0;
  outline.span = 0;
}

bool InkFont::load(const char* path, const uint8_t pointSize) {
  if (!path || styles_[0].file || pointSize < INKFONT_MIN_POINT_SIZE || pointSize > INKFONT_MAX_POINT_SIZE)
    return false;
  const auto opened = File::open(path);
  if (!opened) {
    LOG_ERR("INK", "Invalid font or insufficient index memory: %s", path);
    return false;
  }
  hash_ = opened->hash;
  static_assert(INKFONT_MAX_POINT_SIZE - INKFONT_MIN_POINT_SIZE < 16 && STYLES <= 4);
  for (unsigned i = 0; i < STYLES; ++i) {
    if (i && !opened->faces[i].glyphs) continue;
    auto& style = styles_[i];
    style.file = opened;
    style.number = static_cast<uint8_t>(i);
    const auto& face = style.card().face;
    const int px = (pointSize * 150 + 36) / 72;
    style.pixels = static_cast<uint8_t>(px);
    // Card flag, file (7), size (4), style (2), region (2), glyph (16).
    style.cacheKey = DrawnLetters::CARD_KEY | (uint32_t(opened->cacheId) << 24) |
                     (unsigned(pointSize - INKFONT_MIN_POINT_SIZE) << 20) | (i << 18);
    auto& data = style.data;
    static_assert(sizeof(inktype::Range) == sizeof(EpdUnicodeInterval));
    if (opened->collection) {
      data.coverageHandler = contains;
      data.glyphMissHandler = glyph;
    } else {
      data.intervals = reinterpret_cast<const EpdUnicodeInterval*>(face.ranges);
      data.intervalCount = face.rangeCount;
    }
    // A standalone Han bank has no primary style with line metrics.
    const int ascent = face.rangeCount ? face.ascent : 940;
    const int descent = face.rangeCount ? -face.descent : 250;
    data.advanceY = static_cast<uint8_t>(std::clamp(((ascent + descent + face.lineGap) * px + 500) / 1000, 1, 255));
    data.ascender = (ascent * px + 999) / 1000;
    data.descender = -((descent * px + 999) / 1000);
    data.is2Bit = true;
    data.ligaturePairs = opened->ligatures[i].pairs.get();
    data.ligaturePairCount = opened->ligatures[i].count;
    data.glyphMissCtx = &style;
    data.vectorBitmapHandler = bitmap;
    data.kernHandler = style.card().hasKerning() ? kerning : nullptr;
    data.metricsHandler = metrics;
    data.advanceHandler = advance;
    data.prewarmHandler = prewarm;
    if (auto& layout = opened->layouts[i]; layout.tables.size) {
      style.shaper.reset(new (std::nothrow) ComplexShaper());
      if (!style.shaper) return false;
      layout.configure(*style.shaper, opened->path.c_str());
      style.shaper->setScale(px * 64);
    }
    if (style.shaper || opened->hasScripts()) data.shapeHandler = shape;
  }
  return true;
}

bool InkFont::contains(void* context, const uint32_t cp) {
  const auto& style = *static_cast<const Style*>(context);
  return style.file->lookup(style.number, cp) >= 0;
}

const EpdGlyph* InkFont::glyph(void* context, const uint32_t cp) {
  auto& style = *static_cast<Style*>(context);
  const int index = style.file->lookup(style.number, cp);
  if (index < 0) return nullptr;
  metrics(context, index, style.current);
  // Keep the space outside the quoted text. Cached outlines retain their original bearings.
  if (fullWidthQuote(cp)) {
    auto& quote = style.current;
    const int width = style.pixels * 16;
    if (cp == 0x201C) quote.left += std::max(0, (width - quote.advanceX + 8) / 16);
    quote.advanceX = width;
  }
  return &style.current;
}

uint32_t InkFont::Style::key(const unsigned index) const { return cacheKey | (file->region() << 16) | index; }

uint16_t InkFont::Style::width(unsigned index) const {
  if (file->regional(index)) return File::regionMetrics(index, pixels).advance16;
  uint32_t start;
  const auto& source = file->face(number, index, start);
  return static_cast<uint16_t>(source.advance16(index, pixels));
}

uint16_t InkFont::advance(void* context, const unsigned codepoint) {
  const auto& style = *static_cast<const Style*>(context);
  const int index = style.file->lookup(style.number, codepoint);
  if (index < 0) return 0xFFFF;
  if (fullWidthQuote(codepoint) && style.file->collection) return style.pixels * 16;
  return style.width(index);
}

// A component block need not be word aligned. Ordinary outlines always are.
bool InkFont::Style::readOutline(HalFile& file_, const unsigned index, const unsigned ahead) const {
  const auto currentKey = key(index);
  if (outline.key == currentKey) return true;
  uint32_t at;
  unsigned length;
  if (!file->place(number, index, at, length)) return false;
  if (!outline.data) outline.data.reset(new (std::nothrow) uint32_t[outline.CAPACITY / 4]);
  if (!outline.data) return false;
  outline.key = 0;
  const auto fetch = [&](const unsigned wanted) {
    const unsigned offset = at - outline.from;
    if (outline.font != cacheKey || offset > outline.span || length > outline.span - offset) {
      outline.span = 0;
      if (!file_.isOpen() && !Storage.openFileForRead("INK", file->path.c_str(), file_)) return false;
      const unsigned before = at % outline.SECTOR;
      const unsigned bytes =
          std::min((before + wanted + outline.SECTOR - 1) / outline.SECTOR * outline.SECTOR, outline.CAPACITY);
      if (!file_.seek(at - before)) return false;
      const int got = file_.read(outline.data.get(), bytes);
      if (got < static_cast<int>(before + length)) return false;
      outline.font = cacheKey;
      outline.from = at - before;
      outline.span = got;
    }
    outline.at = at - outline.from;
    return true;
  };
  if (!fetch(std::max(ahead, length))) return false;
  if (!file->regional(index) && length == 8) {
    if (!file->collection || !cardFile::resolveReference(outline.bytes(), at, length) || !fetch(length) ||
        cardFile::readU32(outline.bytes()) == cardFile::referenceTag)
      return false;
  }
  outline.key = currentKey;
  outline.length = length;
  return true;
}

int InkFont::Style::draw(HalFile& input, unsigned index, inktype::Metrics& box, inktype::Workspace* bands,
                         uint8_t* dest, const size_t capacity, const bool prewarm) const {
  if (file->regional(index))
    return file->drawRegion(input, index, outline.bytes(), outline.length, pixels, box, bands, dest, capacity);
  uint32_t start;
  inktype::CardGlyph drawing;
  if (!drawing.open(file->face(number, index, start), outline.bytes(), outline.length)) return -1;
  if (inktype::measureGlyph(drawing.face, 0, pixels, box) != 0 || box.width > 255 || box.height > 255) return -1;
  if (!bands || size_t((box.width * box.height + 3) / 4) > capacity) return 0;
  if (prewarm && large && !drawing.hinted() && box.width <= inktype::CONTOUR_WIDTH)
    return inktype::drawGlyph(*large, drawing.face, 0, pixels, box, dest, capacity);
  return inktype::drawHinted(*bands, freeink::noto::hinted, drawing.face, 0, pixels, box, dest, capacity);
}

InkFont::Style::Result InkFont::Style::keep(HalFile& input, const unsigned index, inktype::Metrics& box) const {
  auto* const canvas = builtinFonts::canvas();
  constexpr size_t limit = builtinFonts::CANVAS_BYTES / 2;
  const int drawn = draw(input, index, box, builtinFonts::raster(), canvas, limit, true);
  if (drawn < 0) return Result::Damaged;
  if (!drawn) return Result::NoRoom;
  const unsigned bytes = (box.width * box.height + 3) / 4;
  if (unsigned(drawn) != bytes || bytes > limit) return Result::Damaged;
  auto* const small = canvas + limit;
  const unsigned packed = SavedGlyph::pack(canvas, bytes, small);
  auto* slot = drawnLetters.reserveCard(key(index), sizeof(SavedGlyph) + (packed ? packed : bytes));
  if (!slot) return Result::NoRoom;
  new (slot) SavedGlyph{static_cast<int16_t>(box.left), static_cast<int16_t>(box.top), static_cast<uint8_t>(box.width),
                        static_cast<uint8_t>(box.height), uint8_t(packed != 0)};
  memcpy(slot + sizeof(SavedGlyph), packed ? small : canvas, packed ? packed : bytes);
  return Result::Kept;
}

void InkFont::Style::reportDamage(const unsigned index) const {
  if (file->damageReported) return;
  file->damageReported = true;
  damageNotice_ = true;
  LOG_ERR("INK", "Cannot read glyph %u of %s", index, file->path.c_str());
}

void InkFont::metrics(void* context, const unsigned index, EpdGlyph& out) {
  const auto& style = *static_cast<const Style*>(context);
  inktype::Metrics box{};
  uint32_t at;
  unsigned length;
  if (style.file->regional(index)) {
    // The fixed cell is known before reading the outline, even on a cache miss.
    box = File::regionMetrics(index, style.pixels);
  } else if (const auto* known = SavedGlyph::find(style.key(index))) {
    box.width = known->width;
    box.height = known->height;
    box.left = known->left;
    box.top = known->top;
  } else if (style.file->place(style.number, index, at, length)) {
    HalFile file;
    if (!style.readOutline(file, index) || style.keep(file, index, box) == Style::Result::Damaged) {
      box = {};
      style.reportDamage(index);
    }
  }
  const int width = std::min<int>(box.width, 255), height = std::min<int>(box.height, 255);
  out = {static_cast<uint8_t>(width),
         static_cast<uint8_t>(height),
         style.width(index),
         static_cast<int16_t>(box.left),
         static_cast<int16_t>(box.top),
         static_cast<uint16_t>((width * height + 3) / 4),
         index};
}

const uint8_t* InkFont::bitmap(void* context, const EpdGlyph* glyph) {
  if (!glyph->width || !glyph->height) return nullptr;
  const auto& style = *static_cast<const Style*>(context);
  const uint32_t key = style.key(glyph->dataOffset);
  if (const auto* known = SavedGlyph::find(key)) return known->pixels();
  return builtinFonts::drawCached(
      key, *glyph, &style,
      [](const void* font, const EpdGlyph& g, inktype::Workspace& bands, uint8_t* out, const size_t capacity) {
        const auto& s = *static_cast<const Style*>(font);
        HalFile file;
        inktype::Metrics box{};
        const int drawn =
            s.readOutline(file, g.dataOffset) ? s.draw(file, g.dataOffset, box, &bands, out, capacity, false) : -1;
        if (drawn < 0) s.reportDamage(g.dataOffset);
        return drawn;
      });
}

// Notes the letters of a text, to read them in the order they have in the file and draw them.
void InkFont::prewarm(void* context, const char* text) {
  const auto& style = *static_cast<const Style*>(context);
  if (!pending.letters) pending.letters.reset(new (std::nothrow) uint32_t[pending.LETTERS]);
  if (!pending.letters || pending.styleCount == pending.STYLES) return;
  const uint32_t number = pending.styleCount++;
  pending.styles[number] = &style;
  const unsigned first = pending.count;
  const auto want = [&](const uint32_t codepoint) {
    const int glyph = style.file->lookup(style.number, codepoint);
    uint32_t at;
    unsigned length;
    if (glyph < 0 || pending.count == pending.LETTERS || !style.file->place(style.number, glyph, at, length)) return;
    const uint32_t letter = number << 16 | static_cast<uint32_t>(glyph);
    auto* const end = pending.letters.get() + pending.count;
    if (std::find(pending.letters.get() + first, end, letter) == end) pending.letters[pending.count++] = letter;
  };
  const auto* cursor = reinterpret_cast<const uint8_t*>(text);
  while (const uint32_t codepoint = utf8NextCodepoint(&cursor)) want(codepoint);
  // Ligatures of the letters in the text. A few may turn out not to be used.
  const std::span ligatures(style.data.ligaturePairs, style.data.ligaturePairCount);
  for (const auto& ligature : ligatures) {
    const auto has = [&](const uint32_t c) {
      char letter[5] = {};
      utf8AppendCodepoint(letter, c);
      return strstr(text, letter) != nullptr;
    };
    const uint32_t left = ligature.pair >> 16;
    const bool chained =
        std::any_of(ligatures.begin(), ligatures.end(), [&](const auto& l) { return l.ligatureCp == left; });
    if ((chained || has(left)) && has(ligature.pair & 0xFFFF)) want(ligature.ligatureCp);
  }
  // Text outside a page is drawn at once, and may replace what was drawn before.
  if (builtinFonts::raster()) {
    drawnLetters.forgetPage();
    drawPending();
  }
}

void InkFont::drawPending() {
  const auto letters = std::move(pending.letters);
  const unsigned count = std::exchange(pending.count, 0);
  pending.styleCount = 0;
  if (!letters || !count) return;
  std::sort(letters.get(), letters.get() + count);
  const auto styleOf = [&](const unsigned i) -> const Style& {
    return *static_cast<const Style*>(pending.styles[letters[i] >> 16]);
  };
  unsigned bytes = 0;
  for (unsigned i = 0; i < count; ++i) {
    const auto& style = styleOf(i);
    if (!drawnLetters.find(style.key(letters[i] & 0xFFFF))) bytes += style.pixels * style.pixels / 5;
  }
  if (!bytes) return;
  // Letters of earlier pages stay while there is room.
  bool fresh = drawnLetters.addedOnThisPage();
  if (!fresh && !drawnLetters.hasRoom(bytes)) {
    drawnLetters.clear();
    fresh = true;
  }
  drawnLetters.addingNow();
  const Style* last = nullptr;
  HalFile file;
  constexpr size_t LARGE = sizeof(inktype::LargeWorkspace);
  const auto heap = HalMemory::getInternalHeap();
  if (heap.freeBytes >= LARGE + 32 * 1024 && heap.largestBlockBytes >= LARGE + 20 * 1024) {
    large.reset(new (std::nothrow) inktype::LargeWorkspace);
    DrawnLetters::borrowed = large ? LARGE : 0;
  }
  struct Return {
    ~Return() {
      large.reset();
      DrawnLetters::borrowed = 0;
    }
  } giveBack;
  // Bytes from one letter to the end of the last one that is close behind it in the file.
  const auto reach = [&](const unsigned i) {
    const auto& style = styleOf(i);
    uint32_t from, at;
    unsigned length, span;
    if (!style.file->place(style.number, letters[i] & 0xFFFF, from, span)) return 0u;
    constexpr unsigned GAP = 512;  // Reading this much more takes less time than finding the next letter
    for (unsigned j = i + 1; j < count && &styleOf(j) == &style; ++j) {
      if (!style.file->place(style.number, letters[j] & 0xFFFF, at, length)) continue;
      if (at < from + span || at - from - span > GAP || at + length - from > outline.CAPACITY - outline.SECTOR) break;
      span = at + length - from;
    }
    return span;
  };
  for (unsigned i = 0; i < count; ++i) {
    const auto& style = styleOf(i);
    const unsigned index = letters[i] & 0xFFFF;
    if (SavedGlyph::find(style.key(index))) continue;
    if (stop_ && stop_->ask(stop_->context)) break;
    if (last && last->file != style.file) {
      file = HalFile();
    }
    last = &style;
    inktype::Metrics box;
    if (!style.readOutline(file, index, reach(i))) continue;
    const auto result = style.keep(file, index, box);
    if (result != Style::Result::NoRoom) continue;
    if (fresh) break;  // The rest is drawn when it is needed
    drawnLetters.clear();
    fresh = true;
    i = -1u;
  }
}

std::optional<int8_t> InkFont::kerning(void* context, const uint32_t left, const uint32_t right) {
  const auto& style = *static_cast<const Style*>(context);
  if ((fullWidthQuote(left) || fullWidthQuote(right)) && style.file->collection) return 0;
  const auto compute = [&] {
    const auto& card = style.card();
    return static_cast<int8_t>(std::clamp(
        card.kerning(inktype::lookup(card.face, left), inktype::lookup(card.face, right), style.pixels), -128, 127));
  };
  if ((left | right) > 0xFFFF) return compute();
  const uint32_t letters = left << 16 | right;
  const auto font = static_cast<uint16_t>(style.cacheKey >> 16);
  auto& known = pairs[((letters + font) * 2654435761u) >> 24];
  if (known.letters != letters || known.font != font) known = {letters, font, compute()};
  return known.value;
}

bool InkFont::shape(void* context, const char* text, std::string* out) {
  const auto& style = *static_cast<const Style*>(context);
  return style.shaper ? style.shaper->shape(text, *out) : style.file->shape(style.pixels, text, *out);
}
