// JBIG2 (ITU-T T.88) as PDF embeds it: arithmetic-coded generic, refinement and text regions with symbol
// dictionaries. Huffman coding and halftones are not supported.

#include "Bilevel.h"

namespace pdf {

namespace {
constexpr int64_t MAX_BITMAP_BYTES = 5 * 1024 * 1024;
}

Bitmap createBitmap(int width, int height) {
  Bitmap bitmap;
  const int64_t stride = (int64_t{width} + 7) / 8;
  if (width <= 0 || height <= 0 || stride * height > MAX_BITMAP_BYTES) cpm::fail(CPM_NO_MEMORY, "bitmap size");
  bitmap.width = width;
  bitmap.height = height;
  bitmap.stride = stride;
  bitmap.data = static_cast<uint8_t*>(calloc(height, stride));
  return bitmap;
}

void releaseBitmap(Bitmap& bitmap) {
  free(bitmap.data);
  bitmap = {};
}

namespace {

using cpm::Vec;

struct ArithmeticState {
  uint16_t estimate;
  uint8_t nextMps;
  uint8_t nextLps;  // the top bit switches the likely symbol
};
constexpr ArithmeticState STATES[47] = {
    {0x5601, 1, 1 | 128}, {0x3401, 2, 6},       {0x1801, 3, 9},   {0x0AC1, 4, 12},  {0x0521, 5, 29},
    {0x0221, 38, 33},     {0x5601, 7, 6 | 128}, {0x5401, 8, 14},  {0x4801, 9, 14},  {0x3801, 10, 14},
    {0x3001, 11, 17},     {0x2401, 12, 18},     {0x1C01, 13, 20}, {0x1601, 29, 21}, {0x5601, 15, 14 | 128},
    {0x5401, 16, 14},     {0x5101, 17, 15},     {0x4801, 18, 16}, {0x3801, 19, 17}, {0x3401, 20, 18},
    {0x3001, 21, 19},     {0x2801, 22, 19},     {0x2401, 23, 20}, {0x2201, 24, 21}, {0x1C01, 25, 22},
    {0x1801, 26, 23},     {0x1601, 27, 24},     {0x1401, 28, 25}, {0x1201, 29, 26}, {0x1101, 30, 27},
    {0x0AC1, 31, 28},     {0x09C1, 32, 29},     {0x08A1, 33, 30}, {0x0521, 34, 31}, {0x0441, 35, 32},
    {0x02A1, 36, 33},     {0x0221, 37, 34},     {0x0141, 38, 35}, {0x0111, 39, 36}, {0x0085, 40, 37},
    {0x0049, 41, 38},     {0x0025, 42, 39},     {0x0015, 43, 40}, {0x0009, 44, 41}, {0x0005, 45, 42},
    {0x0001, 45, 43},     {0x5601, 46, 46}};

// A context holds a state number and, in the top bit, the likely symbol.
using Context = uint8_t;

class Arithmetic {
 public:
  Arithmetic(const uint8_t* data, size_t bytes) : at(data), end(data + bytes) {
    code = static_cast<uint32_t>(at < end ? *at : 0xFF) << 16;
    readByte();
    code <<= 7;
    count -= 7;
    interval = 0x8000;
  }

  int bit(Context& context) {
    const ArithmeticState& state = STATES[context & 0x7F];
    const uint32_t estimate = state.estimate;
    int likely = context >> 7;
    interval -= estimate;
    if (code >> 16 >= estimate) {
      code -= estimate << 16;
      if (interval & 0x8000) return likely;
      if (interval < estimate) {
        likely = lessLikely(context, state, likely);
      } else {
        context = likely << 7 | state.nextMps;
      }
    } else {
      if (interval < estimate) {
        context = likely << 7 | state.nextMps;
      } else {
        likely = lessLikely(context, state, likely);
      }
      interval = estimate;
    }
    do {
      if (!count) readByte();
      interval <<= 1;
      code <<= 1;
      --count;
    } while (!(interval & 0x8000));
    return likely;
  }

