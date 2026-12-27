#include "InkFont.h"

#include <FlashBlobCache.h>
#include <Fnv1a.h>
#include <HalMemory.h>
#include <HalStorage.h>
#include <Logging.h>
#include <Utf8.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <new>
#include <utility>

#include "BuiltinFonts.h"
#include "DrawnLetters.h"
#include "FontScratch.h"
#include "FreeInkNoto.h"

namespace inktype = freeink::inktype;

namespace {
constexpr char MAGIC[8] = {'I', 'N', 'K', 'F', 'O', 'N', 'T', INKFONT_VERSION};
struct Entry {
  uint32_t offset, length, key;  // length 0: not there
};
struct Header {
  char magic[8];
  Entry index;                    // The CardFace of each style, one after the other
  Entry tables[InkFont::STYLES];  // Layout tables for ComplexShaper
  struct {
    uint32_t offset, length;  // In the index. length 0: no such style
  } faces[InkFont::STYLES];
  uint32_t glyphs[InkFont::STYLES];  // Where the outlines of each style start
};
static_assert(sizeof(Header) == 116, "scripts/inkfont.py writes this layout");

struct Source {
  HalFile* file;
  uint32_t offset;
};
bool read(void* context, const uint32_t offset, uint8_t* out, const uint32_t length) {
  auto& source = *static_cast<Source*>(context);
  return source.file->seek(source.offset + offset) && source.file->read(out, length) == static_cast<int>(length);
}

// Recent results, so that common pairs are not looked up in flash again. A key never repeats between
// loaded fonts, and 0 is not a key.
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

}  // namespace

struct InkFont::File {
  std::string path;
  uint32_t key = 0, length = 0;
  const uint8_t* mapped = nullptr;
  HalMemory::PsramBuffer memory;
  inktype::CardFace faces[STYLES];
  uint32_t glyphs[STYLES] = {};
  bool damageReported = false;
  ~File() {
    if (mapped) FlashBlobCache::release(const_cast<uint8_t*>(mapped));
  }
};

namespace {
// Files in use. Sizes of one font share them, because a mapped slot cannot be mapped twice.
std::weak_ptr<InkFont::File> open_[8];

std::shared_ptr<InkFont::File> openFile(HalFile& file, const char* path, const Header& header) {
  std::weak_ptr<InkFont::File>* place = nullptr;
  for (auto& known : open_) {
    auto f = known.lock();
    if (f && f->key == header.index.key && f->length == header.index.length && f->path == path) return f;
    if (!f) place = &known;
  }
  if (!place) return nullptr;
  auto f = std::make_shared<InkFont::File>();
  f->path = path;
  f->key = header.index.key;
  f->length = header.index.length;
  Source source{&file, header.index.offset};
  const uint8_t* data = f->mapped = FlashBlobCache::acquire(f->key, f->length, read, &source);
  if (!data) {
    f->memory = HalMemory::allocatePsram(f->length);
    if (!f->memory || !read(&source, 0, f->memory.get(), f->length)) return nullptr;
    data = f->memory.get();
  }
  for (unsigned i = 0; i < InkFont::STYLES; ++i) {
    const auto& face = header.faces[i];
    if (!face.length) continue;
    if (face.offset > f->length || face.length > f->length - face.offset ||
        !f->faces[i].open(data + face.offset, face.length)) {
      return nullptr;
    }
    f->glyphs[i] = header.glyphs[i];
  }
  *place = f;
  return f;
}
}  // namespace

const inktype::CardFace& InkFont::Style::card() const { return file->faces[number]; }

InkFont::~InkFont() = default;

bool InkFont::isInkFont(const uint8_t* header, const size_t length) {
  return length >= sizeof(MAGIC) && !memcmp(header, MAGIC, sizeof(MAGIC));
}

void InkFont::releaseCaches() {
  drawnLetters.clear();
  outline.data.reset();
  outline.key = 0;
  outline.span = 0;
}

