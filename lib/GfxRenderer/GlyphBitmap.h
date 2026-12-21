#pragma once

#include <algorithm>
#include <cstdint>

// Glyph rasterizer that resolves orientation, clipping and framebuffer
// addressing once per glyph instead of once per pixel. It has no dependency
// on GfxRenderer so it can be unit-tested on the host.
namespace glyphBitmap {

// Framebuffer plane a glyph is painted into.
enum class Plane : uint8_t { BW, GrayLSB, GrayMSB };

// Position of glyph pixel (0, 0) plus the step for one move along the glyph's
// x and y axes, all in one coordinate space. The axes must describe an
// orthogonal unit rotation: each is +/-1 on exactly one component.
struct Frame {
  int x;
  int y;
  int dxX;
  int dxY;
  int dyX;
  int dyY;
};

// Where a glyph lands in physical framebuffer space.
struct Target {
  uint8_t* buffer;  // First byte of row originY (framebuffer or strip scratch)
  int width;        // Physical panel width in pixels
  int stride;       // Bytes per physical row
  int originY;      // First physical row held by buffer
  int rows;         // Number of physical rows held by buffer
  Frame frame;      // Physical placement of the glyph
};

// Half-open rectangle in glyph-local pixel coordinates.
struct Clip {
  int left;
  int top;
  int right;
  int bottom;
};

// Narrow [start, end) on one glyph axis so that base + i * step stays within
// [lower, upper). step is +1 or -1 because the transform is orthogonal.
inline void clipAxis(int base, int step, int lower, int upper, int& start, int& end) {
  if (step > 0) {
    start = std::max(start, lower - base);
    end = std::min(end, upper - base);
  } else {
    start = std::max(start, base - upper + 1);
    end = std::min(end, base - lower + 1);
  }
}

// Narrow a glyph-local clip so every kept pixel maps inside the half-open
// rectangle [left, right) x [top, bottom) of the space frame is expressed in.
// Which glyph axis runs along that space's x depends on the rotation:
// dxX != 0 means glyph x does. Runs twice per glyph, so it stays inline
// under -Os.
__attribute__((always_inline)) inline void clipToRect(const Frame& frame, int left, int top, int right, int bottom,
                                                      Clip& clip) {
  if (frame.dxX != 0) {
    clipAxis(frame.x, frame.dxX, left, right, clip.left, clip.right);
    clipAxis(frame.y, frame.dyY, top, bottom, clip.top, clip.bottom);
  } else {
    clipAxis(frame.x, frame.dyX, left, right, clip.top, clip.bottom);
    clipAxis(frame.y, frame.dxY, top, bottom, clip.left, clip.right);
  }
}

// Keep pixel writes inline when decoding a group of four pixels.
__attribute__((always_inline)) inline void paint(uint8_t* buffer, int destination, uint8_t ink, uint8_t levels,
                                                 bool clearBits) {
  if ((levels & (1u << ink)) == 0) return;
  const uint8_t mask = 0x80u >> (destination & 7);
  if (clearBits)
    buffer[destination >> 3] &= static_cast<uint8_t>(~mask);
  else
    buffer[destination >> 3] |= mask;
}

// Text Darkness: maps each 2bpp glyph value to the value drawn in its place,
// per setting (Off, 1, 2, 3). Levels 1-3 draw light gray as dark gray and dark
// gray as black; 2 and 3 add a 1 px embolden in GfxRenderer (2: light gray,
// 3: full strength), for roughly even steps in ink coverage. The gray remap is
// adapted from the Text Darkness setting in CPR-vCodex
// (github.com/franssjz/cpr-vcodex), which likewise changes which values each
// plane paints.
constexpr uint8_t TEXT_DARKNESS_LEVELS = 4;
constexpr uint8_t DARKNESS_VALUE_MAP[TEXT_DARKNESS_LEVELS][4] = {
    {0, 1, 2, 3}, {0, 2, 3, 3}, {0, 2, 3, 3}, {0, 2, 3, 3}};
// Darkest value the embolden step may add next to a stroke, per level.
constexpr uint8_t EMBOLDEN_CAP[TEXT_DARKNESS_LEVELS] = {0, 0, 1, 3};

// Rewrite a plane's level mask (bit n set = value n painted) so each source
// value is painted as its mapped value. Runs once per glyph, not per pixel.
constexpr uint8_t darkenLevels(uint8_t levels, uint8_t darkness) {
  if (darkness == 0 || darkness >= TEXT_DARKNESS_LEVELS) return levels;
  uint8_t out = 0;
  for (uint8_t v = 1; v < 4; ++v) {
    if (levels & (1u << DARKNESS_VALUE_MAP[darkness][v])) out = static_cast<uint8_t>(out | (1u << v));
  }
  return out;
}

// Paint a packed glyph into target.
//
// bitmap: rows are contiguous, MSB first, 1 or 2 bits per pixel; widths need
//   not be byte-aligned. 2bpp values are 0=white, 1=light gray, 2=dark gray,
//   3=black. 1bpp value 1 is ink.
// plane: which 2bpp values are painted. BW paints every non-white value and
//   honours state (true clears the bit, i.e. black). The gray planes only ever
//   set bits, because there 0 means leave alone and 1 means update: MSB paints
//   both grays, LSB paints dark gray only. 1bpp glyphs paint ink with state on
//   every plane.
// darkness: Text Darkness level, applied to 2bpp glyphs only (see darkenLevels).
// Clipping happens before pixel decoding, so fully hidden glyphs cost nothing.
template <bool paired>
inline void drawImpl(const uint8_t* bitmap, int width, int height, bool twoBit, Plane plane, bool state,
                     const Target& target, Clip clip, uint8_t* secondBuffer, uint8_t darkness) {
  // Bit n of levels set means source value n is painted.
  uint8_t levels = 0x02;
  bool clearBits = state;
  if (twoBit) {
    levels = darkenLevels(plane == Plane::BW ? 0x0e : plane == Plane::GrayMSB ? 0x06 : 0x04, darkness);
    if (plane != Plane::BW) clearBits = false;
  }
  const uint8_t secondLevels = twoBit && plane != Plane::BW ? darkenLevels(0x06, darkness) : levels;

  const auto paintPixel = [&](int destination, uint8_t ink) __attribute__((always_inline)) {
    paint(target.buffer, destination, ink, levels, clearBits);
    if constexpr (paired) paint(secondBuffer, destination, ink, secondLevels, clearBits);
  };

  // Intersect with the glyph bounds, then with the panel width and the
  // buffered row band.
  clip.left = std::max(clip.left, 0);
  clip.top = std::max(clip.top, 0);
  clip.right = std::min(clip.right, width);
  clip.bottom = std::min(clip.bottom, height);
  clipToRect(target.frame, 0, target.originY, target.width, target.originY + target.rows, clip);
  if (clip.left >= clip.right || clip.top >= clip.bottom) return;

  // Walk the framebuffer as a flat bit index. One glyph column advances
  // stepX bits and one glyph row advances stepY bits; each is +/-1 for the
  // axis that maps to physical x, or +/-strideBits for physical y.
  const Frame& frame = target.frame;
  const int strideBits = target.stride * 8;
  const int stepX = frame.dxY * strideBits + frame.dxX;
  const int stepY = frame.dyY * strideBits + frame.dyX;
  int rowBit = (frame.y - target.originY) * strideBits + frame.x + clip.left * stepX + clip.top * stepY;
  for (int y = clip.top; y < clip.bottom; ++y, rowBit += stepY) {
    int source = y * width + clip.left;
    int destination = rowBit;
    int remaining = clip.right - clip.left;
    if (twoBit) {
      // Rows are bit-contiguous, not byte-padded. Align after any clipped prefix.
      while (remaining && (source & 3)) {
        paintPixel(destination, (bitmap[source >> 2] >> (6 - (source & 3) * 2)) & 3);
        ++source;
        destination += stepX;
        --remaining;
      }
      while (remaining >= 4) {
        const uint8_t packed = bitmap[source >> 2];
        paintPixel(destination, packed >> 6);
        paintPixel(destination + stepX, (packed >> 4) & 3);
        paintPixel(destination + 2 * stepX, (packed >> 2) & 3);
        paintPixel(destination + 3 * stepX, packed & 3);
        source += 4;
        destination += 4 * stepX;
        remaining -= 4;
      }
    }
    // One-bit glyphs and the clipped tail use scalar decoding.
    while (remaining--) {
      const uint8_t ink = twoBit ? ((bitmap[source >> 2] >> (6 - (source & 3) * 2)) & 3)
                                 : ((bitmap[source >> 3] >> (7 - (source & 7))) & 1);
      paintPixel(destination, ink);
      ++source;
      destination += stepX;
    }
  }
}

inline void draw(const uint8_t* bitmap, int width, int height, bool twoBit, Plane plane, bool state,
                 const Target& target, Clip clip, uint8_t darkness = 0) {
  drawImpl<false>(bitmap, width, height, twoBit, plane, state, target, clip, nullptr, darkness);
}

// Identical geometry and clipping for both planes; decode each source pixel once.
inline void drawGrayPair(const uint8_t* bitmap, int width, int height, bool twoBit, bool absolute, bool state,
                         const Target& lsb, uint8_t* msb, Clip clip, uint8_t darkness = 0) {
  drawImpl<true>(bitmap, width, height, twoBit, absolute ? Plane::BW : Plane::GrayLSB, state, lsb, clip, msb, darkness);
}

// Text Darkness 2/3: the embolden step, fed one row left to right. Each value
// is mapped for the level, then darkened by its left neighbour, capped at
// EMBOLDEN_CAP (light gray at 2, black at 3), so strokes gain a column without
// moving. 1bpp values (0/1) are not mapped and any neighbour adds ink. Keep one
// instance for a whole row, also when the row is drawn in pieces, and feed one
// trailing 0 for the added column. The output is already mapped: draw it with
// darkness 0.
class Emboldener {
 public:
  Emboldener(uint8_t darkness, bool twoBit)
      : map_(DARKNESS_VALUE_MAP[twoBit && darkness < TEXT_DARKNESS_LEVELS ? darkness : 0]),
        cap_(twoBit ? EMBOLDEN_CAP[darkness < TEXT_DARKNESS_LEVELS ? darkness : 0] : 1) {}
  uint8_t next(uint8_t value) {
    const uint8_t mapped = map_[value & 3];
    const uint8_t neighbour = previous_ < cap_ ? previous_ : cap_;
    previous_ = mapped;
    return mapped > neighbour ? mapped : neighbour;
  }

