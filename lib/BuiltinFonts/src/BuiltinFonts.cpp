#include "BuiltinFonts.h"

#include <EpdFont.h>
#include <HalMemory.h>
#include <Logging.h>
#include <Memory.h>
#include <Utf8.h>

#include <array>
#include <cstring>
#include <utility>

#include "DrawnLetters.h"
#include "FontScratch.h"
#include "FreeInkNoto.h"
#include "ScriptLayout.h"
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
  const noto::ready::Set* ready;
};
constexpr UiSize UI_SIZES[UI_FACE_COUNT] = {{{17, 20, 16, -5}, noto::Style::Regular, &noto::ready::set20},
                                            {{21, 25, 20, -6}, noto::Style::Regular, &noto::ready::set17},
                                            {{21, 25, 20, -6}, noto::Style::Bold, &noto::ready::set16},
                                            {{25, 30, 24, -7}, noto::Style::Regular, &noto::ready::set19},
                                            {{25, 30, 24, -7}, noto::Style::Bold, &noto::ready::set18}};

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

// Only the regular reader faces at 12, 14, 16 and 18 points have ready-drawn letters.
constexpr const noto::ready::Set* readySet(const bool serif, const unsigned pointSize) {
  using namespace noto::ready;
  switch (pointSize) {
    case 12:
      return serif ? &other3 : &set3;
    case 14:
      return serif ? &other7 : &set7;
    case 16:
      return serif ? &other11 : &set11;
    case 18:
      return serif ? &other15 : &set15;
    default:
      return nullptr;
  }
}

// Sans and Serif share the extension glyphs, so they share a range of keys. Serif letters go after them.
constexpr unsigned SERIF_KEYS = noto::marksFirst;
constexpr unsigned KEYS_PER_FACE = SERIF_KEYS + noto::extensionFirst + 13;

constexpr Face makeFace(const unsigned index) {
  if (index >= UI_FIRST) {
    const bool serif = index >= UI_SERIF_FIRST;
    const unsigned i = (index - UI_FIRST) % UI_FACE_COUNT;
    const uint32_t firstKey = 1 + (SIZE_COUNT * STYLE_COUNT + i) * KEYS_PER_FACE;
    const auto& ui = UI_SIZES[i];
    return {noto::font(serif, ui.style, ui.size.pixels, serif ? nullptr : ui.ready, noto::Use::Menu), firstKey,
            firstKey + serif * SERIF_KEYS};
  }
  const unsigned style = index % STYLE_COUNT, row = index / STYLE_COUNT, size = row % SIZE_COUNT;
  const bool serif = row >= SIZE_COUNT;
  const uint32_t firstKey = 1 + (size * STYLE_COUNT + style) * KEYS_PER_FACE;
  return {noto::font(serif, noto::Style(style), SIZES[size].pixels,
                     style ? nullptr : readySet(serif, MIN_POINT_SIZE + size)),
          firstKey, firstKey + serif * SERIF_KEYS};
}

template <size_t... I>
constexpr std::array<Face, sizeof...(I)> makeFaces(std::index_sequence<I...>) {
  return {makeFace(I)...};
}
constexpr auto FACES = makeFaces(std::make_index_sequence<FACE_COUNT>());

#if FREEINK_NOTO_CJK
bool cjkPunctuation = false;
constexpr unsigned DASHES = 898, DOTS = 915;  // Latin glyphs of U+2014, U+2015 and of U+2025, U+2026

constexpr unsigned symbolGlyph(const uint32_t codepoint) {
  for (const auto& range : noto::symbols::ranges) {
    if (codepoint >= range.first && codepoint <= range.last) {
      return noto::symbols::first + range.index + codepoint - range.first;
    }
  }
  return 0;
}
constexpr unsigned CJK_DASHES = symbolGlyph(0x2014), CJK_DOTS = symbolGlyph(0x2025);
static_assert(CJK_DASHES && CJK_DOTS && symbolGlyph(0x20B9F) == noto::symbols::first + noto::symbols::bank.glyphs - 1,
              "FreeInkNoto has other symbols");
