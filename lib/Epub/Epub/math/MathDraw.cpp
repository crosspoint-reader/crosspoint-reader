#include "MathDraw.h"

#if CROSSPOINT_MATHML

#include <algorithm>
#include <cstdlib>

#include "MathWord.h"

namespace {

// Shapes are stroked by stamping a stroke-sized square along their outline, which keeps
// the line weight even in every direction with nothing but fillRect.
struct Pen {
  MathCanvas& canvas;
  int originX;
  int originY;
  int stroke;
  int boxWidth;
  int boxHeight;

  // Clipped to the shape's box, so no stroke can reach into a neighbouring glyph.
  void rect(const int x, const int y, const int width, const int height) const {
    const int left = std::max(x, 0);
    const int top = std::max(y, 0);
    const int right = std::min(x + width, boxWidth);
    const int bottom = std::min(y + height, boxHeight);
    if (right > left && bottom > top) canvas.fillRect(originX + left, originY + top, right - left, bottom - top);
  }

  void line(int x0, int y0, const int x1, const int y1) const {
    const int dx = std::abs(x1 - x0);
    const int dy = -std::abs(y1 - y0);
    const int stepX = x0 < x1 ? 1 : -1;
    const int stepY = y0 < y1 ? 1 : -1;
    int error = dx + dy;
    for (;;) {
      rect(x0, y0, stroke, stroke);
      if (x0 == x1 && y0 == y1) break;
      const int doubled = 2 * error;
      if (doubled >= dy) {
        error += dy;
        x0 += stepX;
      }
      if (doubled <= dx) {
        error += dx;
        y0 += stepY;
      }
    }
  }
};

int isqrt(const int value) {
  if (value <= 0) return 0;
  int root = value;
  int next = (root + 1) / 2;
  while (next < root) {
    root = next;
    next = (root + value / root) / 2;
  }
  return root;
}

// Quarter circle: 0 at t = 0 rising to `reach` at t = span, leaving t = 0 at a right
// angle to the t axis.
int quarterArc(const int t, const int span, const int reach) {
  if (span <= 0) return reach;
  const int clamped = std::clamp(t, 0, span);
  // reach * sqrt(1 - (1 - t/span)^2), in 1/1024 units.
  const int rest = 1024 - clamped * 1024 / span;
  return reach * isqrt(1024 * 1024 - rest * rest) / 1024;
}

// Distance of a parenthesis's stroke from its hollow side at `t` of `span`: zero in the
// middle, `reach` at both ends, flatter in the middle than a circle as type is.
int parenCurve(const int t, const int span, const int reach) {
  if (span <= 0) return 0;
  const int s = std::abs(2 * t - span) * 1024 / span;  // 0 in the middle, 1024 at the ends
  const int square = s * s / 1024;
  const int fourth = square * square / 1024;
  return reach * (square + fourth) / 2048;
}

// Distance of a brace's stroke from its pointed side at `t` of `span`: `reach` at the
// ends, half of it along the two straight runs, zero at the point in the middle.
int braceCurve(const int t, const int span, const int reach) {
  const int half = reach / 2;
  const int bend = std::max(1, std::min(span / 4, reach));
  const int middle = span / 2;
  if (t < bend) return half + (reach - half) - quarterArc(t, bend, reach - half);
  if (t > span - bend) return half + (reach - half) - quarterArc(span - t, bend, reach - half);
  if (t >= middle - bend && t <= middle) return quarterArc(middle - t, bend, half);
  if (t > middle && t <= middle + bend) return quarterArc(t - middle, bend, half);
  return half;
}

// Strokes x = curve(y) down the box. `mirror` flips it left to right.
template <typename Curve>
void strokeDown(const Pen& pen, const int width, const int height, const bool mirror, Curve curve) {
  const int reach = std::max(0, width - pen.stroke);
  const int span = std::max(1, height - pen.stroke);
  int previous = curve(0, span, reach);
  for (int y = 0; y <= span; ++y) {
    const int current = curve(y, span, reach);
    const int left = std::min(previous, current);
    const int run = std::abs(current - previous) + pen.stroke;
    pen.rect(mirror ? width - left - run : left, y, run, pen.stroke);
    previous = current;
  }
}

// Strokes y = curve(x) across the box. `flip` turns it upside down.
template <typename Curve>
void strokeAcross(const Pen& pen, const int width, const int height, const bool flip, Curve curve) {
  const int reach = std::max(0, height - pen.stroke);
  const int span = std::max(1, width - pen.stroke);
  int previous = curve(0, span, reach);
  for (int x = 0; x <= span; ++x) {
    const int current = curve(x, span, reach);
    const int top = std::min(previous, current);
    const int run = std::abs(current - previous) + pen.stroke;
    pen.rect(x, flip ? height - top - run : top, pen.stroke, run);
    previous = current;
  }
}

void arrowHead(const Pen& pen, const int tipX, const int middle, const int size, const int direction) {
  pen.line(tipX, middle, tipX - direction * size, middle - size);
  pen.line(tipX, middle, tipX - direction * size, middle + size);
}

}  // namespace