  // The decoder never stops by itself. This long after the end of the data, a count in the file must be wrong.
  bool exhausted() const { return overrun > 64; }

 private:
  static int lessLikely(Context& context, const ArithmeticState& state, int likely) {
    const int next = state.nextLps & 128 ? !likely : likely;
    context = next << 7 | (state.nextLps & 0x7F);
    return !likely;
  }
  void readByte() {
    const uint8_t current = at < end ? *at : 0xFF;
    const uint8_t following = at + 1 < end ? at[1] : 0xFF;
    if (current == 0xFF && following > 0x8F) {
      code += 0xFF00;
      count = 8;
      ++overrun;
      return;
    }
    ++at;
    code += current == 0xFF ? following << 9 : following << 8;
    count = current == 0xFF ? 7 : 8;
  }

  const uint8_t* at;
  const uint8_t* end;
  uint32_t code;
  uint32_t interval;
  int count = 0;
  uint32_t overrun = 0;
};

constexpr int OUT_OF_BAND = INT32_MIN;

struct IntegerContexts {
  Context states[512];
};

int readInteger(Arithmetic& decoder, IntegerContexts& contexts) {
  uint32_t previous = 1;
  const auto bit = [&] {
    const int value = decoder.bit(contexts.states[previous]);
    previous = previous < 256 ? previous << 1 | value : ((previous << 1 | value) & 511) | 256;
    return value;
  };
  static constexpr struct {
    int bits;
    int base;
  } RANGES[] = {{2, 0}, {4, 4}, {6, 20}, {8, 84}, {12, 340}, {32, 4436}};
  const int negative = bit();
  int range = 0;
  while (range < 5 && bit()) ++range;
  uint32_t value = 0;
  for (int i = 0; i < RANGES[range].bits; i++) value = value << 1 | bit();
  value += RANGES[range].base;
  if (value > INT32_MAX / 2) cpm::fail(CPM_DAMAGED, "bad JBIG2 number");
  if (negative) return value ? -static_cast<int>(value) : OUT_OF_BAND;
  return value;
}

enum Operation { OR, AND, XOR, XNOR, REPLACE };

void combine(uint8_t& target, uint8_t value, uint8_t mask, int operation) {
  switch (operation) {
    case AND:
      target &= value | ~mask;
      break;
    case XOR:
      target ^= value & mask;
      break;
    case XNOR:
      target = (target & ~mask) | (~(target ^ value) & mask);
      break;
    case REPLACE:
      target = (target & ~mask) | (value & mask);
      break;
    default:
      target |= value & mask;
  }
}

void drawBitmap(Bitmap& target, const Bitmap& source, int x, int y, int operation) {
  const int left = x < 0 ? 0 : x;
  const int right = x + source.width > target.width ? target.width : x + source.width;
  if (left >= right) return;
  const int shift = x & 7;
  for (int sy = y < 0 ? -y : 0; sy < source.height && y + sy < target.height; sy++) {
    const uint8_t* from = source.row(sy);
    uint8_t* to = target.row(y + sy);
    for (int byte = left >> 3; byte <= (right - 1) >> 3; byte++) {
      const int index = byte - (x >> 3);  // of the source byte that ends in this target byte
      uint8_t value = index >= 0 && index < source.stride ? from[index] >> shift : 0;
      if (shift && index >= 1 && index - 1 < source.stride) value |= from[index - 1] << (8 - shift);
      uint8_t mask = 0xFF;
      if (byte == left >> 3) mask &= 0xFF >> (left & 7);
      if (byte == (right - 1) >> 3) mask &= 0xFF << (7 - ((right - 1) & 7));
      combine(to[byte], value, mask, operation);
    }
  }
}

struct GenericOptions {
  int layout = 0;  // GBTEMPLATE
  bool typical = false;
  int8_t adaptive[8] = {3, -1, -3, -1, 2, -2, -2, -2};
};

// Decodes a generic region straight into `target`, so a full page needs no second bitmap.
void decodeGeneric(Arithmetic& decoder, Context* contexts, const GenericOptions& options, int width, int height,
                   Bitmap& target, int targetX, int targetY, int operation) {
  static constexpr struct {
    int8_t dx, dy;
  } PIXELS[4][16] = {// From bit 0. An entry with dy = 1 is the next adaptive pixel.
                     {{-1, 0},
                      {-2, 0},
                      {-3, 0},
                      {-4, 0},
                      {0, 1},
                      {2, -1},
                      {1, -1},
                      {0, -1},
                      {-1, -1},
                      {-2, -1},
                      {0, 1},
                      {0, 1},
                      {1, -2},
                      {0, -2},
                      {-1, -2},
                      {0, 1}},
                     {{-1, 0},
                      {-2, 0},
                      {-3, 0},
                      {0, 1},
                      {2, -1},
                      {1, -1},
                      {0, -1},
                      {-1, -1},
                      {-2, -1},
                      {2, -2},
                      {1, -2},
                      {0, -2},
                      {-1, -2}},
                     {{-1, 0}, {-2, 0}, {0, 1}, {1, -1}, {0, -1}, {-1, -1}, {-2, -1}, {1, -2}, {0, -2}, {-1, -2}},
                     {{-1, 0}, {-2, 0}, {-3, 0}, {-4, 0}, {0, 1}, {1, -1}, {0, -1}, {-1, -1}, {-2, -1}, {-3, -1}}};
  static constexpr int PIXEL_COUNTS[4] = {16, 13, 10, 10};
  static constexpr uint16_t TYPICAL_CONTEXTS[4] = {0x9B25, 0x0795, 0x00E5, 0x0195};
  static constexpr int8_t NOMINAL[8] = {3, -1, -3, -1, 2, -2, -2, -2};
  constexpr int MARGIN = 128;

  int history = 3;
  for (int i = 0; i < (options.layout ? 1 : 4); i++) {
    if (options.adaptive[i * 2 + 1] > 0) cpm::fail(CPM_DAMAGED, "bad JBIG2 template");
    if (1 - options.adaptive[i * 2 + 1] > history) history = 1 - options.adaptive[i * 2 + 1];
  }
  const size_t rowBytes = static_cast<size_t>(width) + 2 * MARGIN;
  auto* rows = static_cast<uint8_t*>(calloc(history, rowBytes));
  const auto rowAt = [&](int y) { return rows + ((y + history) % history) * rowBytes + MARGIN; };
  const bool fast = options.layout == 0 && !memcmp(options.adaptive, NOMINAL, sizeof(NOMINAL));
  Bitmap packed;
  packed.width = width;
  packed.height = 1;
  packed.stride = (width + 7) / 8;
  packed.data = static_cast<uint8_t*>(malloc(packed.stride));

  bool repeated = false;
  for (int y = 0; y < height; y++) {
    cpm::poll();
    uint8_t* row = rowAt(y);
    if (options.typical) repeated ^= decoder.bit(contexts[TYPICAL_CONTEXTS[options.layout]]) != 0;
    if (repeated) {
      memcpy(row, rowAt(y - 1), width);
    } else if (fast) {
      const uint8_t* one = rowAt(y - 1);
      const uint8_t* two = rowAt(y - 2);
      uint32_t near = 0;
      uint32_t middle = one[0] << 2 | one[1] << 1 | one[2];
      uint32_t far = two[0] << 1 | two[1];
      for (int x = 0; x < width; x++) {
        middle = (middle << 1 | one[x + 3]) & 0x7F;
        far = (far << 1 | two[x + 2]) & 0x1F;
        const int value = decoder.bit(contexts[far << 11 | middle << 4 | near]);
        row[x] = value;
        near = (near << 1 | value) & 0xF;
      }
    } else {
      const uint8_t* source[16];
      const int count = PIXEL_COUNTS[options.layout];
      int adaptive = 0;
      for (int i = 0; i < count; i++) {
        int dx = PIXELS[options.layout][i].dx;
        int dy = PIXELS[options.layout][i].dy;
        if (dy == 1) {
          dx = options.adaptive[adaptive++];
          dy = options.adaptive[adaptive++];
        }
        source[i] = rowAt(y + dy) + dx;
      }
      memset(row, 0, width);
      for (int x = 0; x < width; x++) {
        uint32_t context = 0;
        for (int i = 0; i < count; i++) context |= source[i][x] << i;
        row[x] = decoder.bit(contexts[context]);
      }
    }
    if (y + targetY < 0 || y + targetY >= target.height) continue;
    memset(packed.data, 0, packed.stride);
    for (int x = 0; x < width; x++) packed.data[x >> 3] |= row[x] << (7 - (x & 7));
    drawBitmap(target, packed, targetX, targetY + y, operation);
  }
  free(packed.data);
  free(rows);
}

struct RefinementOptions {
  int layout = 0;  // GRTEMPLATE
  bool typical = false;
  int8_t adaptive[4] = {-1, -1, -1, -1};
};

void decodeRefinement(Arithmetic& decoder, Context* contexts, const RefinementOptions& options, Bitmap& out,
                      const Bitmap& reference, int dx, int dy) {
  bool predicted = false;
  for (int y = 0; y < out.height; y++) {
    cpm::poll();
    if (options.typical) predicted ^= decoder.bit(contexts[options.layout ? 0x080 : 0x100]) != 0;
    uint8_t* row = out.row(y);
    for (int x = 0; x < out.width; x++) {
      const int rx = x - dx;
      const int ry = y - dy;
      const auto ref = [&](int ox, int oy) { return reference.pixel(rx + ox, ry + oy); };
      int value;
      if (predicted) {
        const int middle = ref(0, 0);
        bool same = true;
        for (int i = 0; i < 9 && same; i++) same = ref(i % 3 - 1, i / 3 - 1) == middle;
        if (same) {
          row[x >> 3] |= middle << (7 - (x & 7));
          continue;
        }
      }
      if (options.layout) {
        const uint32_t context = out.pixel(x - 1, y) | out.pixel(x + 1, y - 1) << 1 | out.pixel(x, y - 1) << 2 |
                                 out.pixel(x - 1, y - 1) << 3 | ref(1, 1) << 4 | ref(0, 1) << 5 | ref(1, 0) << 6 |
                                 ref(0, 0) << 7 | ref(-1, 0) << 8 | ref(0, -1) << 9;
        value = decoder.bit(contexts[context]);
      } else {
        const uint32_t context = out.pixel(x - 1, y) | out.pixel(x + 1, y - 1) << 1 | out.pixel(x, y - 1) << 2 |
                                 out.pixel(x + options.adaptive[0], y + options.adaptive[1]) << 3 | ref(1, 1) << 4 |
                                 ref(0, 1) << 5 | ref(-1, 1) << 6 | ref(1, 0) << 7 | ref(0, 0) << 8 | ref(-1, 0) << 9 |
                                 ref(1, -1) << 10 | ref(0, -1) << 11 |
                                 ref(options.adaptive[2], options.adaptive[3]) << 12;
        value = decoder.bit(contexts[context]);
      }
      row[x >> 3] |= value << (7 - (x & 7));
    }
  }
}

struct TextOptions {
  bool refine = false;
  int logStrips = 0;
  int corner = 1;  // bottom left, top left, bottom right, top right
  bool transposed = false;
  int operation = OR;
  int offset = 0;
  uint32_t instances = 0;
  int codeBits = 0;
  RefinementOptions refinement;
};

struct TextContexts {
  IntegerContexts dt, fs, ds, it, ri, rdw, rdh, rdx, rdy;
  Context* id;  // 1 << codeBits
  Context refinement[1 << 13];
};

int readSymbolId(Arithmetic& decoder, TextContexts& contexts, int bits) {
  uint32_t previous = 1;
  for (int i = 0; i < bits; i++) previous = previous << 1 | decoder.bit(contexts.id[previous]);
  return previous - (1u << bits);
}

int bitsFor(uint32_t count) {
  int bits = 0;
  while (1u << bits < count) ++bits;
  return bits;
}

Bitmap refineSymbol(Arithmetic& decoder, TextContexts& contexts, const RefinementOptions& options, const Bitmap& symbol,
                    int width, int height, int dx, int dy) {
  Bitmap refined = createBitmap(width, height);
  decodeRefinement(decoder, contexts.refinement, options, refined, symbol, dx, dy);
  return refined;
}

void decodeText(Arithmetic& decoder, TextContexts& contexts, const TextOptions& options, const Vec<Bitmap>& symbols,
                Bitmap& target, int targetX, int targetY) {
  const int strips = 1 << options.logStrips;
  int strip = -readInteger(decoder, contexts.dt) * strips;
  int firstS = 0;
  for (uint32_t done = 0; done < options.instances && !decoder.exhausted();) {
    strip += readInteger(decoder, contexts.dt) * strips;
    firstS += readInteger(decoder, contexts.fs);
    int s = firstS;
    for (bool first = true;; first = false) {
      cpm::poll();
      if (!first) {
        const int step = readInteger(decoder, contexts.ds);
        if (step == OUT_OF_BAND) break;
        s += step + options.offset;
      }
      if (done >= options.instances || decoder.exhausted()) return;
      const int t = strip + (strips == 1 ? 0 : readInteger(decoder, contexts.it));
      const uint32_t id = readSymbolId(decoder, contexts, options.codeBits);
      if (id >= symbols.size) cpm::fail(CPM_DAMAGED, "bad JBIG2 symbol");
      Bitmap symbol = symbols[id];
      const bool refined = options.refine && readInteger(decoder, contexts.ri);
      if (refined) {
        const int dw = readInteger(decoder, contexts.rdw);
        const int dh = readInteger(decoder, contexts.rdh);
        const int dx = readInteger(decoder, contexts.rdx);
        const int dy = readInteger(decoder, contexts.rdy);
        symbol = refineSymbol(decoder, contexts, options.refinement, symbol, symbol.width + dw, symbol.height + dh,
                              (dw >> 1) + dx, (dh >> 1) + dy);
      }
      const bool right = options.corner >= 2;
      const bool bottom = options.corner == 0 || options.corner == 2;
      const int advance = (options.transposed ? symbol.height : symbol.width) - 1;
      const bool before = options.transposed ? bottom : right;
      if (before) s += advance;
      int x = options.transposed ? t : s;
      int y = options.transposed ? s : t;
      if (right) x -= symbol.width - 1;
      if (bottom) y -= symbol.height - 1;
      drawBitmap(target, symbol, targetX + x, targetY + y, options.operation);
      if (!before) s += advance;
      if (refined) releaseBitmap(symbol);
      ++done;
    }
  }
}

struct Dictionary {
  uint32_t segment;
  Vec<Bitmap> symbols;  // exported ones, owned by `Decoder::owned`
};

struct Segment {
  uint32_t number;
  int type;
  uint32_t references[64];
  uint32_t referenceCount;
  const uint8_t* data;
  size_t bytes;
};

struct Region {
  int width, height, x, y, operation;
};

class Decoder {
 public:
  explicit Decoder(Bitmap& page) : page(page) {}