#endif

void metrics(void* context, unsigned index, EpdGlyph& out) {
#if FREEINK_NOTO_CJK
  if (cjkPunctuation) {
    if (index - DASHES < 2) index += CJK_DASHES - DASHES;
    if (index - DOTS < 2) index += CJK_DOTS - DOTS;
  }
#endif
  noto::metrics(static_cast<const Face*>(context)->font, index, out);
}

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
  bool keep = false;  // Holds Han or another font's glyphs, which are slow to draw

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

bool onPage = false;  // A page of a book: its letters are kept with those of other fonts
FontScratch* scratch = nullptr;
std::unique_ptr<Cache> cache;
bool cacheWanted = false;
size_t cacheReserve = READER_RESERVE;
noto::HanRegion hanRegion = noto::HanRegion::Simplified;
bool hasLanguage = false;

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
bool keepLetter(const uint32_t key, const uint8_t* pixels, const unsigned bytes) {
  if (!drawnLetters.hasRoom(bytes)) {
    if (drawnLetters.addedOnThisPage()) return false;
    drawnLetters.clear();
    if (!drawnLetters.hasRoom(bytes)) return false;
  }
  drawnLetters.addingNow();
  return drawnLetters.add(key, pixels, bytes);
}

const uint8_t* bitmap(void* context, const EpdGlyph* glyph) {
  if (!glyph->width || !glyph->height) return nullptr;
  const auto& face = *static_cast<const Face*>(context);
  const unsigned index = glyph->dataOffset, size = glyph->dataLength;
  static BandWorkspace<1> slowBands;
  auto* const pixels = canvas();
  auto* bands = scratch ? scratch->raster() : nullptr;
  auto paint = [&](uint8_t* out, const size_t capacity) -> const uint8_t* {
    const int drawn = bands ? noto::draw(face.font, index, *glyph, hanRegion, *bands, out, capacity)
                            : noto::draw(face.font, index, *glyph, hanRegion, slowBands, out, capacity);
    return drawn == int(size) ? out : nullptr;
  };

  if (index >= noto::han::first) {
    if (cacheWanted) makeCache();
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
      unsigned variant = han ? face.font.size * 4 + unsigned(hanRegion) : face.font.size;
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
  const auto* image = face.font.isReady(index) ? noto::ready::draw(*face.font.ready, index, size, pixels)
                                               : noto::ready::drawFrequent(face.font.ready, index, size, pixels);
  if (onPage && bands) {
    if (!image) image = paint(pixels, CANVAS_BYTES);
    if (image) onPage = keepLetter(key, image, size);
  }
  if (image) return image;
  if (cacheWanted) makeCache();
  if (cache && bands) {
    cache->usedOnPage = true;
    image = cache->glyph(key, size, [&](uint8_t* out, const size_t capacity) {
      return noto::draw(face.font, index, *glyph, noto::HanRegion::Simplified, *bands, out, capacity);
    });
    if (image) return image;
  }
  return paint(pixels, CANVAS_BYTES);
}

}  // namespace

const uint8_t* drawCached(const uint32_t key, const EpdGlyph& glyph, const void* font, const DrawGlyph draw) {
  auto* const pixels = canvas();
  auto* bands = scratch ? scratch->raster() : nullptr;
  if (!bands) return nullptr;
  if (cacheWanted) makeCache();
  // A few wide letters need the cache's memory as a canvas.
  if (!cache && glyph.dataLength > CANVAS_BYTES) cache = makeUniqueNoThrow<Cache>();
  if (cache) {
    cache->usedOnPage = true;
    cache->keep = true;
    const auto* image = cache->glyph(key, glyph.dataLength, [&](uint8_t* out, const size_t capacity) {
      return draw(font, glyph, *bands, out, capacity);
    });
    if (image) return image;
  }
  return draw(font, glyph, *bands, pixels, CANVAS_BYTES) == int(glyph.dataLength) ? pixels : nullptr;
}

