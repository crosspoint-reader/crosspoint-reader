#pragma once

#include <Runtime.h>

extern "C" {
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_OUTLINE_H
}

namespace pdf {

// [x y 1] * matrix, as in PDF.
struct Matrix {
  float a = 1, b = 0, c = 0, d = 1, e = 0, f = 0;

  Matrix then(const Matrix& next) const {
    return {a * next.a + b * next.c, a * next.b + b * next.d,          c * next.a + d * next.c,
            c * next.b + d * next.d, e * next.a + f * next.c + next.e, e * next.b + f * next.d + next.f};
  }
  void apply(float x, float y, float& outX, float& outY) const {
    outX = x * a + y * c + e;
    outY = x * b + y * d + f;
  }
  float determinant() const { return a * d - b * c; }
  bool invert(Matrix& out) const;
  float scale() const;  // average length of a transformed unit
};

struct Point {
  float x, y;
};

// Device coordinates.
struct Path {
  cpm::Vec<Point> points;
  cpm::Vec<char> tags;        // FreeType's
  cpm::Vec<uint32_t> starts;  // first point of each subpath
  cpm::Vec<bool> closed;

  void clear();
  void moveTo(Point p);
  void lineTo(Point p);
  void curveTo(Point c1, Point c2, Point p);
  void close();
  bool empty() const { return !points.size; }
};

// Coverage of an area of the canvas; shared by saved graphics states.
struct Mask {
  int users;
  int x, y, width, height;
  uint8_t coverage[];
};

struct Clip {
  int left = 0, top = 0, right = 0, bottom = 0;
  Mask* mask = nullptr;
  Mask* soft = nullptr;  // from a soft-mask group
};
void retain(const Clip& clip);
void release(Clip& clip);

struct Paint {
  uint8_t gray = 0;
  uint8_t alpha = 255;
  bool multiply = false;
  // Color by position, for shadings; returns false where nothing is painted.
  bool (*shade)(void* context, int x, int y, uint8_t& gray) = nullptr;
  void* context = nullptr;
};

struct StrokeStyle {
  float width = 1;  // device pixels
  int cap = 0;
  int join = 0;
  float miterLimit = 10;
  float dash[8] = {};  // device pixels
  int dashCount = 0;
  float dashPhase = 0;
};

namespace canvas {

struct Target {
  uint8_t* gray = nullptr;
  int width = 0;
  int height = 0;
};
extern Target target;
extern FT_Library library;

void start();  // creates the FreeType library once

void fill(const Path& path, bool evenOdd, const Clip& clip, const Paint& paint);
void fillOutline(FT_Outline& outline, const Clip& clip, const Paint& paint);  // 26.6 device coordinates
void stroke(const Path& path, const StrokeStyle& style, const Clip& clip, const Paint& paint);
void fillClip(const Clip& clip, const Paint& paint);
// Narrows `clip` to the path.
void intersect(Clip& clip, const Path& path, bool evenOdd);

// One row of coverage starting at x; for glyph bitmaps and images. `grays` is optional.
void blendRow(int x, int y, int width, const uint8_t* coverage, const uint8_t* grays, const Clip& clip,
              const Paint& paint);

}  // namespace canvas
}  // namespace pdf
