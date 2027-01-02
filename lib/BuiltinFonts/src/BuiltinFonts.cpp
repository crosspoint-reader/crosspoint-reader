#include "BuiltinFonts.h"

#include <BookPunctuation.h>
#include <EpdFont.h>
#include <Utf8.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <new>
#include <optional>

#include "DrawnLetters.h"
#include "InkFont.h"
#include "ScriptLayout.h"

namespace builtinFonts {
namespace {
constexpr unsigned SIZE_COUNT = MAX_POINT_SIZE - MIN_POINT_SIZE + 1;
constexpr unsigned UI_COUNT = 5;
constexpr unsigned PER_FAMILY = 4 * SIZE_COUNT + 2 * UI_COUNT;
constexpr EpdUnicodeInterval INTERVAL{0, 0x10ffff, 0};
constexpr EpdLigaturePair LIGATURES[] = {
    {(uint32_t('f') << 16) | 'f', 0xfb00}, {(uint32_t('f') << 16) | 'i', 0xfb01}, {(uint32_t('f') << 16) | 'l', 0xfb02},
    {(0xfb00u << 16) | 'i', 0xfb03},       {(0xfb00u << 16) | 'l', 0xfb04},
};
// The widest Myanmar forms need 2,419 bytes at the largest book size.
constexpr size_t CANVAS_BYTES = 2432;

struct Size {
  uint8_t pixels, advance, ascender;
  int8_t descender;
};

constexpr Size SIZES[] = {{17, 23, 19, -5},  {19, 26, 21, -6},  {21, 29, 23, -7},  {23, 31, 25, -7},
                          {25, 34, 27, -8},  {27, 37, 29, -8},  {29, 40, 32, -9},  {31, 42, 34, -10},
                          {33, 45, 36, -10}, {35, 48, 38, -11}, {38, 51, 41, -11}, {40, 54, 43, -12},
                          {42, 57, 45, -13}, {44, 60, 48, -13}, {46, 63, 50, -14}, {17, 20, 16, -5},
                          {21, 25, 20, -6},  {25, 30, 24, -7},  {31, 38, 30, -9},  {38, 45, 36, -10}};
static_assert(std::size(SIZES) == SIZE_COUNT + UI_COUNT && std::size(SIZES) <= 32);

uint8_t region = FIN_DEFAULT;
DrawnLetters letters;
uint8_t canvas[CANVAS_BYTES];
bool retain = false;
bool reading = false;

bool fullWidth(uint32_t cp) {
  if (bookPunctuation::style == bookPunctuation::Style::Latin) return false;
  if (cp - 0x2014u < 2 || cp - 0x2025u < 2) return true;
  return bookPunctuation::style == bookPunctuation::Style::Chinese && (cp - 0x2018u < 2 || cp - 0x201cu < 2);
}

// The top 12 bits of a cache key identify family (5), size (5) and style (2).
// Only card faces have to store a pointer to a mapped font.
constexpr FaceId faceId(unsigned family, unsigned size, unsigned style) {
  return {static_cast<uint16_t>((family << 7) | (size << 2) | style)};
}

struct Face {
  FinFace font;
  uint32_t prefix;
  unsigned estimatedBytes() const { return font.pixels * font.pixels / 5; }
};

Face resolve(void* context) {
  const auto& id = *static_cast<const FaceId*>(context);
  const uint8_t family = id.value >> 7;
  const unsigned size = (id.value >> 2) & 31;
  const auto flags = static_cast<uint8_t>((id.value & 3) | (size >= SIZE_COUNT ? FIN_MONO : 0));
  const FinPack* pack = nullptr;
  if (family >= FIN_FAMILY_COUNT) pack = static_cast<const CardFace&>(id).pack;
  const uint8_t base = pack ? static_cast<uint8_t>(FIN_NOTO_SANS) : family;
  return {{base, SIZES[size].pixels, flags, FIN_DEFAULT, pack}, uint32_t(id.value) << 20};
}

uint32_t cacheKey(const Face& face, uint32_t cp) {
  if (cp >= 0x100000) return 0;
  if (region && cp - 0x4e00u < 20992) cp += (7u + region) << 16;
  if (fullWidth(cp)) cp += 0xc0000;
  return face.prefix | cp;
}

FinFace regionalFace(const Face& face) {
  auto font = face.font;
  font.region = region;
  return font;
}

// Packed atomically so layout never observes a width belonging to a different key.
// The slot supplies the low eight scalar bits. The face ID distinguishes menu and book widths.
std::atomic<uint32_t> widths[256]{};
int units(const Face& face, uint32_t cp) {
  if (cp >= 0x4000) return fin_advance(face.font, bookPunctuation::source(cp));
  if (fullWidth(cp)) return 1000;
  const uint32_t key = (face.prefix >> 12) | (cp >> 8);
  auto& slot = widths[cp % std::size(widths)];
  const uint32_t saved = slot.load(std::memory_order_relaxed);
  if (saved && (saved >> 11) == key) return saved & 2047;
  const int value = fin_advance(face.font, cp);
  if (value >= 0 && value < 2048) slot.store(key << 11 | unsigned(value), std::memory_order_relaxed);
  return value;
}

uint16_t advance(void* context, unsigned cp) {
  const auto face = resolve(context);
  // Counters in menus use tabular figures. Book text keeps the original spacing.
  const int em = units(face, (face.font.flags & FIN_MONO) && cp - '0' < 10 ? '0' : cp);
  if (em < 0) return 0xffff;
  return static_cast<uint16_t>((em * face.font.pixels * 16 + 500) / 1000);
}

bool covers(void* context, unsigned cp) {
  cp = bookPunctuation::source(cp);
  const auto f = resolve(context).font;
  return f.pack ? fin_face_covers(f, cp) : fin_covers(cp);
}

struct Saved {
  uint8_t width, height;
  int16_t left, top;
  uint16_t advance;

