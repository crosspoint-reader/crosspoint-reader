#include "BuiltinFonts.h"

#include <BookPunctuation.h>
#include <EpdFont.h>
#include <HalMemory.h>
#include <Logging.h>
#include <Memory.h>
#include <Utf8.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <optional>
#include <utility>

#include "DrawnLetters.h"
#include "FontScratch.h"
#include "FreeInkNoto.h"
#include "ScriptLayout.h"
#include "noto/HanBold.h"
#include "noto/MarkAnchors.h"
#include "noto/Menu.h"
#include "noto/Sunuwar.h"
#include "noto/Text.h"

DrawnLetters drawnLetters;

namespace builtinFonts {
namespace {
namespace noto = freeink::noto;
using freeink::inktype::BandWorkspace;

constexpr unsigned SIZE_COUNT = MAX_POINT_SIZE - MIN_POINT_SIZE + 1;
constexpr unsigned STYLE_COUNT = 4;
constexpr unsigned FAMILY_COUNT = HAS_SERIF ? 2 : 1;
enum UiFace : unsigned { Ui8, Ui10, Ui10Bold, Ui12, Ui12Bold, UI_FACE_COUNT };
constexpr unsigned UI_FIRST = FAMILY_COUNT * SIZE_COUNT * STYLE_COUNT;
constexpr unsigned UI_SERIF_FIRST = UI_FIRST + UI_FACE_COUNT;
constexpr unsigned FACE_COUNT = UI_FIRST + FAMILY_COUNT * UI_FACE_COUNT;

struct Face {
  noto::Font font;
  uint32_t firstKey;   // Cache key of glyph 0
  uint32_t letterKey;  // The same for letters, which differ between Sans and Serif
};

struct Size {
  uint8_t pixels, advanceY, ascender;
  int8_t descender;
};
constexpr Size SIZES[SIZE_COUNT] = {{17, 23, 19, -5},  {19, 26, 21, -6},  {21, 29, 23, -7},  {23, 31, 25, -7},
                                    {25, 34, 27, -8},  {27, 37, 29, -8},  {29, 40, 32, -9},  {31, 42, 34, -10},
                                    {33, 45, 36, -10}, {35, 48, 38, -11}, {38, 51, 41, -11}, {40, 54, 43, -12},
                                    {42, 57, 45, -13}, {44, 60, 48, -13}, {46, 63, 50, -14}};

struct UiSize {
  Size size;
  noto::Style style;
};
constexpr UiSize UI_SIZES[UI_FACE_COUNT] = {{{17, 20, 16, -5}, noto::Style::Regular},
                                            {{21, 25, 20, -6}, noto::Style::Regular},
                                            {{21, 25, 20, -6}, noto::Style::Bold},
                                            {{25, 30, 24, -7}, noto::Style::Regular},
                                            {{25, 30, 24, -7}, noto::Style::Bold}};

// The tables of FreeInkNoto in the structures of EpdFont. Kerning is in sixteenths of a pixel.
constexpr auto INTERVALS = [] {
  std::array<EpdUnicodeInterval, std::size(noto::characters)> out{};
  for (size_t i = 0; i < out.size(); ++i) {
    out[i] = {noto::characters[i].first, noto::characters[i].last, noto::characters[i].index};
  }
  return out;
}();
constexpr auto LIGATURES = [] {
  std::array<EpdLigaturePair, std::size(noto::ligatures)> out{};
  for (size_t i = 0; i < out.size(); ++i) {
    const auto& pair = noto::ligatures[i];
    out[i] = {uint32_t(pair.left) << 16 | pair.right, pair.ligature};
  }
  return out;
}();
using KerningScale = std::array<int8_t, noto::kerning::unitCount>;
constexpr auto KERNING = [] {
  std::array<KerningScale, SIZE_COUNT> out{};
  for (unsigned i = 0; i < SIZE_COUNT; ++i) out[i] = noto::kerning::scale((MIN_POINT_SIZE + i) * 150, 72);
  return out;
}();
constexpr auto UI_KERNING = [] {
  std::array<KerningScale, UI_FACE_COUNT> out{};
  for (unsigned i = 0; i < UI_FACE_COUNT; ++i) out[i] = noto::kerning::scale(UI_SIZES[i].size.pixels);
  return out;
}();

constexpr unsigned faceIndex(const bool serif, const unsigned size, const unsigned style) {
  return (serif * SIZE_COUNT + size) * STYLE_COUNT + style;
}

// Sans and Serif share the extension glyphs, so they share a range of keys. Serif letters go after them.
constexpr unsigned SERIF_KEYS = noto::marksFirst;
constexpr unsigned KEYS_PER_FACE = SERIF_KEYS + noto::extensionFirst + 13;
constexpr unsigned FIRST_UI_KEY = 1 + SIZE_COUNT * STYLE_COUNT * KEYS_PER_FACE;

constexpr Face makeFace(const unsigned index) {
  if (index >= UI_FIRST) {
    const bool serif = index >= UI_SERIF_FIRST;
    const unsigned i = (index - UI_FIRST) % UI_FACE_COUNT;
    const uint32_t firstKey = FIRST_UI_KEY + i * KEYS_PER_FACE;
    const auto& ui = UI_SIZES[i];
    return {noto::menu::font(serif, ui.style, ui.size.pixels), firstKey, firstKey + serif * SERIF_KEYS};
  }
  const unsigned style = index % STYLE_COUNT, row = index / STYLE_COUNT, size = row % SIZE_COUNT;
  const bool serif = row >= SIZE_COUNT;
  const uint32_t firstKey = 1 + (size * STYLE_COUNT + style) * KEYS_PER_FACE;
  return {noto::font(serif, noto::Style(style), SIZES[size].pixels), firstKey, firstKey + serif * SERIF_KEYS};
}

template <size_t... I>
constexpr std::array<Face, sizeof...(I)> makeFaces(std::index_sequence<I...>) {
  return {makeFace(I)...};
}
constexpr auto FACES = makeFaces(std::make_index_sequence<FACE_COUNT>());

#if FREEINK_NOTO_CJK
#if FREEINK_NOTO_CJK
enum class PageInk : uint8_t { Monochrome, Gray, GrayWithBoldHan };
PageInk pageInk = PageInk::Monochrome;
#endif

constexpr unsigned symbolGlyph(const uint32_t codepoint) {
  for (const auto& range : noto::symbols::ranges) {
    if (codepoint >= range.first && codepoint <= range.last) {
      return noto::symbols::first + range.index + codepoint - range.first;
    }
  }
  return 0;
}
constexpr unsigned CJK_DASHES = symbolGlyph(0x2014), CJK_DOTS = symbolGlyph(0x2025);
constexpr unsigned CJK_SINGLE_QUOTES = symbolGlyph(0x2018), CJK_DOUBLE_QUOTES = symbolGlyph(0x201C);
static_assert(CJK_DASHES != 0 && CJK_DOTS != 0 && CJK_SINGLE_QUOTES != 0 && CJK_DOUBLE_QUOTES != 0);
static_assert(symbolGlyph(0x2015) == CJK_DASHES + 1 && symbolGlyph(0x2026) == CJK_DOTS + 1);
static_assert(symbolGlyph(0x2019) == CJK_SINGLE_QUOTES + 1 && symbolGlyph(0x201D) == CJK_DOUBLE_QUOTES + 1);

// The modifier letters U+02BB and U+02BC share Latin drawings with ‘ and ’.
unsigned fullWidthGlyph(const uint32_t cp) {
  if (bookPunctuation::style == bookPunctuation::Style::Latin) return 0;
  if (cp - 0x2014u < 2) return CJK_DASHES + (cp - 0x2014u);
  if (cp - 0x2025u < 2) return CJK_DOTS + (cp - 0x2025u);
  if (bookPunctuation::style == bookPunctuation::Style::Chinese) {
    if (cp - 0x2018u < 2) return CJK_SINGLE_QUOTES + (cp - 0x2018u);
    if (cp - 0x201Cu < 2) return CJK_DOUBLE_QUOTES + (cp - 0x201Cu);
  }
  return 0;
}
#endif

// Drawn glyphs of one page. Latin and other small glyphs are stored as they are from the start.
// Han, Hangul and Indic glyphs are packed (blank bytes left out) from the end.
struct Cache {
  struct Slot {
    uint32_t key;
    uint16_t offset;
  };
  static constexpr unsigned SLOTS = 128;
  static constexpr unsigned PACKED = 0x8000;
  static constexpr unsigned MAX_GLYPH = 900;