namespace MathDraw {

void drawShape(MathCanvas& canvas, const uint8_t shape, const int x, const int y, const int width, const int height,
               const int stroke) {
  if (width <= 0 || height <= 0) return;
  const int t = std::clamp(stroke, 1, std::max(1, std::min(width, height)));
  const Pen pen{canvas, x, y, t, width, height};
  const int right = width - t;
  const int bottom = height - t;
  switch (shape) {
    case MathWord::ParenLeft:
    case MathWord::ParenRight:
      strokeDown(pen, width, height, shape == MathWord::ParenRight, parenCurve);
      break;
    case MathWord::BraceLeft:
    case MathWord::BraceRight:
      strokeDown(pen, width, height, shape == MathWord::BraceRight, braceCurve);
      break;
    case MathWord::BraceOver:
    case MathWord::BraceUnder:
      strokeAcross(pen, width, height, shape == MathWord::BraceUnder, braceCurve);
      break;
    case MathWord::Tilde:
      // One wave: up over the first half, down over the second.
      strokeAcross(pen, width, height, false, [](const int at, const int span, const int reach) {
        const int half = std::max(1, span / 2);
        const int local = at < half ? at : at - half;
        // An odd span leaves the second half one pixel longer than the first.
        const int length = at < half ? half : std::max(1, span - half);
        // 0..512. 64-bit: the product passes 2^31 once a tilde is wider than about 4000 pixels.
        const int bump = static_cast<int>(int64_t{2048} * local * (length - local) / (int64_t{length} * length));
        const int offset = reach * bump / 1024;  // 0..reach/2
        return at < half ? reach / 2 - offset : reach / 2 + offset;
      });
      break;
    case MathWord::BracketLeft:
    case MathWord::FloorLeft:
    case MathWord::CeilLeft:
      pen.rect(0, 0, t, height);
      if (shape != MathWord::FloorLeft) pen.rect(0, 0, width, t);
      if (shape != MathWord::CeilLeft) pen.rect(0, bottom, width, t);
      break;
    case MathWord::BracketRight:
    case MathWord::FloorRight:
    case MathWord::CeilRight:
      pen.rect(right, 0, t, height);
      if (shape != MathWord::FloorRight) pen.rect(0, 0, width, t);
      if (shape != MathWord::CeilRight) pen.rect(0, bottom, width, t);
      break;
    case MathWord::Bar:
      pen.rect((width - t) / 2, 0, t, height);
      break;
    case MathWord::DoubleBar:
      pen.rect(0, 0, t, height);
      pen.rect(right, 0, t, height);
      break;
    case MathWord::AngleLeft:
      pen.line(right, 0, 0, bottom / 2);
      pen.line(0, bottom / 2, right, bottom);
      break;
    case MathWord::AngleRight:
      pen.line(0, 0, right, bottom / 2);
      pen.line(right, bottom / 2, 0, bottom);
      break;
    case MathWord::Surd: {
      // A short tick, a heavier stroke down to the foot, then the long rise to the bar.
      const int foot = width * 9 / 20;
      const int shoulder = height * 11 / 20;
      pen.line(0, shoulder + std::max(1, width / 8), width / 6, shoulder);
      const Pen heavy{canvas, x, y, t + 1, width, height};
      heavy.line(width / 6, shoulder, foot, height - t - 1);
      pen.line(foot, bottom, right, 0);
      break;
    }
    case MathWord::ArrowRight:
    case MathWord::ArrowLeft:
    case MathWord::ArrowBoth: {
      const int middle = bottom / 2;
      const int size = std::min(middle, right);
      pen.rect(0, middle, width, t);
      if (shape != MathWord::ArrowLeft) arrowHead(pen, right, middle, size, 1);
      if (shape != MathWord::ArrowRight) arrowHead(pen, 0, middle, size, -1);
      break;
    }
    case MathWord::Hat:
      pen.line(0, bottom, right / 2, 0);
      pen.line(right - right / 2, 0, right, bottom);
      break;
    case MathWord::Slash:
      pen.line(0, bottom, right, 0);
      break;
    default:
      break;
  }
}

void draw(const std::string_view word, MathCanvas& canvas, const int x, const int baselineY) {
  MathWord::Reader reader(word);
  if (!reader.valid()) return;
  const bool shapes = canvas.drawsShapes();
  MathWord::Item item;
  while (reader.next(item)) {
    switch (item.kind) {
      case MathWord::Item::Glyph:
        canvas.glyph(item.font, item.cp, item.style, x + item.x, baselineY + item.y, item.scale256);
        break;
      case MathWord::Item::Rect:
        if (shapes) canvas.fillRect(x + item.x, baselineY + item.y, item.w, item.h);
        break;
      case MathWord::Item::ShapeItem:
        if (shapes) drawShape(canvas, item.shape, x + item.x, baselineY + item.y, item.w, item.h, item.scale256);
        break;
    }
  }
}

}  // namespace MathDraw

#endif  // CROSSPOINT_MATHML