bool InkFont::load(const char* path, const uint8_t pointSize) {
  HalFile file;
  Header header;
  if (!Storage.openFileForRead("INK", path, file) || file.read(&header, sizeof(header)) != sizeof(header) ||
      !isInkFont(reinterpret_cast<const uint8_t*>(&header), sizeof(header))) {
    LOG_ERR("INK", "Not an outline font: %s", path);
    return false;
  }
  hash_ = fnv1a::hash(reinterpret_cast<const uint8_t*>(&header), sizeof(header));
  const auto opened = openFile(file, path, header);
  if (!opened || !opened->faces[0].glyphs) {
    LOG_ERR("INK", "Damaged font, or no memory for its %u byte index: %s", static_cast<unsigned>(header.index.length),
            path);
    return false;
  }
  static uint16_t loaded = 0;
  for (unsigned i = 0; i < STYLES; ++i) {
    if (!opened->faces[i].glyphs) continue;
    auto& style = styles_[i];
    style.file = opened;
    style.number = static_cast<uint8_t>(i);
    const auto& face = style.card().face;
    const int px = (pointSize * 150 + 36) / 72;
    style.pixels = static_cast<uint8_t>(px);
    style.cacheKey = 0x80000000u | static_cast<uint32_t>(++loaded & 0x7FFF) << 16;
    findLigatures(style);
    auto& data = style.data;
    static_assert(sizeof(inktype::Range) == sizeof(EpdUnicodeInterval));
    data.intervals = reinterpret_cast<const EpdUnicodeInterval*>(face.ranges);
    data.intervalCount = face.rangeCount;
    data.advanceY =
        static_cast<uint8_t>(std::min(255, ((face.ascent - face.descent + face.lineGap) * px + 500) / 1000));
    data.ascender = (face.ascent * px + 999) / 1000;
    data.descender = -((-face.descent * px + 999) / 1000);
    data.is2Bit = true;
    data.ligaturePairs = style.ligatures.data();
    data.ligaturePairCount = style.ligatures.size();
    data.glyphMissCtx = &style;
    data.vectorBitmapHandler = bitmap;
    data.kernHandler = style.card().hasKerning() ? kerning : nullptr;
    data.metricsHandler = metrics;
    data.advanceHandler = advance;
    data.prewarmHandler = prewarm;
    if (const auto& tables = header.tables[i]; tables.length) {
      style.shaper.reset(new (std::nothrow) ComplexShaper());
      if (!style.shaper) return false;
      style.tablesOffset = tables.offset;
      style.tablesLength = tables.length;
      style.tablesKey = tables.key;
      style.shaper->setBlobSource(loadTables, &style, tables.key);
      style.shaper->setScale(px * 64);
      data.shapeHandler = shape;
    }
  }
  return true;
}

uint16_t InkFont::advance(void* context, const unsigned index) {
  const auto& style = *static_cast<const Style*>(context);
  return static_cast<uint16_t>(style.card().advance16(index, style.pixels));
}

// Reads the outline of a glyph into `outline`. `file` is opened if it is not yet.
bool InkFont::Style::readOutline(HalFile& file_, bool& open, const unsigned index, const unsigned ahead) const {
  const uint32_t key = cacheKey | index;
  if (outline.key == key) return true;
  uint32_t at;
  unsigned length;
  if (!card().place(static_cast<int>(index), at, length)) return false;
  if (!outline.data) outline.data.reset(new (std::nothrow) uint32_t[outline.CAPACITY / 4]);
  if (!outline.data) return false;
  outline.key = 0;
  const uint32_t place = file->glyphs[number] + at;
  if (place % 4) return false;
  if (!outline.span || outline.font != cacheKey || place < outline.from ||
      place + length > outline.from + outline.span) {
    outline.span = 0;
    if (!open && !Storage.openFileForRead("INK", file->path.c_str(), file_)) return false;
    open = true;
    const unsigned before = place % outline.SECTOR;
    const unsigned wanted = std::max(ahead, length);
    const unsigned bytes =
        std::min((before + wanted + outline.SECTOR - 1) / outline.SECTOR * outline.SECTOR, outline.CAPACITY);
    if (!file_.seek(place - before)) return false;
    const int got = file_.read(outline.data.get(), bytes);  // Less at the end of the file
    if (got < static_cast<int>(before + length)) return false;
    outline.font = cacheKey;
    outline.from = place - before;
    outline.span = got;
  }
  outline.at = place - outline.from;
  outline.key = key;
  outline.length = length;
  return true;
}

// Measures the glyph in `outline`, and draws it if there is room to keep it.
InkFont::Style::Result InkFont::Style::keep(const unsigned index, inktype::Metrics& box) const {
  inktype::CardGlyph drawing;
  if (!drawing.open(card(), outline.bytes(), outline.length) ||
      inktype::measureGlyph(drawing.face, 0, pixels, box) != 0) {
    return Result::Damaged;
  }
  auto* const bands = builtinFonts::raster();
  if (!bands || box.width > 255 || box.height > 255) return Result::NoRoom;
  const unsigned bytes = (box.width * box.height + 3) / 4;
  auto* const canvas = builtinFonts::canvas();
  if (bytes > builtinFonts::CANVAS_BYTES / 2) return Result::NoRoom;
  if (bytes) {
    const bool once = large && !drawing.hinted() && box.width <= inktype::CONTOUR_WIDTH;
    const int drawn =
        once ? inktype::drawGlyph(*large, drawing.face, 0, pixels, box, canvas, bytes)
             : inktype::drawHinted(*bands, freeink::noto::hinted, drawing.face, 0, pixels, box, canvas, bytes);
    if (drawn != static_cast<int>(bytes)) return Result::Damaged;
  }
  auto* const small = canvas + builtinFonts::CANVAS_BYTES / 2;
  const unsigned packed = DrawnLetters::pack(canvas, bytes, small);
  if (!drawnLetters.add(cacheKey | index, box, packed ? small : canvas, packed ? packed : bytes, packed != 0)) {
    return Result::NoRoom;
  }
  return Result::Kept;
}