 private:
  const uint8_t* map_;
  uint8_t cap_;
  uint8_t previous_ = 0;
};

// Bytes emboldenRow() writes for a row: width + 1 pixels, padded to whole bytes.
constexpr int emboldenedRowBytes(int width, bool twoBit) { return twoBit ? (width + 4) / 4 : (width + 8) / 8; }

// Text Darkness 2/3: widen one glyph row by 1 px to the right. Same result as
// feeding the row through Emboldener, but a byte (4 or 8 pixels) at a time.
// Writes emboldenedRowBytes() bytes; the padding pixels are 0, so consecutive
// rows can be drawn as one glyph of the padded width.
inline void emboldenRow(const uint8_t* bitmap, int width, int row, bool twoBit, uint8_t darkness, uint8_t* dst) {
  const int bits = twoBit ? 2 : 1;
  const int firstBit = row * width * bits;
  const uint8_t* source = bitmap + (firstBit >> 3);
  const int shift = firstBit & 7;
  const int bytes = emboldenedRowBytes(width, twoBit);
  int remaining = width * bits;  // source bits left in the row
  unsigned carry = 0;            // last mapped pixel of the previous byte
  for (int i = 0; i < bytes; ++i, remaining -= 8) {
    // Next 8 row bits; rows are not byte-aligned. Never read past the row.
    unsigned value = 0;
    if (remaining > 0) {
      value = static_cast<unsigned>(source[i]) << shift;
      if (remaining > 8 - shift) value |= source[i + 1] >> (8 - shift);
      value &= remaining < 8 ? (0xff00u >> remaining) & 0xffu : 0xffu;
    }
    if (!twoBit) {
      dst[i] = static_cast<uint8_t>(value | (value >> 1) | (carry << 7));
      carry = value & 1;
      continue;
    }
    // DARKNESS_VALUE_MAP {0, 2, 3, 3}: any ink sets the high bit, and the old
    // high bit becomes the low one.
    const unsigned high = (value >> 1) & 0x55;
    const unsigned ink = high | (value & 0x55);
    const unsigned mapped = (ink << 1) | high;
    const unsigned neighbour = (mapped >> 2) | (carry << 6);
    carry = mapped & 3;
    // Mapped values are 0, 2 or 3, so OR is their maximum (level 3). Level 2
    // only turns white pixels right of ink into light gray.
    dst[i] = static_cast<uint8_t>(mapped | (darkness >= 3 ? neighbour : (neighbour >> 1) & 0x55 & ~ink));
  }
}

}  // namespace glyphBitmap