  Slot slots[SLOTS]{};
  uint8_t pixels[8192];
  unsigned used = 0;
  unsigned floor = sizeof(pixels);
  bool usedOnPage = false;
  bool resident = false;  // Holds glyphs of an earlier page
  bool full = false;
  bool keep = false;  // Holds Han, which is slow to draw

  static unsigned bucket(const unsigned key) { return (key * 2654435761u) >> 25; }

  void clear() {
    used = 0;
    floor = sizeof(pixels);
    memset(slots, 0, sizeof(slots));
  }

  template <class Draw>
  const uint8_t* packedGlyph(const unsigned key, const unsigned variant, const unsigned size, uint8_t* out,
                             Draw&& draw) {
    unsigned i = bucket(key);
    for (unsigned tries = 0; tries < SLOTS && slots[i].key; ++tries, i = (i + 1) % SLOTS) {
      const auto slot = slots[i];
      if (slot.key != key || !(slot.offset & PACKED)) continue;
      const uint8_t* src = pixels + (slot.offset & ~PACKED);
      if (*src++ != variant) continue;
      unsigned j = 8u * *src++;
      const unsigned end = size - 8u * *src++;
      memset(out, 0, j);
      memset(out + end, 0, size - end);
      while (j < end) {
        const unsigned mask = *src++;
        for (unsigned bit = 1; bit <= 128 && j < end; bit *= 2) out[j++] = (mask & bit) ? *src++ : 0;
      }
      return out;
    }
    const auto* image = draw();
    if (!image || storePacked(i, key, variant, size, image)) return image;
    if (resident) {
      // Only the first overflow may discard glyphs from the preceding page.
      resident = false;
      clear();
      full = !storePacked(bucket(key), key, variant, size, image);
    } else {
      full = true;
    }
    return image;
  }