  static const Saved* find(uint32_t key) { return key ? reinterpret_cast<const Saved*>(letters.find(key)) : nullptr; }
  EpdGlyph metrics(unsigned cp) const {
    return {width, height, static_cast<uint16_t>(advance & 0x7FFF),
            left,  top,    static_cast<uint16_t>((width * height + 3) / 4),
            cp};
  }
  const uint8_t* pixels() const {
    const auto* ptr = reinterpret_cast<const uint8_t*>(this + 1);
    if (!(advance & 0x8000)) return ptr;
    const unsigned size = (width * height + 3) / 4;
    for (unsigned i = 0; i < size; i += 8) {
      const unsigned mask = *ptr++;
      for (unsigned j = 0; j < 8 && i + j < size; ++j) canvas[i + j] = (mask >> j) & 1 ? *ptr++ : 0;
    }
    return canvas;
  }
};

void keep(uint32_t key, const EpdGlyph& glyph) {
  unsigned count = glyph.dataLength;
  unsigned cost = (count + 7) / 8;
  for (unsigned i = 0; i < count; ++i) cost += canvas[i] != 0;
  bool pack = cost < count;
  auto* ptr = letters.reserve(key, sizeof(Saved) + (pack ? cost : count));
  if (!ptr) return;
  new (ptr) Saved{glyph.width, glyph.height, glyph.left, glyph.top,
                  static_cast<uint16_t>(glyph.advanceX | (pack ? 0x8000 : 0))};
  ptr += sizeof(Saved);
  if (!pack) {
    memcpy(ptr, canvas, count);
    return;
  }
  for (unsigned i = 0; i < count; i += 8) {
    auto* mask = ptr++;
    *mask = 0;
    for (unsigned j = 0; j < 8 && i + j < count; ++j) {
      if (canvas[i + j]) {
        *mask |= 1 << j;
        *ptr++ = canvas[i + j];
      }
    }
  }
}

void metrics(void* context, unsigned cp, EpdGlyph& out) {
  const auto face = resolve(context);
  if (const auto* cached = Saved::find(cacheKey(face, cp))) {
    out = cached->metrics(cp);
    return;
  }
  const auto font = regionalFace(face);
  auto width = advance(context, cp);
  FinBounds box{};
  if (width == 0xffff || !fin_bounds(font, bookPunctuation::source(cp), &box) || box.width > 255 || box.height > 255 ||
      (unsigned(box.width) * box.height + 3) / 4 > CANVAS_BYTES) {
    if (font.pack) InkFont::reportDamage();
    cp = 0xfffd;
    width = advance(context, cp);
    if (!fin_bounds(font, cp, &box)) box = {};
  }
  out = {static_cast<uint8_t>(box.width),
         static_cast<uint8_t>(box.height),
         width,
         box.left,
         static_cast<int16_t>(-box.top),
         static_cast<uint16_t>((box.width * box.height + 3) / 4),
         cp};
  if ((font.flags & FIN_MONO) && cp - '0' < 10) out.left += (units(face, '0') - units(face, cp)) * font.pixels / 2000;
  if (!fullWidth(cp)) return;
  if (cp - 0x2014u < 2) {
    // Two adjoining East Asian dashes must meet without a gap.
    out.width = font.pixels;
    out.height = std::max(1, (font.pixels * ((font.flags & FIN_BOLD) ? 8 : 5) + 50) / 100);
    out.dataLength = (out.width * out.height + 3) / 4;
    out.left = 0;
    out.top = (font.pixels * 3 / 4 + out.height) / 2;
    return;
  }
  const int space = font.pixels - box.width;
  if (cp - 0x2025u < 2) {
    out.left = space / 2;
    out.top = (font.pixels * 3 / 4 + box.height) / 2;
  } else {
    out.left = (cp & 1) ? 0 : space;
  }
}

const uint8_t* bitmap(void* context, const EpdGlyph* glyph) {
  if (!glyph || !glyph->dataLength || glyph->dataLength > sizeof(canvas)) return nullptr;
  const auto face = resolve(context);
  const auto key = cacheKey(face, glyph->dataOffset);
  if (const auto* cached = Saved::find(key)) return cached->pixels();
  if (glyph->dataOffset - 0x2014u < 2 && fullWidth(glyph->dataOffset)) {
    memset(canvas, 255, glyph->dataLength);
    const unsigned tail = glyph->width * glyph->height % 4;
    if (tail) canvas[glyph->dataLength - 1] <<= 2 * (4 - tail);
  } else if (fin_draw(regionalFace(face), bookPunctuation::source(glyph->dataOffset), canvas, sizeof(canvas)) !=
             glyph->dataLength) {
    if (face.font.pack) InkFont::reportDamage();
    return nullptr;
  }
  if (retain && key) keep(key, *glyph);
  return canvas;
}

void prewarm(void* context, const char* text) {
  const auto face = resolve(context);
  const auto* cur = reinterpret_cast<const uint8_t*>(text);
  const unsigned estimate = face.estimatedBytes();
  while (const auto cp = utf8NextCodepoint(&cur)) {
    if (InkFont::cancelled()) break;
    if (letters.find(cacheKey(face, cp))) {
      letters.hit();
      continue;
    }
    if (!letters.hasRoom(estimate) || !covers(context, cp)) continue;
    EpdGlyph glyph{};
    metrics(context, cp, glyph);
    bitmap(context, &glyph);
  }
}

bool shape(void* context, const char* text, std::string* out) {
  return scriptLayout::shape(resolve(context).font.pixels, text, *out);
}

std::optional<int8_t> kerning(void* context, uint32_t left, uint32_t right) {
  if (fullWidth(left) || fullWidth(right)) return 0;
  const auto font = resolve(context).font;
  if ((font.flags & FIN_MONO) && left - '0' < 10 && right - '0' < 10) return 0;
  int value = fin_kern(font, bookPunctuation::source(left), bookPunctuation::source(right)) * font.pixels * 16;
  return static_cast<int8_t>(std::clamp((value + (value < 0 ? -500 : 500)) / 1000, -128, 127));
}

bool allowsLigature(void* context, uint32_t replacement) { return fin_ligature(resolve(context).font, replacement); }

constexpr EpdFontData fontData(const FaceId& face, unsigned size) {
  EpdFontData data{};
  data.intervals = &INTERVAL;
  data.intervalCount = 1;
  data.advanceY = SIZES[size].advance;
  if ((face.value >> 7) < FIN_FAMILY_COUNT) {
    data.ligaturePairs = LIGATURES;
    data.allowsLigature = allowsLigature;
    data.ligaturePairCount = std::size(LIGATURES);
  }
  data.ascender = SIZES[size].ascender;
  data.descender = SIZES[size].descender;
  data.is2Bit = true;
  data.glyphMissCtx = const_cast<FaceId*>(&face);
  data.vectorBitmapHandler = bitmap;
  data.kernHandler = kerning;
  data.shapeHandler = shape;
  data.metricsHandler = metrics;
  data.drawnHandler = covers;
  data.advanceHandler = advance;
  data.prewarmHandler = prewarm;
  return data;
}

constexpr unsigned sizeSlot(unsigned index) {
  index %= PER_FAMILY;
  return index < 4 * SIZE_COUNT ? index / 4 : SIZE_COUNT + (index - 4 * SIZE_COUNT) / 2;
}

// A consumer holding only the size descriptor sees the default regular face.
constexpr auto DEFAULT_IDS = [] {
  std::array<FaceId, std::size(SIZES)> ids{};
  for (unsigned i = 0; i < ids.size(); ++i) ids[i] = faceId(FIN_NOTO_SANS, i, 0);
  return ids;
}();
constexpr auto DATA = [] {
  std::array<EpdFontData, std::size(SIZES)> a{};
  for (unsigned i = 0; i < a.size(); ++i) a[i] = fontData(DEFAULT_IDS[i], i);
  return a;
}();

constexpr EpdFont fontAt(unsigned index) {
  const unsigned size = sizeSlot(index);
  const unsigned style = index % PER_FAMILY % (size < SIZE_COUNT ? 4 : 2);
  return EpdFont(&DATA[size], faceId(index / PER_FAMILY, size, style));
}

template <size_t... I>
constexpr auto makeFonts(std::index_sequence<I...>) {
  return std::array<EpdFont, sizeof...(I)>{fontAt(I)...};
}
constexpr auto FONTS = makeFonts(std::make_index_sequence<FIN_FAMILY_COUNT * PER_FAMILY>{});

constexpr unsigned menuSlot(uint8_t pt) {
  constexpr uint8_t points[] = {8, 10, 12, 15, 18};
  static_assert(std::size(points) == UI_COUNT);
  for (unsigned i = 0; i < UI_COUNT; ++i)
    if (pt == points[i]) return SIZE_COUNT + i;
  return SIZE_COUNT + 2;
}

const EpdFont* first(uint8_t family, unsigned offset) {
  if (family >= FIN_FAMILY_COUNT) family = FIN_NOTO_SANS;
  return &FONTS[family * PER_FAMILY + offset];
}

bool same(std::string_view text, std::string_view name) {
  if (text.size() != name.size()) return false;
  for (size_t i = 0; i < text.size(); ++i)
    if ((text[i] | 32) != name[i]) return false;
  return true;
}
}  // namespace

bool begin() { return fin_open(); }

EpdFontFamily readerFamily(uint8_t family, uint8_t pt) {
  pt = std::clamp(pt, MIN_POINT_SIZE, MAX_POINT_SIZE);
  const auto* font = first(family, (pt - MIN_POINT_SIZE) * 4);
  return EpdFontFamily(pt, font, font + 1, font + 2, font + 3);
}

EpdFontFamily uiFamily(uint8_t family, uint8_t pt) {
  const auto* font = first(family, 4 * SIZE_COUNT + 2 * (menuSlot(pt) - SIZE_COUNT));
  return EpdFontFamily(pt, font, font + 1);
}

void cardFace(CardFace& face, EpdFontData& data, const FinPack& pack, uint8_t slot, uint8_t points, uint8_t style,
              Use use) {
  const unsigned size = use == Use::Menu ? menuSlot(points) : points - MIN_POINT_SIZE;
  face = {faceId(FIN_FAMILY_COUNT + slot, size, style), &pack};
  data = fontData(face, size);
}

void beginPage() { retain = true; }

void endPage() {
  retain = false;
  if (!reading) letters.clear();
}

void enterPage() {
  reading = true;
  letters.nextPage();
  beginPage();
}

void PageEstimate::add(const EpdFont* font, uint32_t cp) {
  if (!font || !isNeural(font->data)) return;
  const auto face = resolve(font->context());
  if (letters.find(cacheKey(face, cp))) {
    ++hits_;
  } else {
    ++misses_;
    bytes_ += face.estimatedBytes();
  }
}

void PageEstimate::prepare() const { letters.prepare(hits_, misses_, bytes_); }

bool warmedPage() { return letters.warmed(); }

void leavePage() {
  reading = retain = false;
  if (!letters.hasRoom(0)) letters.clear();
}

void releaseLetters() {
  letters.clear();
  for (auto& saved : widths) saved.store(0, std::memory_order_relaxed);
}

void setLanguage(std::string_view language) {
  auto pos = language.find_first_of("-_");
  const auto primary = language.substr(0, pos);
  region = FIN_DEFAULT;
  bookPunctuation::style = bookPunctuation::Style::Latin;
  if (same(primary, "ja") || same(primary, "jpn")) {
    region = FIN_JAPANESE;
    bookPunctuation::style = bookPunctuation::Style::Japanese;
  } else if (same(primary, "ko")) {
    region = FIN_KOREAN;
  } else if (same(primary, "zh") || same(primary, "cmn") || same(primary, "yue")) {
    bookPunctuation::style = bookPunctuation::Style::Chinese;
    if (same(primary, "yue")) region = FIN_HONG_KONG;
    while (pos != std::string_view::npos) {
      language.remove_prefix(pos + 1);
      pos = language.find_first_of("-_");
      const auto tag = language.substr(0, pos);
      if (same(tag, "hk") || same(tag, "mo"))
        region = FIN_HONG_KONG;
      else if (same(tag, "hant") || same(tag, "tw"))
        region = FIN_TRADITIONAL;
      else if (same(tag, "hans") || same(tag, "cn") || same(tag, "sg"))
        region = FIN_DEFAULT;
    }
  }
}

bool usesChinesePunctuation() { return bookPunctuation::style == bookPunctuation::Style::Chinese; }
}  // namespace builtinFonts
