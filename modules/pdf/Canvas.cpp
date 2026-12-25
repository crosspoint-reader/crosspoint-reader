#include "Canvas.h"

#include <math.h>

extern "C" {
#include FT_MODULE_H
#include FT_STROKER_H
}

namespace pdf {

bool Matrix::invert(Matrix& out) const {
  const float det = determinant();
  if (!(fabsf(det) > 1e-12f)) return false;
  out = {d / det, -b / det, -c / det, a / det, (c * f - d * e) / det, (b * e - a * f) / det};
  return true;
}

float Matrix::scale() const { return sqrtf(fabsf(determinant())); }

void Path::clear() {
  points.clear();
  tags.clear();
  starts.clear();
  closed.clear();
}

void Path::moveTo(Point p) {
  if (starts.size && starts.back() + 1 == points.size && !closed.back()) {  // replaces a lone point
    points.back() = p;
    return;
  }
  starts.push(points.size);
  closed.push(false);
  points.push(p);
  tags.push(FT_CURVE_TAG_ON);
}

void Path::lineTo(Point p) {
  if (!starts.size) return moveTo(p);
  if (closed.back()) moveTo(points[starts.back()]);
  points.push(p);
  tags.push(FT_CURVE_TAG_ON);
}

void Path::curveTo(Point c1, Point c2, Point p) {
  if (!starts.size) moveTo(c1);
  if (closed.back()) moveTo(points[starts.back()]);
  points.push(c1);
  points.push(c2);
  points.push(p);
  tags.push(FT_CURVE_TAG_CUBIC);
  tags.push(FT_CURVE_TAG_CUBIC);
  tags.push(FT_CURVE_TAG_ON);
}

void Path::close() {
  if (closed.size) closed.back() = true;
}

void retain(const Clip& clip) {
  if (clip.mask) ++clip.mask->users;
  if (clip.soft) ++clip.soft->users;
}

void release(Clip& clip) {
  if (clip.mask && !--clip.mask->users) free(clip.mask);
  if (clip.soft && !--clip.soft->users) free(clip.soft);
  clip.mask = clip.soft = nullptr;
}

namespace canvas {

Target target;
FT_Library library = nullptr;

namespace {

using cpm::Vec;

constexpr float COORDINATE_LIMIT = 30000;  // pixels; FreeType's coordinates end soon after
constexpr size_t MAX_OUTLINE_POINTS = 30000;

void* ftAlloc(FT_Memory, long bytes) { return malloc(bytes); }
void ftFree(FT_Memory, void* block) { free(block); }
void* ftRealloc(FT_Memory, long, long bytes, void* block) { return realloc(block, bytes); }
FT_MemoryRec_ memory = {nullptr, ftAlloc, ftFree, ftRealloc};

FT_Pos fixed(float value) {
  if (!(value > -COORDINATE_LIMIT)) value = -COORDINATE_LIMIT;
  if (value > COORDINATE_LIMIT) value = COORDINATE_LIMIT;
  return lroundf(value * 64);
}

void check(FT_Error error, const char* action) {
  if (error == FT_Err_Out_Of_Memory) cpm::fail(CPM_NO_MEMORY, action);
}

struct SpanContext {
  const Clip* clip;
  const Paint* paint;
};

void paintSpans(int y, int count, const FT_Span* spans, void* user) {
  cpm::poll();  // may leave FreeType in the middle, which holds nothing but memory
  const auto& context = *static_cast<const SpanContext*>(user);
  uint8_t coverage[128];
  for (int i = 0; i < count; i++) {
    int x = spans[i].x;
    int left = spans[i].len;
    memset(coverage, spans[i].coverage, left < 128 ? left : 128);
    for (; left > 0; left -= 128, x += 128) {
      blendRow(x, y, left < 128 ? left : 128, coverage, nullptr, *context.clip, *context.paint);
    }
  }
}

void render(FT_Outline& outline, const Clip& clip, FT_SpanFunc spans, void* user) {
  if (clip.left >= clip.right || clip.top >= clip.bottom || !outline.n_points) return;
  FT_Raster_Params parameters{};
  parameters.flags = FT_RASTER_FLAG_AA | FT_RASTER_FLAG_DIRECT | FT_RASTER_FLAG_CLIP;
  parameters.gray_spans = spans;
  parameters.user = user;
  parameters.clip_box = {clip.left, clip.top, clip.right, clip.bottom};
  check(FT_Outline_Render(library, &outline, &parameters), "drawing");
}

// Hands the path to `use` as FreeType outlines; a very long path comes in parts.
template <typename Use>
void eachOutline(const Path& path, bool evenOdd, Use&& use) {
  Vec<FT_Vector> points;
  Vec<unsigned char> tags;
  Vec<unsigned short> ends;
  const auto flush = [&] {
    if (!ends.size) return;
    FT_Outline outline{};
    outline.n_contours = ends.size;
    outline.n_points = points.size;
    outline.points = points.data;
    outline.tags = tags.data;
    outline.contours = ends.data;
    outline.flags = evenOdd ? FT_OUTLINE_EVEN_ODD_FILL : 0;
    use(outline);
    points.clear();
    tags.clear();
    ends.clear();
  };
  for (size_t s = 0; s < path.starts.size; s++) {
    const size_t first = path.starts[s];
    const size_t end = s + 1 < path.starts.size ? path.starts[s + 1] : path.points.size;
    if (end - first < 2 || end - first > MAX_OUTLINE_POINTS) continue;
    if (points.size + (end - first) > MAX_OUTLINE_POINTS) flush();
    for (size_t i = first; i < end; i++) {
      points.push({fixed(path.points[i].x), fixed(path.points[i].y)});
      tags.push(path.tags[i]);
    }
    ends.push(points.size - 1);
  }
  flush();
  points.release();
  tags.release();
  ends.release();
}

void flatten(const Path& path, size_t first, size_t end, bool close, Vec<Point>& out) {
  out.clear();
  for (size_t i = first; i < end; i++) {
    if (path.tags[i] == FT_CURVE_TAG_ON) {
      out.push(path.points[i]);
      continue;
    }
    const Point p0 = out.back();
    const Point p1 = path.points[i];
    const Point p2 = path.points[i + 1];
    const Point p3 = path.points[i + 2];
    constexpr int STEPS = 12;
    for (int step = 1; step <= STEPS; step++) {
      const float t = static_cast<float>(step) / STEPS;
      const float u = 1 - t;
      const float w0 = u * u * u, w1 = 3 * u * u * t, w2 = 3 * u * t * t, w3 = t * t * t;
      out.push({p0.x * w0 + p1.x * w1 + p2.x * w2 + p3.x * w3, p0.y * w0 + p1.y * w1 + p2.y * w2 + p3.y * w3});
    }
    i += 2;
  }
  if (close && out.size) out.push(out[0]);
}

void dashPath(const Path& path, const StrokeStyle& style, Path& out) {
  float total = 0;
  for (int i = 0; i < style.dashCount; i++) total += style.dash[i];
  Vec<Point> line;
  for (size_t s = 0; s < path.starts.size; s++) {
    const size_t end = s + 1 < path.starts.size ? path.starts[s + 1] : path.points.size;
    flatten(path, path.starts[s], end, path.closed[s], line);
    int index = 0;
    bool on = true;
    float left = fmodf(style.dashPhase, total * 2);
    if (left < 0) left += total * 2;
    while (left >= style.dash[index]) {
      left -= style.dash[index];
      index = (index + 1) % style.dashCount;
      on = !on;
    }
    left = style.dash[index] - left;
    if (on && line.size) out.moveTo(line[0]);
    for (size_t i = 1; i < line.size; i++) {
      Point from = line[i - 1];
      const Point to = line[i];
      float length = hypotf(to.x - from.x, to.y - from.y);
      if (length > 4 * COORDINATE_LIMIT) continue;
      while (length > left) {
        const float part = left / length;
        from = {from.x + (to.x - from.x) * part, from.y + (to.y - from.y) * part};
        length -= left;
        if (on) {
          out.lineTo(from);
        } else {
          out.moveTo(from);
        }
        on = !on;
        index = (index + 1) % style.dashCount;
        left = style.dash[index];
      }
      left -= length;
      if (on) out.lineTo(to);
    }
  }
  line.release();
}

struct MaskContext {
  Mask* mask;
  const Mask* before;
};

void maskSpans(int y, int count, const FT_Span* spans, void* user) {
  const auto& context = *static_cast<const MaskContext*>(user);
  uint8_t* row = context.mask->coverage + (y - context.mask->y) * context.mask->width - context.mask->x;
  for (int i = 0; i < count; i++) {
    for (int x = spans[i].x; x < spans[i].x + spans[i].len; x++) {
      int value = spans[i].coverage;
      if (context.before) {
        const Mask& before = *context.before;
        value = value * before.coverage[(y - before.y) * before.width + (x - before.x)] / 255;
      }
      row[x] = value;
    }
  }
}

// A rectangle along the axes needs no mask.
bool asRectangle(const Path& path, float& left, float& top, float& right, float& bottom) {
  const size_t count = path.points.size;
  if (path.starts.size != 1 || count < 4 || count > 5) return false;
  const Point* p = path.points.data;
  if (count == 5 && (p[4].x != p[0].x || p[4].y != p[0].y)) return false;
  for (size_t i = 0; i < count; i++) {
    if (path.tags[i] != FT_CURVE_TAG_ON) return false;
  }
  constexpr float CLOSE = 0.01f;
  const auto near = [](float a, float b) { return fabsf(a - b) < CLOSE; };
  const bool rowsFirst = near(p[0].y, p[1].y) && near(p[1].x, p[2].x) && near(p[2].y, p[3].y) && near(p[3].x, p[0].x);
  const bool columnsFirst =
      near(p[0].x, p[1].x) && near(p[1].y, p[2].y) && near(p[2].x, p[3].x) && near(p[3].y, p[0].y);
  if (!rowsFirst && !columnsFirst) return false;
  left = fminf(p[0].x, p[2].x);
  right = fmaxf(p[0].x, p[2].x);
  top = fminf(p[0].y, p[2].y);
  bottom = fmaxf(p[0].y, p[2].y);
  return true;
}

int roundPixel(float value) { return fixed(value + 0.5f) >> 6; }

}  // namespace

void start() {
  if (library) return;
  check(FT_New_Library(&memory, &library), "FreeType");
  if (!library) cpm::fail(CPM_NO_MEMORY, "FreeType");
  FT_Add_Default_Modules(library);
}

void blendRow(int x, int y, int width, const uint8_t* coverage, const uint8_t* grays, const Clip& clip,
              const Paint& paint) {
  if (y < clip.top || y >= clip.bottom) return;
  int from = x < clip.left ? clip.left : x;
  const int to = x + width > clip.right ? clip.right : x + width;
  uint8_t* row = target.gray + static_cast<size_t>(y) * target.width;
  const auto maskRow = [y](const Mask* mask) {
    return mask ? mask->coverage + (y - mask->y) * mask->width - mask->x : nullptr;
  };
  const uint8_t* mask = maskRow(clip.mask);
  const uint8_t* soft = maskRow(clip.soft);
  for (; from < to; from++) {
    int alpha = coverage ? coverage[from - x] : 255;
    if (!alpha) continue;
    if (mask) alpha = alpha * mask[from] / 255;
    if (soft) alpha = alpha * soft[from] / 255;
    if (paint.alpha != 255) alpha = alpha * paint.alpha / 255;
    if (!alpha) continue;
    uint8_t gray = grays ? grays[from - x] : paint.gray;
    if (paint.shade && !paint.shade(paint.context, from, y, gray)) continue;
    if (paint.multiply) gray = gray * row[from] / 255;
    row[from] = alpha == 255 ? gray : row[from] + (gray - row[from]) * alpha / 255;
  }
}

void fillOutline(FT_Outline& outline, const Clip& clip, const Paint& paint) {
  SpanContext context{&clip, &paint};
  render(outline, clip, paintSpans, &context);
}

void fill(const Path& path, bool evenOdd, const Clip& clip, const Paint& paint) {
  float left, top, right, bottom;
  if (asRectangle(path, left, top, right, bottom) && (right - left < 1 || bottom - top < 1)) {
    // A thin box is usually a rule: keep it visible.
    Path rule;
    const float x1 = right - left < 1 ? floorf((left + right) / 2) : left;
    const float x2 = right - left < 1 ? x1 + 1 : right;
    const float y1 = bottom - top < 1 ? floorf((top + bottom) / 2) : top;
    const float y2 = bottom - top < 1 ? y1 + 1 : bottom;
    rule.moveTo({x1, y1});
    rule.lineTo({x2, y1});
    rule.lineTo({x2, y2});
    rule.lineTo({x1, y2});
    eachOutline(rule, false, [&](FT_Outline& outline) { fillOutline(outline, clip, paint); });
    rule.points.release();
    rule.tags.release();
    rule.starts.release();
    rule.closed.release();
    return;
  }
  eachOutline(path, evenOdd, [&](FT_Outline& outline) { fillOutline(outline, clip, paint); });
}

void stroke(const Path& path, const StrokeStyle& style, const Clip& clip, const Paint& paint) {
  float total = 0;
  for (int i = 0; i < style.dashCount; i++) total += style.dash[i];
  Path dashed;
  const bool dash = total > 0.5f;
  if (dash) dashPath(path, style, dashed);
  const Path& source = dash ? dashed : path;

  FT_Stroker stroker = nullptr;
  check(FT_Stroker_New(library, &stroker), "stroker");
  if (!stroker) return;
  const float width = style.width > 1 ? style.width : 1;
  const FT_Stroker_LineCap cap = style.cap == 1   ? FT_STROKER_LINECAP_ROUND
                                 : style.cap == 2 ? FT_STROKER_LINECAP_SQUARE
                                                  : FT_STROKER_LINECAP_BUTT;
  const FT_Stroker_LineJoin join = style.join == 1   ? FT_STROKER_LINEJOIN_ROUND
                                   : style.join == 2 ? FT_STROKER_LINEJOIN_BEVEL
                                                     : FT_STROKER_LINEJOIN_MITER_FIXED;
  FT_Stroker_Set(stroker, fixed(width / 2), cap, join, lroundf(fminf(style.miterLimit, 1000) * 65536));
  // Many short subpaths are drawn together, so that overlapping ends do not add up.
  Vec<FT_Vector> points;
  Vec<unsigned char> tags;
  Vec<unsigned short> ends;
  const auto flush = [&] {
    if (ends.size) {
      FT_Outline outline{};
      outline.n_contours = ends.size;
      outline.n_points = points.size;
      outline.points = points.data;
      outline.tags = tags.data;
      outline.contours = ends.data;
      fillOutline(outline, clip, paint);
    }
    points.clear();
    tags.clear();
    ends.clear();
  };
  for (size_t s = 0; s < source.starts.size; s++) {
    const size_t first = source.starts[s];
    const size_t end = s + 1 < source.starts.size ? source.starts[s + 1] : source.points.size;
    const auto vector = [&](size_t i) { return FT_Vector{fixed(source.points[i].x), fixed(source.points[i].y)}; };
    FT_Vector at = vector(first);
    // FreeType's stroker skips tiny segments and cannot end a subpath in which it skipped them all.
    bool isDot = true;
    for (size_t i = first + 1; i < end && isDot; i++) {
      const FT_Vector to = vector(i);
      const FT_Vector from = vector(i - 1);
      const long distance = labs(to.x - from.x) > labs(to.y - from.y) ? labs(to.x - from.x) : labs(to.y - from.y);
      isDot = distance < 2;
    }
    if (isDot && style.cap == 0) continue;
    FT_Stroker_Rewind(stroker);
    FT_Error error = FT_Stroker_BeginSubPath(stroker, &at, !source.closed[s]);
    if (isDot) {
      at.x += 1;
      error = FT_Stroker_LineTo(stroker, &at);
    }
    for (size_t i = first + 1; i < end && !error && !isDot; i++) {
      if (source.tags[i] == FT_CURVE_TAG_ON) {
        at = vector(i);
        error = FT_Stroker_LineTo(stroker, &at);
      } else {
        FT_Vector c1 = vector(i);
        FT_Vector c2 = vector(i + 1);
        at = vector(i + 2);
        error = FT_Stroker_CubicTo(stroker, &c1, &c2, &at);
        i += 2;
      }
    }
    if (!error) error = FT_Stroker_EndSubPath(stroker);
    FT_UInt pointCount = 0;
    FT_UInt contourCount = 0;
    if (!error) error = FT_Stroker_GetCounts(stroker, &pointCount, &contourCount);
    check(error, "stroke");
    if (error || !pointCount || pointCount > MAX_OUTLINE_POINTS) continue;
    if (points.size + pointCount > MAX_OUTLINE_POINTS) flush();
    points.reserve(points.size + pointCount > points.capacity ? 2 * (points.size + pointCount) : points.capacity);
    tags.reserve(points.capacity);
    ends.reserve(ends.size + contourCount > ends.capacity ? 2 * (ends.size + contourCount) : ends.capacity);
    FT_Outline part{};
    part.points = points.data + points.size;
    part.tags = tags.data + tags.size;
    part.contours = ends.data + ends.size;
    FT_Stroker_Export(stroker, &part);
    for (FT_UInt i = 0; i < contourCount; i++) part.contours[i] += points.size;
    points.size += pointCount;
    tags.size += pointCount;
    ends.size += contourCount;
  }
  flush();
  points.release();
  tags.release();
  ends.release();
  FT_Stroker_Done(stroker);
  dashed.points.release();
  dashed.tags.release();
  dashed.starts.release();
  dashed.closed.release();
}

void fillClip(const Clip& clip, const Paint& paint) {
  for (int y = clip.top; y < clip.bottom; y++) {
    cpm::poll();
    blendRow(clip.left, y, clip.right - clip.left, nullptr, nullptr, clip, paint);
  }
}

void intersect(Clip& clip, const Path& path, bool evenOdd) {
  float left = 1e9f, top = 1e9f, right = -1e9f, bottom = -1e9f;
  const bool rectangle = asRectangle(path, left, top, right, bottom);
  if (rectangle) {
    left = roundPixel(left);
    top = roundPixel(top);
    right = fmaxf(roundPixel(right), left + 1);
    bottom = fmaxf(roundPixel(bottom), top + 1);
  } else {
    for (const Point& p : path.points) {
      left = fminf(left, p.x);
      top = fminf(top, p.y);
      right = fmaxf(right, p.x);
      bottom = fmaxf(bottom, p.y);
    }
    left = floorf(left);
    top = floorf(top);
    right = ceilf(right);
    bottom = ceilf(bottom);
  }
  if (left > clip.left) clip.left = left < clip.right ? static_cast<int>(left) : clip.right;
  if (top > clip.top) clip.top = top < clip.bottom ? static_cast<int>(top) : clip.bottom;
  if (right < clip.right) clip.right = right > clip.left ? static_cast<int>(right) : clip.left;
  if (bottom < clip.bottom) clip.bottom = bottom > clip.top ? static_cast<int>(bottom) : clip.top;
  if (rectangle || clip.left >= clip.right || clip.top >= clip.bottom) return;

  const int width = clip.right - clip.left;
  const int height = clip.bottom - clip.top;
  auto* mask = static_cast<Mask*>(calloc(1, sizeof(Mask) + static_cast<size_t>(width) * height));
  mask->users = 1;
  mask->x = clip.left;
  mask->y = clip.top;
  mask->width = width;
  mask->height = height;
  MaskContext context{mask, clip.mask};
  eachOutline(path, evenOdd, [&](FT_Outline& outline) { render(outline, clip, maskSpans, &context); });
  if (clip.mask && !--clip.mask->users) free(clip.mask);
  clip.mask = mask;
}

}  // namespace canvas
}  // namespace pdf

extern "C" {
// FreeType's file access is not used: every font comes from memory.
FT_Error FT_Stream_Open(FT_Stream, const char*) { return FT_Err_Cannot_Open_Resource; }
FT_Memory FT_New_Memory(void) { return nullptr; }
void FT_Done_Memory(FT_Memory) {}
}