namespace {
bool isDrawn(const unsigned index) {
  if (index >= noto::symbols::first) return FREEINK_NOTO_CJK;
  return index < noto::han::first || index >= noto::hangul::first || noto::han::find(index, hanRegion);
}

bool shape(void* context, const char* text, std::string* out) {
  return scriptLayout::shape(static_cast<const Face*>(context)->font.size, text, *out);
}

int8_t sunuwarKerning(void* context, const uint32_t left, const uint32_t right) {
  return noto::sunuwar::kerning(static_cast<const Face*>(context)->font.size, left, right);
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
  data.kernHandler = sunuwarKerning;
  data.shapeHandler = shape;
  data.metricsHandler = metrics;
  data.drawnHandler = isDrawn;
  return data;
}

template <size_t... I>
constexpr std::array<EpdFontData, sizeof...(I)> makeAllData(std::index_sequence<I...>) {
  return {makeData(I)...};
}
constexpr auto DATA = makeAllData(std::make_index_sequence<FACE_COUNT>());

template <size_t... I>
constexpr std::array<EpdFont, sizeof...(I)> makeFonts(std::index_sequence<I...>) {
  return {EpdFont(&DATA[I])...};
}
constexpr auto FONTS = makeFonts(std::make_index_sequence<FACE_COUNT>());

// Gray menu text at 1.5 times the size, for a board with a UI scale. Its cache keys are those of the
// black and white menu fonts, which such a board does not use.
constexpr UiSize SCALED_UI_SIZES[UI_FACE_COUNT] = {{{25, 30, 24, -7}, noto::Style::Regular, nullptr},
                                                   {{31, 38, 30, -9}, noto::Style::Regular, nullptr},
                                                   {{31, 38, 30, -9}, noto::Style::Bold, nullptr},
                                                   {{38, 45, 36, -10}, noto::Style::Regular, nullptr},
                                                   {{38, 45, 36, -10}, noto::Style::Bold, nullptr}};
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

template <size_t... I>
constexpr std::array<EpdFontData, sizeof...(I)> makeAllScaledUiData(std::index_sequence<I...>) {
  return {makeScaledUiData(I)...};
}
constexpr auto SCALED_UI_DATA = makeAllScaledUiData(std::make_index_sequence<FAMILY_COUNT * UI_FACE_COUNT>());

template <size_t... I>
constexpr std::array<EpdFont, sizeof...(I)> makeScaledUiFonts(std::index_sequence<I...>) {
  return {EpdFont(&SCALED_UI_DATA[I])...};
}
constexpr auto SCALED_UI_FONTS = makeScaledUiFonts(std::make_index_sequence<FAMILY_COUNT * UI_FACE_COUNT>());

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
  const auto* fonts = &FONTS[serif && HAS_SERIF ? UI_SERIF_FIRST : UI_FIRST];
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
uint8_t* canvas() {
  static uint8_t bytes[CANVAS_BYTES];
  return bytes;
}
freeink::inktype::Workspace* raster() { return scratch ? scratch->raster() : nullptr; }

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
  onPage = false;
  keepCache(cache && cache->usedOnPage && cache->keep);
}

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
    if (face.font.isReady(glyph->dataOffset) || [&] {
          const auto key = Cache::keyOf(face, glyph->dataOffset);
          return cache->holds(cache->find(key), key);
        }())
      continue;
    if (glyph->dataLength > remaining) {
      cache->clear();
      return;
    }
    remaining -= glyph->dataLength;
  }
}

unsigned hanForm(const unsigned defaultForm) { return hasLanguage ? unsigned(hanRegion) : defaultForm; }

void setLanguage(const std::string_view language) {
  hasLanguage = !language.empty();
  hanRegion = noto::han::region(language);
#if FREEINK_NOTO_CJK
  const auto end = language.find_first_of("-_");
  const auto primary = language.substr(0, end);
  cjkPunctuation = false;
  for (const std::string_view tag : {"ja", "zh", "cmn", "yue"}) cjkPunctuation |= noto::han::same(primary, tag);
#endif
}

}  // namespace builtinFonts
