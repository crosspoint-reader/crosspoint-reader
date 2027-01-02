#pragma once

#include <algorithm>
#include <cstdint>

#include "InkRank.h"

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
// Clipping happens before pixel decoding, so fully hidden glyphs cost nothing.
template <bool paired, bool ranked = false>
inline void drawImpl(const uint8_t* bitmap, int width, int height, bool twoBit, Plane plane, bool state,
                     const Target& target, Clip clip, uint8_t* secondBuffer, inkplane::Rank* rank = nullptr) {
  // Bit n of levels set means source value n is painted.
  uint8_t levels = 0x02;
  bool clearBits = state;
  if (twoBit) {
    levels = plane == Plane::BW ? 0x0e : plane == Plane::GrayMSB ? 0x06 : 0x04;
    if (plane != Plane::BW) clearBits = false;
  }

  const auto paintPixel = [&](int destination, uint8_t ink) __attribute__((always_inline)) {
    if constexpr (ranked) {
      if (ink == 1 || ink == 2) rank->paint(destination, ink);
      return;
    }
    paint(target.buffer, destination, ink, levels, clearBits);
    if constexpr (paired) {
      const uint8_t secondLevels = twoBit && plane != Plane::BW ? 0x06 : levels;
      paint(secondBuffer, destination, ink, secondLevels, clearBits);
    }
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
      // Align to the byte containing the first visible pixel. Zero both clipped ends.
      const int skip = source & 3;
      const int end = source + remaining;
      destination -= skip * stepX;
      unsigned keep = 255u >> (2 * skip);
      for (int i = source & ~3; i < end; i += 4, destination += 4 * stepX) {
        unsigned packed = bitmap[i >> 2] & keep;
        keep = 255;
        if (end - i < 4) packed &= 255u << (2 * (4 - (end - i)));
        if constexpr (ranked) {
          // Gray pairs (01 and 10) are the only pairs with unequal bits.
          const unsigned gray = (packed ^ (packed >> 1)) & 0x55;
          if (!gray) continue;
          if (gray & 64) rank->paint(destination, packed >> 6);
          if (gray & 16) rank->paint(destination + stepX, (packed >> 4) & 3);
          if (gray & 4) rank->paint(destination + 2 * stepX, (packed >> 2) & 3);
          if (gray & 1) rank->paint(destination + 3 * stepX, packed & 3);
        } else if (packed) {
          paintPixel(destination, packed >> 6);
          paintPixel(destination + stepX, (packed >> 4) & 3);
          paintPixel(destination + 2 * stepX, (packed >> 2) & 3);
          paintPixel(destination + 3 * stepX, packed & 3);
        }
      }
      continue;
    }
    while (remaining--) {
      const uint8_t ink = (bitmap[source >> 3] >> (7 - (source & 7))) & 1;
      paintPixel(destination, ink);
      ++source;
      destination += stepX;
    }
  }
}

inline void draw(const uint8_t* bitmap, int width, int height, bool twoBit, Plane plane, bool state,
                 const Target& target, Clip clip) {
  drawImpl<false>(bitmap, width, height, twoBit, plane, state, target, clip, nullptr);
}

// The gray pixels of a two-bit glyph, packed. Black ones are in the frame already.
inline void drawRanked(const uint8_t* bitmap, int width, int height, const Target& target, Clip clip,
                       inkplane::Rank& rank) {
  drawImpl<false, true>(bitmap, width, height, true, Plane::GrayLSB, true, target, clip, nullptr, &rank);
}

// Identical geometry and clipping for both planes; decode each source pixel once.
inline void drawGrayPair(const uint8_t* bitmap, int width, int height, bool twoBit, bool absolute, bool state,
                         const Target& lsb, uint8_t* msb, Clip clip) {
  drawImpl<true>(bitmap, width, height, twoBit, absolute ? Plane::BW : Plane::GrayLSB, state, lsb, clip, msb);
}

}  // namespace glyphBitmap