  bool run(const uint8_t* at, size_t bytes) {
    const uint8_t* end = at + bytes;
    Segment segment;
    while (readSegment(at, end, segment)) {
      if (!decode(segment)) return false;
    }
    return true;
  }

  void release() {
    for (Bitmap& bitmap : owned) releaseBitmap(bitmap);
    for (Dictionary& dictionary : dictionaries) dictionary.symbols.release();
    owned.release();
    dictionaries.release();
  }

 private:
  static uint32_t number(const uint8_t* at, int bytes) {
    uint32_t value = 0;
    while (bytes--) value = value << 8 | *at++;
    return value;
  }

  static bool readSegment(const uint8_t*& at, const uint8_t* end, Segment& segment) {
    if (end - at < 11) return false;
    segment.number = number(at, 4);
    const int flags = at[4];
    segment.type = flags & 0x3F;
    at += 5;
    uint32_t count = *at >> 5;
    if (count == 7) {
      count = number(at, 4) & 0x1FFFFFFF;
      at += 4 + (count + 8) / 8;
    } else {
      ++at;
    }
    const int width = segment.number <= 256 ? 1 : segment.number <= 65536 ? 2 : 4;
    if (count > 64 || end - at < static_cast<ptrdiff_t>(count * width + 8)) return false;
    segment.referenceCount = count;
    for (uint32_t i = 0; i < count; i++, at += width) segment.references[i] = number(at, width);
    at += flags & 0x40 ? 4 : 1;
    if (end - at < 4) return false;
    segment.bytes = number(at, 4);
    at += 4;
    if (segment.bytes > static_cast<size_t>(end - at)) segment.bytes = end - at;
    segment.data = at;
    at += segment.bytes;
    return true;
  }