  // Three header bytes, then a mask of the nonzero bytes in each group of eight.
  bool storePacked(const unsigned i, const unsigned key, const unsigned variant, const unsigned size,
                   const uint8_t* image) {
    if (slots[i].key) return false;
    unsigned begin = 0, limit = size;
    static constexpr uint8_t blank[8]{};
    while (begin + 8 <= size && !memcmp(image + begin, blank, 8)) begin += 8;
    while (limit >= begin + 8 && !memcmp(image + limit - 8, blank, 8)) limit -= 8;
    if (floor - used < 3 + (limit - begin + 7) / 8) return false;
    // Build backwards so an entry that does not fit leaves both cursors intact.
    unsigned cursor = floor;
    for (unsigned end = limit; end > begin;) {
      const unsigned start = (end - 1) & ~7u;
      unsigned mask = 0;
      while (end > start) {
        --end;
        if (!image[end]) continue;
        if (cursor == used) return false;
        pixels[--cursor] = image[end];
        mask |= 1u << (end - start);
      }
      if (cursor == used) return false;
      pixels[--cursor] = mask;
    }
    if (cursor - used < 3) return false;
    pixels[--cursor] = (size - limit) / 8;
    pixels[--cursor] = begin / 8;
    pixels[--cursor] = variant;
    floor = cursor;
    slots[i] = {key, uint16_t(cursor | PACKED)};
    return true;
  }

  // Slot of a plain glyph, or the free slot it would take.
  unsigned find(const uint32_t key) const {
    unsigned i = bucket(key);
    for (unsigned tries = 0; tries < SLOTS; ++tries, i = (i + 1) % SLOTS) {
      if (holds(i, key) || !slots[i].key) break;
    }
    return i;
  }

  bool holds(const unsigned i, const uint32_t key) const { return slots[i].key == key && !(slots[i].offset & PACKED); }

  static uint32_t keyOf(const Face& face, const unsigned glyph) {
    constexpr unsigned MARKS_FIRST_KEY = 1 + (SIZE_COUNT * STYLE_COUNT + UI_FACE_COUNT) * KEYS_PER_FACE;
    constexpr unsigned MARKS_PER_SIZE = 640;
    static_assert(std::size(noto::marks::widths) <= MARKS_PER_SIZE);
    static_assert(MARKS_FIRST_KEY + (noto::maxPixels - 17 + 1) * MARKS_PER_SIZE - 1 <= DrawnLetters::MAX_KEY);
    if (glyph >= noto::marksFirst) {
      return MARKS_FIRST_KEY + (face.font.size - 17) * MARKS_PER_SIZE + (glyph - noto::marksFirst);
    }
    return glyph + (glyph < noto::extensionFirst ? face.letterKey : face.firstKey);
  }

