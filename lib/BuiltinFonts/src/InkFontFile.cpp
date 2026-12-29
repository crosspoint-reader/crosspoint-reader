#include "InkFontFile.h"

#include <FlashBlobCache.h>
#include <Fnv1a.h>
#include <Logging.h>
#include <Memory.h>
#include <ShapingTokens.h>
#include <noto/InkCompanions.h>

#include <algorithm>
#include <cstring>
#include <new>

#include "BuiltinFonts.h"

namespace card = freeink::noto::card;
namespace inktype = freeink::inktype;

namespace {
using Header = card::PrimaryDirectory;
static_assert(offsetof(Header, extension) == 116 && sizeof(Header) == card::headerBytes);

struct Source {
  HalFile* file;
  uint32_t offset;
};
bool read(void* context, const uint32_t offset, uint8_t* out, const uint32_t length) {
  auto& source = *static_cast<Source*>(context);
  return source.file->seek(source.offset + offset) && source.file->read(out, length) == static_cast<int>(length);
}

bool loadTables(void* context, ComplexShaper::Blob* out) {
  const auto& layout = *static_cast<const inkFile::Layout*>(context);
  const auto& entry = layout.tables;
  HalFile file;
  if (!Storage.openFileForRead("INK", layout.path, file)) {
    ComplexShaper::noteSourceUnavailable();
    return false;
  }
  Source source{&file, entry.offset};
  if (const auto* mapped = FlashBlobCache::acquire(entry.hash, entry.size, read, &source)) {
    *out = {mapped, entry.size, &FlashBlobCache::release};
    return true;
  }
  if (entry.size > ComplexShaper::memoryStats().maxHeapSource) {
    ComplexShaper::noteSourceUnavailable();
    return false;
  }
  auto* data = static_cast<uint8_t*>(ComplexShaper::allocate(entry.size));
  if (!data) return false;
  if (!read(&source, 0, data, entry.size) || card::check(data, entry.size) != entry.hash) {
    ComplexShaper::deallocate(data);
    ComplexShaper::noteSourceUnavailable();
    return false;
  }
  *out = {data, entry.size, nullptr};
  return true;
}
}  // namespace