  bool readRegion(const Segment& segment, Region& region) const {
    if (segment.bytes < 18) return false;
    const uint8_t* at = segment.data;
    region = {static_cast<int>(number(at, 4)), static_cast<int>(number(at + 4, 4)), static_cast<int>(number(at + 8, 4)),
              static_cast<int>(number(at + 12, 4)), at[16] & 7};
    constexpr int LIMIT = 1 << 16;
    return region.width > 0 && region.width < LIMIT && region.height > 0 && region.height < LIMIT &&
           abs(region.x) < LIMIT && abs(region.y) < LIMIT;
  }

  bool decode(const Segment& segment) {
    switch (segment.type) {
      case 0:
        return symbolDictionary(segment);
      case 4:
      case 6:
      case 7:
        return drawn(textRegion(segment));
      case 36:
      case 38:
      case 39:
        return drawn(genericRegion(segment));
      case 40:
      case 42:
      case 43:
        return drawn(refinementRegion(segment));
      case 48:
        if (segment.bytes >= 17 && (segment.data[16] & 4)) {
          memset(page.data, 0xFF, page.stride * page.height);
          blankPage = false;
        }
        return true;
      case 16:
      case 20:
      case 22:
      case 23:
      case 53:
        cpm::logf("JBIG2 segment type %d is not supported", segment.type);
        return false;
      default:
        return true;
    }
  }