  template <class Draw>
  const uint8_t* glyph(const uint32_t key, const unsigned length, Draw&& draw) {
    unsigned i = find(key);
    if (holds(i, key)) return pixels + slots[i].offset;
    if (slots[i].key || used + length > floor) {
      if (floor < sizeof(pixels)) return nullptr;
      clear();
      i = bucket(key);
    }
    if (length > floor - used) return nullptr;
    const int size = draw(pixels + used, sizeof(pixels) - used);
    if (size != int(length)) return nullptr;
    slots[i] = {key, uint16_t(used)};
    used += size;
    return pixels + used - size;
  }
};
static_assert(FREEINK_NOTO_IPA, "The cache has a range of keys for the phonetic letters");
static_assert(noto::maxPixels < 64);  // Two flags above the size in the cache variant of a phonetic letter
static_assert(noto::glyphNumbering == 1, "FreeInkNoto renumbered its glyphs. Update MarkLayout.h and ScriptLayout.cpp");

constexpr size_t CANVAS_BYTES = Cache::MAX_GLYPH;
bool onPage = false;  // A page of a book: its letters are kept
FontScratch* scratch = nullptr;
std::unique_ptr<Cache> cache;
bool cacheWanted = false;
size_t cacheReserve = READER_RESERVE;
noto::HanRegion hanRegion = noto::HanRegion::Simplified;

void metrics(void* context, [[maybe_unused]] const uint32_t cp, unsigned index, EpdGlyph& out) {
#if FREEINK_NOTO_CJK
  if (const auto replacement = fullWidthGlyph(cp)) index = replacement;
#endif
  const auto& face = *static_cast<const Face*>(context);
  if (onPage && index < noto::han::first) {
    DrawnLetters::Bounds box;
    if (drawnLetters.bounds(Cache::keyOf(face, index), box)) {
      out = {box.width, box.height, face.font.advance(index),
             box.left,  box.top,    uint16_t((box.width * box.height + 3) / 4),
             index};
      return;
    }
  }
  noto::metrics(face.font, index, out);
}

bool memoryLeft(const size_t bytes, const size_t reserve) {
  const auto heap = HalMemory::getInternalHeap();
  return heap.freeBytes >= bytes + reserve && heap.largestBlockBytes >= bytes + 16 * 1024;
}

void makeCache() {
  cacheWanted = false;
  if (memoryLeft(sizeof(Cache), cacheReserve)) cache = makeUniqueNoThrow<Cache>();
}

// Shown for a character whose drawing cannot be read. Keeps its cell.
const uint8_t* missingGlyph(const EpdGlyph& glyph, uint8_t* pixels) {
  const unsigned w = glyph.width, h = glyph.height;
  if (w < 6 || h < 6) return nullptr;
  memset(pixels, 0, glyph.dataLength);
  for (unsigned y = 2; y < h - 2; ++y) {
    for (unsigned x = 1; x < w - 1; ++x) {
      if (x != 1 && x != w - 2 && y != 2 && y != h - 3) continue;
      const unsigned at = y * w + x;
      pixels[at / 4] |= uint8_t(3u << (6 - 2 * (at & 3)));
    }
  }
  return pixels;
}

// Keeps a letter for the rest of the page and the pages after it. False when there is no room: the
// small cache then takes the rest of the page.
bool keepLetter(const uint32_t key, const uint8_t* pixels, const EpdGlyph& glyph) {
  const unsigned bytes = glyph.dataLength;
  if (!drawnLetters.hasRoom(bytes)) {
    if (drawnLetters.addedOnThisPage()) return false;
    drawnLetters.clear();
    if (!drawnLetters.hasRoom(bytes)) return false;
  }
  drawnLetters.addingNow();
  return drawnLetters.add(key, pixels, bytes, {glyph.width, glyph.height, glyph.left, glyph.top});
}

const uint8_t* bitmap(void* context, const EpdGlyph* glyph) {
  if (!glyph->width || !glyph->height) return nullptr;
  const auto& face = *static_cast<const Face*>(context);
  const unsigned index = glyph->dataOffset, size = glyph->dataLength;
#if FREEINK_NOTO_CJK
  static BandWorkspace<2> slowBands;
  const bool boldHan = pageInk != PageInk::Monochrome && face.firstKey < FIRST_UI_KEY && face.font.isBold() &&
                       noto::han::bold::supports(index);
  if (boldHan) pageInk = PageInk::GrayWithBoldHan;
#else
  static BandWorkspace<1> slowBands;
#endif
  static uint8_t pixels[CANVAS_BYTES];
  auto* bands = scratch ? scratch->raster() : nullptr;
  auto paint = [&](uint8_t* out, const size_t capacity) -> const uint8_t* {
#if FREEINK_NOTO_CJK
    if (boldHan) {
      const auto draw = [&](auto& work) {
        return noto::han::bold::draw(index, hanRegion, face.font.size, glyph->top, glyph->width, glyph->height, work,
                                     out, capacity);
      };
      return (bands ? draw(*bands) : draw(slowBands)) == int(size) ? out : nullptr;
    }
#endif
    const int drawn = bands ? noto::draw(face.font, index, *glyph, hanRegion, *bands, out, capacity)
                            : noto::draw(face.font, index, *glyph, hanRegion, slowBands, out, capacity);
    return drawn == int(size) ? out : nullptr;
  };

  if (index >= noto::han::first) {
    // An isolated list number or Chinese quote can use the canvas without starting a page cache.
    if (cacheWanted && index < noto::symbols::first) makeCache();
    const bool han = index < noto::hangul::first;
    if (size > CANVAS_BYTES) {
      // A few wide Indic ligatures. They use the cache's memory as a canvas.
      if (!cache) cache = makeUniqueNoThrow<Cache>();
      if (!cache || size > sizeof(cache->pixels)) {
        LOG_ERR("GLY", "No memory for a %u byte glyph", size);
        return nullptr;
      }
      cache->resident = false;
      cache->full = true;
      cache->clear();
      return paint(cache->pixels, sizeof(cache->pixels));
    }
    const uint8_t* image;
    if (cache && bands) {
      cache->usedOnPage = true;
      if (han) cache->keep = true;
      unsigned variant = face.font.size;
#if FREEINK_NOTO_CJK
      // Six variants per size fit in the one-byte cache tag. Menu sizes start at the same 17 px.
      static_assert((noto::maxPixels - SIZES[0].pixels + 1) * 6 <= 256);
      if (han) variant = (face.font.size - SIZES[0].pixels) * 6 + 2 * unsigned(hanRegion) + boldHan;
#endif
      if (index >= noto::ipa::first) variant |= face.font.isBold() << 7 | (face.font.hint.boldX != 0) << 6;
      image = cache->packedGlyph(index, variant, size, pixels, [&] { return paint(pixels, CANVAS_BYTES); });
    } else {
      image = paint(pixels, CANVAS_BYTES);
    }
    return image || !han ? image : missingGlyph(*glyph, pixels);
  }

  const uint32_t key = Cache::keyOf(face, index);
  if (onPage) {
    if (const auto* known = drawnLetters.find(key)) return known;
  }
  if (onPage && bands) {
    const auto* image = paint(pixels, CANVAS_BYTES);
    if (image) onPage = keepLetter(key, image, *glyph);
    return image;
  }
  if (cacheWanted) makeCache();
  if (cache && bands) {
    cache->usedOnPage = true;
    const auto* image = cache->glyph(key, size, [&](uint8_t* out, const size_t capacity) {
      return noto::draw(face.font, index, *glyph, noto::HanRegion::Simplified, *bands, out, capacity);
    });
    if (image) return image;
  }
  return paint(pixels, CANVAS_BYTES);
}

bool isDrawn(const unsigned index) {
  if (index >= noto::symbols::first) return FREEINK_NOTO_CJK;
  return index < noto::han::first || index >= noto::hangul::first || noto::han::find(index, hanRegion);
}

bool shape(void* context, const char* text, std::string* out) {
  return scriptLayout::shape(static_cast<const Face*>(context)->font.size, text, *out);
}

std::optional<int8_t> kerning(void* context, const uint32_t left, const uint32_t right) {
  const auto& face = *static_cast<const Face*>(context);
  if (left - 0x11BC0u < 58) return noto::sunuwar::kerning(face.font.size, left, right);
  if (left - 0x05D0u < 27 && right - 0x05D0u < 27) {
    return noto::kerning::hebrew(left, right, face.font.size, face.font.isBold());
  }
#if FREEINK_NOTO_CJK
  // A Latin pair adjustment would shorten the full-width cell next to an English word.
  if (fullWidthGlyph(left) || fullWidthGlyph(right)) return 0;
#endif
  return std::nullopt;
}

template <bool Serif>
std::optional<int8_t> menuKerning(void* context, const uint32_t left, const uint32_t right) {
  const auto& face = *static_cast<const Face*>(context);
  const auto adjusted = noto::menu::kerning(Serif, face.font.size, left, right);
  return adjusted ? adjusted : kerning(context, left, right);
}

constexpr EpdFontData makeData(const unsigned index) {
  const bool ui = index >= UI_FIRST;
  const unsigned row = index / STYLE_COUNT % SIZE_COUNT;
  const auto& uiSize = UI_SIZES[ui ? (index - UI_FIRST) % UI_FACE_COUNT : 0];
  const auto& size = ui ? uiSize.size : SIZES[row];
  const unsigned style = ui ? unsigned(uiSize.style) : index % STYLE_COUNT;
  const auto& kern = noto::kerning::faces[style];
  EpdFontData data{};
  data.intervals = INTERVALS.data();
  data.intervalCount = INTERVALS.size();
  data.advanceY = size.advanceY;
  data.ascender = size.ascender;
  data.descender = size.descender;
  data.is2Bit = true;
  data.kernLeftCodepoints = kern.left;
  data.kernLeftClassIds = kern.leftClasses;
  data.kernRightCodepoints = kern.right;
  data.kernRightClassIds = kern.rightClasses;
  data.kernMatrix = (ui ? UI_KERNING[(index - UI_FIRST) % UI_FACE_COUNT] : KERNING[row]).data();
  data.kernRowOffsets = kern.rows;
  data.kernSparseCols = kern.columns;
  data.kernSparseValues = kern.values;
  data.kernLeftEntryCount = kern.leftCount;
  data.kernRightEntryCount = kern.rightCount;
  data.kernLeftClassCount = kern.leftClassCount;
  data.kernRightClassCount = kern.rightClassCount;
  data.ligaturePairs = LIGATURES.data();
  data.ligaturePairCount = LIGATURES.size();
  data.glyphMissCtx = const_cast<Face*>(&FACES[index]);
  data.vectorBitmapHandler = bitmap;
  data.kernHandler = kerning;
  data.shapeHandler = shape;
  data.metricsHandler = metrics;
  data.drawnHandler = isDrawn;
  return data;
}

constexpr EpdFontData makeUiData(const unsigned index) {
  auto data = makeData(UI_FIRST + index);
  data.kernHandler = index < UI_FACE_COUNT ? menuKerning<false> : menuKerning<true>;
  return data;
}

template <size_t... I>
constexpr std::array<EpdFontData, sizeof...(I)> makeAllData(EpdFontData (*make)(unsigned), std::index_sequence<I...>) {
  return {make(I)...};
}

template <size_t... I>
constexpr std::array<EpdFont, sizeof...(I)> makeFonts(const EpdFontData* data, std::index_sequence<I...>) {
  return {EpdFont(&data[I])...};
}

// Separate arrays let the linker drop the unused menu fonts and their kerning tables.
constexpr auto BOOK_INDICES = std::make_index_sequence<UI_FIRST>();
constexpr auto UI_INDICES = std::make_index_sequence<FAMILY_COUNT * UI_FACE_COUNT>();
constexpr auto DATA = makeAllData(makeData, BOOK_INDICES);
constexpr auto FONTS = makeFonts(DATA.data(), BOOK_INDICES);
constexpr auto UI_DATA = makeAllData(makeUiData, UI_INDICES);
constexpr auto UI_FONTS = makeFonts(UI_DATA.data(), UI_INDICES);

// Gray menu text at 1.5 times the size, for a board with a UI scale. Its cache keys are those of the
// black and white menu fonts, which such a board does not use.
constexpr UiSize SCALED_UI_SIZES[UI_FACE_COUNT] = {{{25, 30, 24, -7}, noto::Style::Regular},
                                                   {{31, 38, 30, -9}, noto::Style::Regular},
                                                   {{31, 38, 30, -9}, noto::Style::Bold},
                                                   {{38, 45, 36, -10}, noto::Style::Regular},
                                                   {{38, 45, 36, -10}, noto::Style::Bold}};
constexpr uint8_t SCALED_UI_POINTS[UI_FACE_COUNT] = {12, 15, 15, 18, 18};  // Reader sizes with the same kerning

constexpr Face makeScaledUiFace(const unsigned index) {
  Face face = FACES[UI_FIRST + index];
  const auto& ui = SCALED_UI_SIZES[index % UI_FACE_COUNT];
  face.font = noto::font(index >= UI_FACE_COUNT, ui.style, ui.size.pixels, nullptr, noto::Use::Menu);
  face.font.hint.mono = false;
  return face;
}

template <size_t... I>
constexpr std::array<Face, sizeof...(I)> makeScaledUiFaces(std::index_sequence<I...>) {
  return {makeScaledUiFace(I)...};
}
constexpr auto SCALED_UI_FACES = makeScaledUiFaces(std::make_index_sequence<FAMILY_COUNT * UI_FACE_COUNT>());

constexpr EpdFontData makeScaledUiData(const unsigned index) {
  const auto& ui = SCALED_UI_SIZES[index % UI_FACE_COUNT];
  auto data = makeData(UI_FIRST + index);
  data.advanceY = ui.size.advanceY;
  data.ascender = ui.size.ascender;
  data.descender = ui.size.descender;
  data.kernMatrix = KERNING[SCALED_UI_POINTS[index % UI_FACE_COUNT] - MIN_POINT_SIZE].data();
  data.glyphMissCtx = const_cast<Face*>(&SCALED_UI_FACES[index]);
  return data;
}

constexpr auto SCALED_UI_DATA = makeAllData(makeScaledUiData, UI_INDICES);
constexpr auto SCALED_UI_FONTS = makeFonts(SCALED_UI_DATA.data(), UI_INDICES);

// Keeps the cache for the next page only if it was used and enough memory is left.
void keepCache(const bool useful) {
  if (!cache || cache->full || !useful) {
    endPage();
    return;
  }
  cacheWanted = false;
  if (!memoryLeft(0, MENU_RESERVE)) {
    cache.reset();
    return;
  }
  cache->keep = false;
  cache->resident = true;
  cache->usedOnPage = false;
}
}  // namespace

EpdFontFamily readerFamily(const bool serif, const uint8_t pointSize) {
  const auto* fonts = &FONTS[faceIndex(serif && HAS_SERIF, pointSize - MIN_POINT_SIZE, 0)];
  return EpdFontFamily(pointSize, fonts, fonts + 1, fonts + 2, fonts + 3);
}

EpdFontFamily uiFamily(const bool serif, const uint8_t pointSize) {
  const auto* fonts = &UI_FONTS[serif && HAS_SERIF ? UI_FACE_COUNT : 0];
  if (pointSize == 8) return EpdFontFamily(8, fonts + Ui8);
  if (pointSize == 10) return EpdFontFamily(10, fonts + Ui10, fonts + Ui10Bold);
  return EpdFontFamily(12, fonts + Ui12, fonts + Ui12Bold);
}

EpdFontFamily scaledUiFamily(const bool serif, const uint8_t pointSize) {
  const auto* fonts = &SCALED_UI_FONTS[serif && HAS_SERIF ? UI_FACE_COUNT : 0];
  if (pointSize == 12) return EpdFontFamily(12, fonts + Ui8);
  if (pointSize == 15) return EpdFontFamily(15, fonts + Ui10, fonts + Ui10Bold);
  return EpdFontFamily(18, fonts + Ui12, fonts + Ui12Bold);
}

void setScratch(FontScratch* memory) { scratch = memory; }

void beginPage(const size_t reserve) {
  cacheReserve = reserve;
  cacheWanted = !cache;
}

void endPage() {
  cacheWanted = false;
  cache.reset();
}

void releaseLetters() { drawnLetters.clear(); }

void enterPage() {
  onPage = true;
  drawnLetters.nextPage();
  keepCache(cache && cache->resident);
}

void leavePage() {
#if FREEINK_NOTO_CJK
  pageInk = PageInk::Monochrome;
#endif
  onPage = false;
  keepCache(cache && cache->usedOnPage && cache->keep);
}

#if FREEINK_NOTO_CJK
bool finishGrayPage(const bool packed) {
  const bool boldHan = pageInk == PageInk::GrayWithBoldHan;
  pageInk = PageInk::Monochrome;
  // Even part of a packed page is worth keeping. leavePage still checks the memory reserve.
  if (packed && cache && cache->keep && cache->floor != sizeof(cache->pixels)) cache->full = false;
  return boldHan;
}

void prepareGrayPage(const bool packedHit) {
  pageInk = PageInk::Gray;
  // The first miss (often the status bar) must not evict the body of this same page.
  if (packedHit && cache && cache->resident && cache->floor != sizeof(cache->pixels)) cache->resident = false;
}
#endif

void reservePage(const EpdFontData* data, const char* text) {
  if (!cache || !cache->resident || !cache->used || cache->floor != sizeof(cache->pixels)) return;
  const auto& face = *static_cast<const Face*>(data->glyphMissCtx);
  const EpdFont font(data);
  unsigned remaining = cache->floor - cache->used;
  const auto* cursor = reinterpret_cast<const uint8_t*>(text);
  while (const uint32_t cp = utf8NextCodepoint(&cursor)) {
    EpdGlyph decoded{};
    const auto* glyph = font.getGlyph(cp, decoded);
    if (!glyph || !glyph->dataLength || glyph->dataOffset >= noto::han::first) continue;
    const auto key = Cache::keyOf(face, glyph->dataOffset);
    if (cache->holds(cache->find(key), key)) continue;
    if (glyph->dataLength > remaining) {
      cache->clear();
      return;
    }
    remaining -= glyph->dataLength;
  }
}

void setLanguage(const std::string_view language, const bool preferTraditionalHan) {
  hanRegion = preferTraditionalHan ? noto::HanRegion::Traditional : noto::han::region(language);
#if FREEINK_NOTO_CJK
  const auto end = language.find_first_of("-_");
  const auto primary = language.substr(0, end);
  if (noto::han::same(primary, "zh") || noto::han::same(primary, "cmn") || noto::han::same(primary, "yue")) {
    bookPunctuation::style = bookPunctuation::Style::Chinese;
  } else {
    bookPunctuation::style =
        noto::han::same(primary, "ja") ? bookPunctuation::Style::Japanese : bookPunctuation::Style::Latin;
  }
#endif
}

namespace {
namespace anchors = noto::anchors;

const anchors::Mark* findMark(const uint32_t codepoint) {
  const auto* found = std::lower_bound(std::begin(anchors::marks), std::end(anchors::marks), codepoint,
                                       [](const auto& mark, const uint32_t cp) { return mark.codepoint < cp; });
  return found != std::end(anchors::marks) && found->codepoint == codepoint ? found : nullptr;
}

constexpr uint32_t SHADDA = 0x0651;

bool shaddaFollows(const char* rest) {
  const auto* cursor = reinterpret_cast<const uint8_t*>(rest);
  uint32_t cp;
  do cp = utf8NextCodepoint(&cursor);
  while (cp != SHADDA && findMark(cp));
  return cp == SHADDA;
}
}  // namespace

bool MarkAnchors::place(const uint32_t mark, const EpdFontData* markFont, const char* rest, int& x, int& y) {
  if (markFont != font || !isBuiltin(font)) return false;
  const auto* found = findMark(mark);
  const auto* letters = std::find_if(std::begin(anchors::letters), std::end(anchors::letters),
                                     [&](const auto& range) { return letter >= range.first && letter <= range.last; });
  const bool arabic = mark >= 0x0600;
  if (!found || letters == std::end(anchors::letters) || arabic != (letter >= 0x0600)) return false;

  const auto& face = *static_cast<const Face*>(font->glyphMissCtx);
  const bool bold = face.font.isBold();
  unsigned slot = found->slot;
  int steps = 0;
  if (arabic) {
    const bool below = slot == 1;
    if (onAlef) slot += 2;
    // The shadda is next to the letter, also when the text has the vowel first.
    auto& height = stacked[below];
    if (mark == SHADDA) {
      if (!height) height = found->rise[bold];
    } else {
      if (!below && !height && shaddaFollows(rest)) height = findMark(SHADDA)->rise[bold];
      steps = below ? -height : height;
      height += found->rise[bold];
    }
  }

  const auto& point =
      (bold ? anchors::bold : anchors::regular)[letters->index + (letter - letters->first) * letters->slots + slot];
  if (point.x == anchors::none) return false;
  const auto pixels = [&](const int units) { return (units * face.font.size + (units < 0 ? -500 : 500)) / 1000; };
  x = pixels(point.x * anchors::step + found->x[bold]);
  y = pixels((point.y + steps) * anchors::step + found->y[bold]);
  return true;
}

}  // namespace builtinFonts