namespace inkFile {
// Three-letter ligatures need the first pair. Skip glyphs without a codepoint.
bool Ligatures::open(const inktype::Face& face) {
  if (!face.ligatures) return true;
  const auto codepoint = [&](const unsigned glyph) -> uint32_t {
    for (unsigned i = 0; i < face.rangeCount; ++i) {
      const auto& r = face.ranges[i];
      if (glyph >= r.index && glyph - r.index <= r.last - r.first) return r.first + glyph - r.index;
    }
    return 0;
  };
  const uint16_t* const words = face.ligatures->words;
  const uint16_t* const end = words + face.ligatures->length;
  // SDK records are grouped by first glyph, longest first. A triple needs a pair
  // for its first two letters because the renderer combines two codepoints at a time.
  const auto collect = [&](EpdLigaturePair* out) {
    unsigned used = 0;
    const uint16_t* next;
    for (auto* first = words; first < end; first = next) {
      next = first + first[1] + 2;
      while (next < end && next[0] == first[0]) next += next[1] + 2;
      auto* pair = first;
      while (pair < next && pair[1] != 2) pair += pair[1] + 2;
      if (pair == next) continue;
      const uint32_t starter = codepoint(first[0]);
      if (!starter || starter > 0xFFFF) continue;
      for (auto* w = first; w < next; w += w[1] + 2) {
        const unsigned length = w[1];
        if (length != 2 && length != 3) continue;
        uint32_t left = starter;
        if (length == 3) {
          auto* prefix = pair;
          while (prefix < next && (prefix[1] != 2 || prefix[2] != w[2])) prefix += prefix[1] + 2;
          if (prefix == next) continue;
          const uint32_t second = codepoint(w[2]);
          if (!second || second > 0xFFFF) continue;
          left = codepoint(prefix[3]);
        }
        const uint32_t right = codepoint(w[length]), made = codepoint(w[length + 1]);
        if (!left || !right || !made || left > 0xFFFF || right > 0xFFFF) continue;
        if (out) out[used] = {left << 16 | right, made};
        ++used;
      }
    }
    return used;
  };
  const size_t capacity = collect(nullptr);
  if (!capacity) return true;
  const size_t bytes = capacity * sizeof(EpdLigaturePair);
  const auto heap = HalMemory::getInternalHeap();
  if (heap.freeBytes < bytes + builtinFonts::READER_RESERVE || heap.largestBlockBytes < bytes + 16 * 1024) return false;
  pairs.reset(new (std::nothrow) EpdLigaturePair[capacity]);
  if (!pairs) return false;
  auto* const out = pairs.get();
  count = collect(out);
  std::sort(out, out + count, [](const auto& a, const auto& b) { return a.pair < b.pair; });
  return true;
}

void Layout::configure(ComplexShaper& shaper, const char* name) {
  path = name;
  shaper.setBlobSource(loadTables, this, tables.hash);
}

Mapping::~Mapping() {
  if (data && !memory) FlashBlobCache::release(const_cast<uint8_t*>(data));
}

bool Mapping::open(HalFile& file, const card::Entry& entry) {
  Source source{&file, entry.offset};
  data = FlashBlobCache::acquire(entry.hash, entry.size, read, &source, FlashBlobCache::Kind::FontIndex);
  if (data) return true;
  memory = HalMemory::allocatePsram(entry.size);
  if (!memory || !read(&source, 0, memory.get(), entry.size)) return false;
  data = memory.get();
  return true;
}

using Bank = card::DisplayIndex;
using Drawing = card::DisplayOutline;

static std::unique_ptr<uint8_t[]> readDirectory(HalFile& file, const card::Header& h, unsigned bytes, unsigned& n) {
  unsigned at;
  if (!card::Companions::locate(h, bytes, at)) return {};
  n = std::min(card::Companions::maxDirectory, bytes - at);
  auto directory = makeUniqueNoThrow<uint8_t[]>(n);
  if (!directory) {
    LOG_ERR("INK", "OOM: %u-byte companion directory", n);
    return {};
  }
  if (!file.seek(at) || file.read(directory.get(), n) != int(n)) return {};
  return directory;
}

// One or two mappings for each regional bank, plus the ordinary companion indexes.
struct IndexLoader {
  HalFile& file;
  Mapping* next;
  size_t left;
  static const uint8_t* load(void* context, const card::Entry& entry) {
    auto& loader = *static_cast<IndexLoader*>(context);
    if (!loader.left) return nullptr;
    --loader.left;
    auto& mapping = *loader.next++;
    return mapping.open(loader.file, entry) ? mapping.data : nullptr;
  }
};

struct Extras {
  card::Companions parts;
  uint16_t base[card::Companions::limit];
  Layout layouts[indic::SCRIPT_COUNT];
  ComplexShaper shapers[indic::SCRIPT_COUNT];
  ComplexShaper::ScriptFace scripts[indic::SCRIPT_COUNT];
  bool hasScripts = false;

  bool open(IndexLoader& loader, const char* path, unsigned bytes, const card::Header& h, unsigned first) {
    unsigned n;
    auto directory = readDirectory(loader.file, h, bytes, n);
    if (!directory) return false;
    if (!parts.open(h, bytes, directory.get(), n, nullptr, IndexLoader::load, &loader)) return false;
    for (unsigned i = 0; i < parts.count; ++i) {
      const auto& f = parts.faces[i];
      if (f.card.glyphs > InkFont::File::REGIONAL - first) return false;
      base[i] = first;
      first += f.card.glyphs;
      if (!f.layout.size) continue;
      for (unsigned script = 0; script < indic::SCRIPT_COUNT; ++script) {
        if (inktype::lookup(f.card.face, indic::SCRIPTS[script].probe) < 0) continue;
        if (scripts[script].shaper || inktype::lookup(f.card.face, shaping::GLYPH_TOKEN_BASE) < 0) return false;
        layouts[script].tables = f.layout;
        layouts[script].configure(shapers[script], path);
        scripts[script] = {&shapers[script], {base[i]}};
        hasScripts = true;
      }
    }
    return true;
  }