void InkFont::metrics(void* context, const unsigned index, EpdGlyph& out) {
  const auto& style = *static_cast<const Style*>(context);
  inktype::Metrics box{};
  uint32_t at;
  unsigned length;
  if (const auto* known = drawnLetters.find(style.cacheKey | index)) {
    box.width = known->width;
    box.height = known->height;
    box.left = known->left;
    box.top = known->top;
  } else if (style.card().place(static_cast<int>(index), at, length)) {
    HalFile file;
    bool open = false;
    if (!style.readOutline(file, open, index) || style.keep(index, box) == Style::Result::Damaged) {
      box = {};
      if (!style.file->damageReported) {
        style.file->damageReported = true;
        damageNotice_ = true;
        LOG_ERR("INK", "Cannot read glyph %u of %s", index, style.file->path.c_str());
      }
    }
  }
  const int width = std::min<int>(box.width, 255), height = std::min<int>(box.height, 255);
  out = {static_cast<uint8_t>(width),
         static_cast<uint8_t>(height),
         advance(context, index),
         static_cast<int16_t>(box.left),
         static_cast<int16_t>(box.top),
         static_cast<uint16_t>((width * height + 3) / 4),
         index};
}

const uint8_t* InkFont::bitmap(void* context, const EpdGlyph* glyph) {
  if (!glyph->width || !glyph->height) return nullptr;
  const auto& style = *static_cast<const Style*>(context);
  const uint32_t key = style.cacheKey | glyph->dataOffset;
  if (const auto* known = drawnLetters.find(key)) return drawnLetters.pixels(*known, builtinFonts::canvas());
  return builtinFonts::drawCached(
      key, *glyph, &style,
      [](const void* font, const EpdGlyph& g, inktype::Workspace& bands, uint8_t* out, const size_t capacity) {
        const auto& s = *static_cast<const Style*>(font);
        HalFile file;
        bool open = false;
        inktype::CardGlyph drawing;
        inktype::Metrics box;
        if (!s.readOutline(file, open, g.dataOffset) || !drawing.open(s.card(), outline.bytes(), outline.length)) {
          return -1;
        }
        return inktype::drawHinted(bands, freeink::noto::hinted, drawing.face, 0, s.pixels, box, out, capacity);
      });
}

namespace {
// Letters to draw once the page has been scanned, as style << 16 | glyph.
struct Pending {
  static constexpr unsigned STYLES = 16, LETTERS = 640;
  const void* styles[STYLES];
  std::unique_ptr<uint32_t[]> letters;
  unsigned styleCount = 0, count = 0;
} pending;
}  // namespace