  // Such a region needs no bitmap of its own. A scan is several megabytes, too much to hold twice.
  bool fillsBlankPage(const Region& region) const {
    return blankPage && !region.x && !region.y && region.width == page.width && region.height == page.height &&
           (region.operation == OR || region.operation == XOR || region.operation == REPLACE);
  }
  bool drawn(bool result) {
    blankPage = false;
    return result;
  }

  static const uint8_t* readAdaptive(const uint8_t* at, int8_t* out, int count) {
    for (int i = 0; i < count; i++) out[i] = static_cast<int8_t>(at[i]);
    return at + count;
  }

  bool genericRegion(const Segment& segment) {
    Region region;
    if (!readRegion(segment, region) || segment.bytes < 26) return false;
    const uint8_t* at = segment.data + 17;
    const int flags = *at++;
    if (flags & 1) {
      FaxOptions fax;
      fax.k = -1;
      OpenedStream data = openMemory(at, segment.data + segment.bytes - at, nullptr, 0);
      if (fillsBlankPage(region)) {
        decodeFax(data.data, fax, page);
        return true;
      }
      Bitmap bitmap = createBitmap(region.width, region.height);
      decodeFax(data.data, fax, bitmap);
      drawBitmap(page, bitmap, region.x, region.y, region.operation);
      releaseBitmap(bitmap);
      return true;
    }
    GenericOptions options;
    options.layout = flags >> 1 & 3;
    options.typical = flags & 8;
    at = readAdaptive(at, options.adaptive, options.layout ? 2 : 8);
    Arithmetic decoder(at, segment.data + segment.bytes - at);
    auto* contexts = static_cast<Context*>(calloc(1 << 16, sizeof(Context)));
    decodeGeneric(decoder, contexts, options, region.width, region.height, page, region.x, region.y, region.operation);
    free(contexts);
    return true;
  }