  // Each source font numbers its own conjuncts from zero. Undo the per-face token offset.
  int lookup(const uint32_t cp) const {
    if (shaping::isGlyphToken(cp)) {
      const unsigned token = shaping::glyphTokenId(cp);
      for (unsigned i = 0; i < parts.count; ++i) {
        const auto& f = parts.faces[i];
        if (!f.layout.size || token - base[i] >= f.card.glyphs) continue;
        const int g = inktype::lookup(f.card.face, cp - base[i]);
        return g < 0 ? -1 : int(base[i]) + g;
      }
      return -1;
    }
    for (unsigned i = 0; i < parts.count; ++i) {
      const int g = inktype::lookup(parts.faces[i].card.face, cp);
      if (g >= 0) return base[i] + g;
    }
    return -1;
  }
};

struct Collection {
  Mapping mappings[5];
  Bank han;
  uint32_t payload = 0;
  unsigned defaultForm = 0;
  Drawing drawing;
#ifdef BOARD_HAS_PSRAM
  HalMemory::PsramBuffer storage;
#else
  std::unique_ptr<uint8_t[]> storage;
#endif
  Extras* extras = nullptr;
  ~Collection() {
    if (extras) extras->~Extras();
  }

  bool open(HalFile& file, const char* path, unsigned bytes, const card::Header& h, unsigned first) {
    if (first > InkFont::File::REGIONAL) return false;
    IndexLoader loader{file, mappings, std::size(mappings)};
    const uint8_t* root = IndexLoader::load(&loader, h.index);
    if (!han.open(root, h.index.size, h, nullptr, IndexLoader::load, &loader)) return false;
    payload = h.payload.offset;
    defaultForm = h.region;
    if (!h.companions) return true;
#ifdef BOARD_HAS_PSRAM
    storage = HalMemory::allocatePsram(sizeof(Extras));
#else
    constexpr size_t peak = sizeof(Extras) + card::Companions::maxDirectory + FlashBlobCache::COPY_BYTES;
    const auto heap = HalMemory::getInternalHeap();
    if (heap.freeBytes < peak + builtinFonts::READER_RESERVE || heap.largestBlockBytes < peak + 16 * 1024) {
      LOG_ERR("INK", "Not enough internal memory for %zu bytes of companion data and scratch", peak);
      return false;
    }
    storage = makeUniqueNoThrow<uint8_t[]>(sizeof(Extras));
#endif
    if (!storage) {
      LOG_ERR("INK", "OOM: %zu-byte companion data", sizeof(Extras));
      return false;
    }
    extras = new (storage.get()) Extras;
    return extras->open(loader, path, bytes, h, first);
  }

  const Bank& bank(unsigned& key, uint32_t& start) const {
    key -= InkFont::File::REGIONAL;
    if (key >= card::keyCount && extras && extras->parts.syllables) {
      key -= card::keyCount;
      start = extras->parts.syllables;
      return extras->parts.korean;
    }
    start = payload;
    return han;
  }
};
}  // namespace inkFile

InkFont::File::File() = default;
InkFont::File::~File() = default;

static bool readHeader(HalFile& file, Header& header, card::Header& bank) {
  const auto size = file.fileSize64();
  if (size > UINT32_MAX || file.read(&header, sizeof(header)) != sizeof(header) || memcmp(header.magic, "INKFONT", 7))
    return false;
  if (header.magic[7] == INKFONT_VERSION) return header.valid(120, size);
  const auto* bytes = reinterpret_cast<const uint8_t*>(&header);
  return bank.open(bytes, sizeof(header), size) &&
         (bytes[7] == card::standalone || header.valid(card::headerBytes, bank.index.offset));
}