// Notes the letters of a text, to read them in the order they have in the file and draw them.
void InkFont::prewarm(void* context, const char* text) {
  const auto& style = *static_cast<const Style*>(context);
  const auto& card = style.card();
  if (!pending.letters) pending.letters.reset(new (std::nothrow) uint32_t[pending.LETTERS]);
  if (!pending.letters || pending.styleCount == pending.STYLES) return;
  const uint32_t number = pending.styleCount++;
  pending.styles[number] = &style;
  const unsigned first = pending.count;
  const auto want = [&](const uint32_t codepoint) {
    const int glyph = inktype::lookup(card.face, codepoint);
    uint32_t at;
    unsigned length;
    if (glyph < 0 || pending.count == pending.LETTERS || !card.place(glyph, at, length)) return;
    const uint32_t letter = number << 16 | static_cast<uint32_t>(glyph);
    auto* const end = pending.letters.get() + pending.count;
    if (std::find(pending.letters.get() + first, end, letter) == end) pending.letters[pending.count++] = letter;
  };
  const auto* cursor = reinterpret_cast<const uint8_t*>(text);
  while (const uint32_t codepoint = utf8NextCodepoint(&cursor)) want(codepoint);
  // Ligatures of the letters in the text. A few may turn out not to be used.
  for (const auto& ligature : style.ligatures) {
    const auto has = [&](const uint32_t c) {
      char letter[5] = {};
      utf8AppendCodepoint(letter, c);
      return strstr(text, letter) != nullptr;
    };
    const uint32_t left = ligature.pair >> 16;
    const bool chained = std::any_of(style.ligatures.begin(), style.ligatures.end(),
                                     [&](const auto& l) { return l.ligatureCp == left; });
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
    if (!drawnLetters.find(style.cacheKey | (letters[i] & 0xFFFF))) bytes += style.pixels * style.pixels / 5;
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
  bool open = false;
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
    if (!style.card().place(letters[i] & 0xFFFF, from, span)) return 0u;
    constexpr unsigned GAP = 512;  // Reading this much more takes less time than finding the next letter
    for (unsigned j = i + 1; j < count && &styleOf(j) == &style; ++j) {
      if (!style.card().place(letters[j] & 0xFFFF, at, length)) continue;
      if (at < from + span || at - from - span > GAP || at + length - from > outline.CAPACITY - outline.SECTOR) break;
      span = at + length - from;
    }
    return span;
  };
  for (unsigned i = 0; i < count; ++i) {
    const auto& style = styleOf(i);
    const unsigned index = letters[i] & 0xFFFF;
    if (drawnLetters.find(style.cacheKey | index)) continue;
    if (stop_ && stop_->ask(stop_->context)) break;
    if (last && last->file != style.file) {
      file = HalFile();
      open = false;
    }
    last = &style;
    inktype::Metrics box;
    if (!style.readOutline(file, open, index, reach(i))) continue;
    const auto result = style.keep(index, box);
    if (result != Style::Result::NoRoom) continue;
    if (fresh) break;  // The rest is drawn when it is needed
    drawnLetters.clear();
    fresh = true;
    i = -1u;
  }
}

int8_t InkFont::kerning(void* context, const uint32_t left, const uint32_t right) {
  const auto& style = *static_cast<const Style*>(context);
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
  return static_cast<Style*>(context)->shaper->shape(text, *out);
}

bool InkFont::loadTables(void* context, ComplexShaper::Blob* out) {
  const auto& style = *static_cast<const Style*>(context);
  HalFile file;
  if (!Storage.openFileForRead("INK", style.file->path.c_str(), file)) {
    ComplexShaper::noteSourceUnavailable();
    return false;
  }
  Source source{&file, style.tablesOffset};
  if (const auto* mapped = FlashBlobCache::acquire(style.tablesKey, style.tablesLength, read, &source)) {
    *out = {mapped, style.tablesLength, &FlashBlobCache::release};
    return true;
  }
  if (style.tablesLength > ComplexShaper::memoryStats().maxHeapSource) {
    ComplexShaper::noteSourceUnavailable();
    return false;
  }
  auto* data = static_cast<uint8_t*>(ComplexShaper::allocate(style.tablesLength));
  if (!data) return false;
  if (!read(&source, 0, data, style.tablesLength)) {
    ComplexShaper::deallocate(data);
    ComplexShaper::noteSourceUnavailable();
    return false;
  }
  *out = {data, style.tablesLength, nullptr};
  return true;
}

// EpdFont joins two codepoints at a time, so a ligature of three letters needs that of the first two.
// Ligatures without a codepoint are left out.
void InkFont::findLigatures(Style& style) {
  const auto& face = style.card().face;
  if (!face.ligatures) return;
  const auto codepoint = [&](const unsigned glyph) -> uint32_t {
    for (unsigned i = 0; i < face.rangeCount; ++i) {
      const auto& r = face.ranges[i];
      if (glyph >= r.index && glyph - r.index <= r.last - r.first) return r.first + glyph - r.index;
    }
    return 0;
  };
  const uint16_t* const words = face.ligatures->words;
  const uint16_t* const end = words + face.ligatures->length;
  auto& out = style.ligatures;
  for (unsigned length = 2; length <= 3; ++length) {
    for (const auto* w = words; w < end; w += w[1] + 2) {
      if (w[1] != length) continue;
      uint32_t left = codepoint(w[0]);
      const uint32_t right = codepoint(w[length]), made = codepoint(w[length + 1]);
      if (length == 3) {
        const uint32_t pair = left << 16 | codepoint(w[2]);
        const auto it = std::find_if(out.begin(), out.end(), [&](const auto& l) { return l.pair == pair; });
        left = it == out.end() ? 0 : it->ligatureCp;
      }
      if (left && right && made && left <= 0xFFFF && right <= 0xFFFF) out.push_back({left << 16 | right, made});
    }
  }
  std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.pair < b.pair; });
  out.shrink_to_fit();
}