  bool refinementRegion(const Segment& segment) {
    Region region;
    if (!readRegion(segment, region) || segment.bytes < 23 || segment.referenceCount) return false;
    const uint8_t* at = segment.data + 17;
    RefinementOptions options;
    options.layout = *at & 1;
    options.typical = *at++ & 2;
    if (!options.layout) at = readAdaptive(at, options.adaptive, 4);
    Arithmetic decoder(at, segment.data + segment.bytes - at);
    auto* contexts = static_cast<Context*>(calloc(1 << 13, sizeof(Context)));
    Bitmap refined = createBitmap(region.width, region.height);
    decodeRefinement(decoder, contexts, options, refined, page, -region.x, -region.y);
    drawBitmap(page, refined, region.x, region.y, REPLACE);
    releaseBitmap(refined);
    free(contexts);
    return true;
  }

  void collectSymbols(const Segment& segment, Vec<Bitmap>& symbols) const {
    for (uint32_t i = 0; i < segment.referenceCount; i++) {
      for (const Dictionary& dictionary : dictionaries) {
        if (dictionary.segment == segment.references[i]) {
          symbols.append(dictionary.symbols.data, dictionary.symbols.size);
        }
      }
    }
  }

  static TextContexts* createTextContexts(int codeBits) {
    auto* contexts = static_cast<TextContexts*>(calloc(1, sizeof(TextContexts)));
    contexts->id = static_cast<Context*>(calloc(size_t{1} << codeBits, sizeof(Context)));
    return contexts;
  }
  static void releaseTextContexts(TextContexts* contexts) {
    free(contexts->id);
    free(contexts);
  }