bool InkFont::supports(HalFile& file) {
  Header header{};
  card::Header bank;
  if (!readHeader(file, header, bank)) return false;
  const auto bytes = static_cast<unsigned>(file.fileSize64());
  unsigned end = header.magic[7] == INKFONT_VERSION ? bytes : bank.index.offset;
  for (unsigned i = STYLES; i-- > 0;) {
    const auto& face = header.faces[i];
    if (!face.length) continue;
    const auto readAt = [&](unsigned offset, void* out, unsigned n) {
      return file.seek(header.index.offset + face.offset + offset) && file.read(out, n) == int(n);
    };
    if (!inktype::CardFace::lastBlockFits(face.length, end - header.glyphs[i], readAt)) return false;
    end = header.glyphs[i];
  }
  if (bank.companions) {
    unsigned n;
    auto directory = inkFile::readDirectory(file, bank, bytes, n);
    if (!directory || !card::Companions::validDirectory(bank, bytes, directory.get(), n)) return false;
  }
  return true;
}

std::shared_ptr<InkFont::File> InkFont::File::open(const char* path) {
  HalFile file;
  Header header{};
  const auto* bytes = reinterpret_cast<const uint8_t*>(&header);
  card::Header bank;
  if (!Storage.openFileForRead("INK", path, file) || !readHeader(file, header, bank)) return nullptr;
  const auto fileSize = static_cast<uint32_t>(file.fileSize64());
  const bool extended = bytes[7] != INKFONT_VERSION;
  const bool standalone = bytes[7] == card::standalone;
  unsigned end = fileSize;
  auto hash = fnv1a::hash(bytes, extended ? sizeof(header) : offsetof(Header, extension));
  if (extended) {
    end = bank.index.offset;
    if (bank.companions) {
      unsigned at;
      uint8_t directory[16];
      if (!card::Companions::locate(bank, fileSize, at) || !file.seek(at) ||
          file.read(directory, sizeof(directory)) != sizeof(directory))
        return nullptr;
      hash = fnv1a::hash(directory, sizeof(directory), hash);
    }
    hash = fnv1a::hash(&fileSize, sizeof(fileSize), hash);
  }
  // Multiple point sizes share the mapping. The directory hash covers companion widths and layouts.
  static std::weak_ptr<File> files[8];
  std::weak_ptr<File>* place = nullptr;
  for (auto& known : files) {
    auto f = known.lock();
    if (f && f->hash == hash && f->path == path) return f;
    if (!f) place = &known;
  }
  if (!place) return nullptr;
  auto f = std::make_shared<File>();
  f->path = path;
  f->hash = hash;
  const auto& index = header.index;
  if (!standalone && (!f->primary.open(file, index) || card::check(f->primary.data, index.size) != index.hash))
    return nullptr;
  unsigned count = 0;
  for (unsigned i = STYLES; i-- > 0;) {
    const auto& face = header.faces[i];
    const auto start = header.glyphs[i];
    if (!face.length) continue;
    auto& source = f->faces[i];
    if (!source.open(f->primary.data + face.offset, face.length) || !source.recordsFit(end - start)) return nullptr;
    if (!f->ligatures[i].open(source.face)) return nullptr;
    f->glyphs[i] = start;
    f->layouts[i].tables = header.tables[i];
    count = std::max(count, source.glyphs);
    end = start;
  }
  if (extended) {
    f->collection = makeUniqueNoThrow<inkFile::Collection>();
    if (!f->collection) {
      LOG_ERR("INK", "OOM: %zu-byte collection", sizeof(inkFile::Collection));
      return nullptr;
    }
    if (!f->collection->open(file, f->path.c_str(), fileSize, bank, count)) return nullptr;
    if (f->hasScripts()) {
      for (const auto& layout : f->layouts)
        if (layout.tables.size) return nullptr;
    }
  }
  // Each slot owns sixteen cache IDs. Before reusing one, discard the masks and widths it named.
  static uint8_t generations[std::size(files)]{};
  const unsigned slot = place - files;
  auto& generation = generations[slot];
  if (generation == 16) {
    InkFont::releaseCaches();
    builtinFonts::endPage();
    generation = 0;
  }
  f->cacheId = (generation++ << 3) | slot;
  *place = f;
  return f;
}

