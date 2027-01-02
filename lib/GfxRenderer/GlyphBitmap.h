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
template <bool paired>
inline void drawImpl(const uint8_t* bitmap, int width, int height, bool twoBit, Plane plane, bool state,
                     const Target& target, Clip clip, uint8_t* secondBuffer) {
  // Bit n of levels set means source value n is painted.
  uint8_t levels = 0x02;
  bool clearBits = state;
  if (twoBit) {
    levels = plane == Plane::BW ? 0x0e : plane == Plane::GrayMSB ? 0x06 : 0x04;
    if (plane != Plane::BW) clearBits = false;
  }
  const uint8_t secondLevels = twoBit && plane != Plane::BW ? 0x06 : levels;
  const uint8_t activeLevels = paired ? static_cast<uint8_t>(levels | secondLevels) : levels;

  const auto paintPixel = [&](int destination, uint8_t ink) __attribute__((always_inline)) {
    paint(target.buffer, destination, ink, levels, clearBits);
    if constexpr (paired) {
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

  // Portrait fast path: when glyph X maps to physical Y (stepX == +/-strideBits,
  // an exact multiple of 8), every pixel in a glyph row shares the exact same
  // bit mask and advances by a constant byte stride — eliminating per-pixel
  // shifts, divisions, and clearBits branches.
  if ((stepX & 7) == 0) {
    const int byteStepX = stepX / 8;
    const auto runPortrait = [&](auto&& paintByte) __attribute__((always_inline)) {
      for (int y = clip.top; y < clip.bottom; ++y, rowBit += stepY) {
        int source = y * width + clip.left;
        const uint8_t mask = static_cast<uint8_t>(0x80u >> (rowBit & 7));
        const int baseByte = rowBit >> 3;
        uint8_t* dst = target.buffer + baseByte;
        [[maybe_unused]] uint8_t* msbDst = paired ? (secondBuffer + baseByte) : nullptr;
        int remaining = clip.right - clip.left;
        if (twoBit) {
          while (remaining && (source & 3)) {
            paintByte(dst, msbDst, 0, mask, (bitmap[source >> 2] >> (6 - (source & 3) * 2)) & 3);
            ++source;
            dst += byteStepX;
            if constexpr (paired) msbDst += byteStepX;
            --remaining;
          }
          while (remaining >= 4) {
            const uint8_t packed = bitmap[source >> 2];
            if (packed != 0 && (packed != 0xFF || (activeLevels & 0x08u) != 0)) {
              paintByte(dst, msbDst, 0, mask, packed >> 6);
              paintByte(dst, msbDst, byteStepX, mask, (packed >> 4) & 3);
              paintByte(dst, msbDst, 2 * byteStepX, mask, (packed >> 2) & 3);
              paintByte(dst, msbDst, 3 * byteStepX, mask, packed & 3);
            }
            source += 4;
            dst += 4 * byteStepX;
            if constexpr (paired) msbDst += 4 * byteStepX;
            remaining -= 4;
          }
        }
        while (remaining--) {
          const uint8_t ink = twoBit ? ((bitmap[source >> 2] >> (6 - (source & 3) * 2)) & 3)
                                     : ((bitmap[source >> 3] >> (7 - (source & 7))) & 1);
          paintByte(dst, msbDst, 0, mask, ink);
          ++source;
          dst += byteStepX;
          if constexpr (paired) msbDst += byteStepX;
        }
      }
    };
    if (clearBits) {
      runPortrait([levels, secondLevels](uint8_t* d, [[maybe_unused]] uint8_t* m, int off, uint8_t mask, uint8_t ink)
                      __attribute__((always_inline)) {
                        const uint8_t bit = static_cast<uint8_t>(1u << ink);
                        const uint8_t clearMask = static_cast<uint8_t>(~mask);
                        if (levels & bit) d[off] &= clearMask;
                        if constexpr (paired) {
                          if (secondLevels & bit) m[off] &= clearMask;
                        }
                      });
    } else {
      runPortrait([levels, secondLevels](uint8_t* d, [[maybe_unused]] uint8_t* m, int off, uint8_t mask, uint8_t ink)
                      __attribute__((always_inline)) {
                        const uint8_t bit = static_cast<uint8_t>(1u << ink);
                        if (levels & bit) d[off] |= mask;
                        if constexpr (paired) {
                          if (secondLevels & bit) m[off] |= mask;
                        }
                      });
    }
    return;
  }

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
        // Skip empty 4-pixel runs (bit 0 is always 0 for 2bpp glyphs), and during
        // overlay grayscale passes skip solid-black interior runs (0xFF = four
        // ink-3 pixels, ignored when bit 3 of activeLevels is 0).
        if (packed != 0 && (packed != 0xFF || (activeLevels & 0x08u) != 0)) {
          paintPixel(destination, packed >> 6);
          paintPixel(destination + stepX, (packed >> 4) & 3);
          paintPixel(destination + 2 * stepX, (packed >> 2) & 3);
          paintPixel(destination + 3 * stepX, packed & 3);
        }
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
                 const Target& target, Clip clip) {
  drawImpl<false>(bitmap, width, height, twoBit, plane, state, target, clip, nullptr);
}

// Identical geometry and clipping for both planes; decode each source pixel once.
inline void drawGrayPair(const uint8_t* bitmap, int width, int height, bool twoBit, bool absolute, bool state,
                         const Target& lsb, uint8_t* msb, Clip clip) {
  drawImpl<true>(bitmap, width, height, twoBit, absolute ? Plane::BW : Plane::GrayLSB, state, lsb, clip, msb);
}

}  // namespace glyphBitmap