  bool textRegion(const Segment& segment) {
    Region region;
    if (!readRegion(segment, region) || segment.bytes < 23) return false;
    const uint8_t* at = segment.data + 17;
    const uint32_t flags = number(at, 2);
    at += 2;
    if (flags & 1) {
      cpm::logf("JBIG2 Huffman coding is not supported");
      return false;
    }
    TextOptions options;
    options.refine = flags & 2;
    options.logStrips = flags >> 2 & 3;
    options.corner = flags >> 4 & 3;
    options.transposed = flags & 0x40;
    options.operation = flags >> 7 & 3;
    options.offset = flags >> 10 & 31;
    if (options.offset > 15) options.offset -= 32;
    options.refinement.layout = flags >> 15 & 1;
    if (options.refine && !options.refinement.layout) at = readAdaptive(at, options.refinement.adaptive, 4);
    if (segment.data + segment.bytes - at < 5) return false;
    options.instances = number(at, 4);
    at += 4;
    Vec<Bitmap> symbols;
    collectSymbols(segment, symbols);
    options.codeBits = bitsFor(symbols.size);
    Arithmetic decoder(at, segment.data + segment.bytes - at);
    TextContexts* contexts = createTextContexts(options.codeBits);
    const bool whiteStart = !(flags & 0x200);
    if (whiteStart && ((options.operation == OR && region.operation == OR) || fillsBlankPage(region))) {
      decodeText(decoder, *contexts, options, symbols, page, region.x, region.y);
    } else {
      Bitmap bitmap = createBitmap(region.width, region.height);
      if (!whiteStart) memset(bitmap.data, 0xFF, bitmap.stride * bitmap.height);
      decodeText(decoder, *contexts, options, symbols, bitmap, 0, 0);
      drawBitmap(page, bitmap, region.x, region.y, region.operation);
      releaseBitmap(bitmap);
    }
    releaseTextContexts(contexts);
    symbols.release();
    return true;
  }