unsigned InkFont::File::region() const { return collection ? builtinFonts::hanForm(collection->defaultForm) : 0; }

inktype::Metrics InkFont::File::regionMetrics(const unsigned index, const int pixels) {
  return card::collectionMetrics(index - REGIONAL, pixels);
}

int InkFont::File::lookup(const unsigned style, const uint32_t cp) const {
  if (collection) {
    const unsigned key = card::keyFor(cp);
    static_assert(REGIONAL + card::hangulFiller <= UINT16_MAX);
    if (card::blank(key) || collection->han.has(key)) return int(REGIONAL + key);
    const auto* extra = collection->extras;
    if (extra && extra->parts.syllables && cp - 0xAC00 < 11172 && extra->parts.korean.has(cp - 0xAC00))
      return int(REGIONAL + card::keyCount + cp - 0xAC00);
  }
  const auto& primary = faces[style];
  const int glyph = primary.glyphs ? inktype::lookup(primary.face, cp) : -1;
  if (glyph < 0 && collection && collection->extras) return collection->extras->lookup(cp);
  return glyph;
}

const inktype::CardFace& InkFont::File::face(const unsigned style, unsigned& local, uint32_t& start) const {
  if (local >= faces[style].glyphs && collection && collection->extras) {
    const auto& extra = *collection->extras;
    for (unsigned i = 0; i < extra.parts.count; ++i) {
      if (local - extra.base[i] >= extra.parts.faces[i].card.glyphs) continue;
      local -= extra.base[i];
      const auto& f = extra.parts.faces[i == extra.parts.alternate ? i + region() : i];
      start = f.start;
      return f.card;
    }
  }
  start = glyphs[style];
  return faces[style];
}

bool InkFont::File::place(const unsigned style, unsigned index, uint32_t& at, unsigned& length) const {
  uint32_t start;
  if (regional(index)) {
    if (card::blank(index - REGIONAL)) return false;
    const auto& bank = collection->bank(index, start);
    if (!bank.place(index, at, length)) return false;
  } else {
    const auto& card = face(style, index, start);
    if (!card.place(index, at, length)) return false;
  }
  at += start;
  return true;
}

int InkFont::File::drawRegion(HalFile& input, unsigned index, const uint8_t* bytes, const unsigned length,
                              const int pixels, inktype::Metrics& box, inktype::Workspace* bands, uint8_t* dest,
                              const size_t capacity) const {
  box = regionMetrics(index, pixels);
  uint32_t start;
  const auto& bank = collection->bank(index, start);
  const unsigned size = (box.width * box.height + 3) / 4;
  if (!bands || size > capacity) return 0;
  auto& drawing = collection->drawing;
  unsigned hint;
  // A contour is consumed before rasterization clears the canvas. Use the current read batch.
  static_assert(card::maxCurve <= builtinFonts::CANVAS_BYTES / 2);
  struct Reader {
    HalFile& file;
    const char* path;
  } source{input, path.c_str()};
  const card::CurveReader curves{&source, [](void* context, unsigned offset, unsigned n) -> const uint8_t* {
                                   auto& source = *static_cast<Reader*>(context);
                                   auto& file = source.file;
                                   if (!file.isOpen() && !Storage.openFileForRead("INK", source.path, file))
                                     return nullptr;
                                   auto* buffer = builtinFonts::canvas();
                                   if (n > card::maxCurve || !file.seek(offset) || file.read(buffer, n) != int(n))
                                     return nullptr;
                                   return buffer;
                                 }};
  if (!bank.decode(index, region(), bytes, length, drawing, hint, &curves)) return -1;
  return freeink::noto::han::raster(drawing, pixels, box.top, box.width, box.height, *bands, dest, hint) ? int(size)
                                                                                                         : -1;
}

bool InkFont::File::hasScripts() const { return collection && collection->extras && collection->extras->hasScripts; }

bool InkFont::File::shape(const unsigned pixels, const char* text, std::string& out) const {
  return hasScripts() && ComplexShaper::shapeGroup(pixels * 64, text, out, nullptr, collection->extras->scripts);
}