  bool symbolDictionary(const Segment& segment) {
    if (segment.bytes < 12) return false;
    const uint8_t* at = segment.data;
    const uint8_t* end = at + segment.bytes;
    const uint32_t flags = number(at, 2);
    at += 2;
    if (flags & 0x101) {
      cpm::logf("JBIG2 dictionary flags %lx are not supported", static_cast<unsigned long>(flags));
      return false;
    }
    const bool aggregate = flags & 2;
    GenericOptions generic;
    generic.layout = flags >> 10 & 3;
    TextOptions text;
    text.refine = true;
    text.refinement.layout = flags >> 12 & 1;
    const int adaptiveBytes = (generic.layout ? 2 : 8) + (aggregate && !text.refinement.layout ? 4 : 0);
    if (end - at < adaptiveBytes + 8) return false;
    at = readAdaptive(at, generic.adaptive, generic.layout ? 2 : 8);
    if (aggregate && !text.refinement.layout) at = readAdaptive(at, text.refinement.adaptive, 4);
    const uint32_t exported = number(at, 4);
    const uint32_t added = number(at + 4, 4);
    at += 8;
    if (exported > 1 << 16 || added > 1 << 16) return false;

    Vec<Bitmap> symbols;
    collectSymbols(segment, symbols);
    const uint32_t total = symbols.size + added;
    text.codeBits = bitsFor(total);
    Arithmetic decoder(at, end - at);
    struct Contexts {
      IntegerContexts dh, dw, ex, ai;
      Context generic[1 << 16];
    };
    auto* contexts = static_cast<Contexts*>(calloc(1, sizeof(Contexts)));
    TextContexts* textContexts = createTextContexts(text.codeBits);
    int height = 0;
    while (symbols.size < total) {
      if (decoder.exhausted()) cpm::fail(CPM_DAMAGED, "JBIG2 symbols are missing");
      cpm::poll();
      height += readInteger(decoder, contexts->dh);
      int width = 0;
      while (true) {
        const int step = readInteger(decoder, contexts->dw);
        if (step == OUT_OF_BAND) break;
        if (symbols.size >= total) cpm::fail(CPM_DAMAGED, "too many JBIG2 symbols");
        cpm::poll();
        width += step;
        Bitmap symbol;
        if (width > 0 && height > 0) symbol = createBitmap(width, height);
        if (!aggregate) {
          if (symbol.data) {
            decodeGeneric(decoder, contexts->generic, generic, width, height, symbol, 0, 0, REPLACE);
          }
        } else {
          const int instances = readInteger(decoder, contexts->ai);
          if (instances == 1) {
            const uint32_t id = readSymbolId(decoder, *textContexts, text.codeBits);
            const int dx = readInteger(decoder, textContexts->rdx);
            const int dy = readInteger(decoder, textContexts->rdy);
            if (id >= symbols.size) cpm::fail(CPM_DAMAGED, "bad JBIG2 symbol");
            decodeRefinement(decoder, textContexts->refinement, text.refinement, symbol, symbols[id], dx, dy);
          } else if (instances > 1) {
            text.instances = instances;
            decodeText(decoder, *textContexts, text, symbols, symbol, 0, 0);
          }
        }
        owned.push(symbol);
        symbols.push(symbol);
      }
    }
    Dictionary dictionary{};
    dictionary.segment = segment.number;
    bool used = false;
    for (uint32_t i = 0; i < total;) {
      const int run = readInteger(decoder, contexts->ex);
      if (decoder.exhausted()) cpm::fail(CPM_DAMAGED, "bad JBIG2 export");
      cpm::poll();
      if (run < 0 || static_cast<uint32_t>(run) > total - i) cpm::fail(CPM_DAMAGED, "bad JBIG2 export");
      if (used) dictionary.symbols.append(symbols.data + i, run);
      i += run;
      used = !used;
    }
    dictionaries.push(dictionary);
    releaseTextContexts(textContexts);
    free(contexts);
    symbols.release();
    return true;
  }

  Bitmap& page;
  bool blankPage = true;
  Vec<Bitmap> owned;
  Vec<Dictionary> dictionaries;
};

}  // namespace

bool decodeJbig2(const uint8_t* globals, size_t globalBytes, const uint8_t* data, size_t bytes, Bitmap& out) {
  Decoder decoder(out);
  const bool complete = (!globalBytes || decoder.run(globals, globalBytes)) && decoder.run(data, bytes);
  decoder.release();
  return complete;
}

}  // namespace pdf
