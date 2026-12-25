#include "Interpreter.h"

#include <math.h>

#include "Font.h"
#include "Image.h"
#include "Lexer.h"

namespace pdf {
namespace {

using cpm::Vec;

constexpr int MAX_DEPTH = 12;  // forms, patterns and Type 3 glyphs inside each other
constexpr size_t MAX_STATES = 256;
constexpr size_t MAX_OPERANDS = 20000;
constexpr int MAX_TILES = 400;  // more of them are shown as an even gray
constexpr int64_t MAX_RASTER_PIXELS = 3 * 1000 * 1000;

constexpr uint32_t op(const char* name) {
  uint32_t packed = 0;
  while (*name) packed = packed << 8 | static_cast<uint8_t>(*name++);
  return packed;
}

struct Color {
  const ColorSpace* space = nullptr;
  uint8_t gray = 0;
  Value pattern;  // the current pattern, when the space is one
};

struct State {
  Matrix matrix;
  Clip clip;
  Color fill;
  Color stroke;
  float fillAlpha = 1;
  float strokeAlpha = 1;
  float groupAlpha = 1;
  bool multiply = false;
  float lineWidth = 1;
  StrokeStyle style;  // lengths in user space
  // Text
  Font* font = nullptr;
  float size = 1;
  float charSpace = 0;
  float wordSpace = 0;
  float stretch = 1;
  float leading = 0;
  float rise = 0;
  int mode = 0;
};

struct Operand {
  Token::Kind kind;
  float number;
  uint32_t text;  // in Interpreter::texts
  uint32_t length;
};

struct Shading {
  int type = 0;
  Matrix toShading;  // from pixels
  float coords[6] = {};
  float domain[2] = {0, 1};
  bool extend[2] = {};
  uint8_t shades[256] = {};
  // Type 1
  const Function* function = nullptr;
  const ColorSpace* space = nullptr;
  float area[4] = {0, 1, 0, 1};
};

bool shadeAt(void* user, int x, int y, uint8_t& gray) {
  const auto& shading = *static_cast<const Shading*>(user);
  float px, py;
  shading.toShading.apply(x + 0.5f, y + 0.5f, px, py);
  const float* c = shading.coords;
  float t;
  if (shading.type == 1) {
    if (px < shading.area[0] || px > shading.area[1] || py < shading.area[2] || py > shading.area[3]) return false;
    const float in[2] = {px, py};
    float color[MAX_COMPONENTS] = {};
    evaluate(*shading.function, in, 2, color);
    gray = static_cast<uint8_t>(shading.space->gray(color) * 255 + 0.5f);
    return true;
  }
  if (shading.type == 2) {
    const float dx = c[2] - c[0], dy = c[3] - c[1];
    const float length = dx * dx + dy * dy;
    if (length <= 0) return false;
    t = ((px - c[0]) * dx + (py - c[1]) * dy) / length;
  } else {
    // The largest circle of the family through the point with a radius that is not negative.
    const float dx = c[3] - c[0], dy = c[4] - c[1], dr = c[5] - c[2];
    const float qx = px - c[0], qy = py - c[1];
    const float a = dx * dx + dy * dy - dr * dr;
    const float b = qx * dx + qy * dy + c[2] * dr;
    const float d = qx * qx + qy * qy - c[2] * c[2];
    float roots[2];
    if (fabsf(a) < 1e-6f) {
      if (b == 0) return false;
      roots[0] = roots[1] = d / (2 * b);
    } else {
      const float inside = b * b - a * d;
      if (inside < 0) return false;
      const float root = sqrtf(inside);
      roots[0] = (b + root) / a;
      roots[1] = (b - root) / a;
      if (roots[0] < roots[1]) {
        const float swap = roots[0];
        roots[0] = roots[1];
        roots[1] = swap;
      }
    }
    bool found = false;
    t = 0;
    for (const float root : roots) {
      if (found || c[2] + root * dr < 0) continue;
      if ((root < 0 && !shading.extend[0]) || (root > 1 && !shading.extend[1])) continue;
      t = root;
      found = true;
    }
    if (!found) return false;
  }
  if ((t < 0 && !shading.extend[0]) || (t > 1 && !shading.extend[1])) return false;
  gray = shading.shades[static_cast<int>(clamp01(t) * 255 + 0.5f)];
  return true;
}

class Interpreter {
 public:
  void run(const uint8_t* data, size_t bytes, Value resources, int depth);
  void drawForm(Value form, int depth);
  void drawAnnotation(Value annotation);
  void finish();  // releases the buffers

  State state;
  Matrix base;  // of the page or the form, which patterns are relative to

 private:
  void execute(uint32_t name, Lexer& lexer);
  void save();
  void restore();     // for Q: stays inside the current stream
  void restoreOwn();  // the counterpart of a save() by this class
  float number(size_t fromEnd) const {
    return fromEnd < operands.size ? operands[operands.size - 1 - fromEnd].number : 0;
  }
  const char* nameAt(size_t index) const {
    return index < operands.size && operands[index].kind == Token::Name ? texts.data + operands[index].text : "";
  }
  const char* name(size_t fromEnd = 0) const { return nameAt(operands.size - 1 - fromEnd); }
  Matrix matrixOperand() const { return {number(5), number(4), number(3), number(2), number(1), number(0)}; }
  Point point(size_t fromEnd) const {
    Point p;
    state.matrix.apply(number(fromEnd + 1), number(fromEnd), p.x, p.y);
    return p;
  }

  void setSpace(Color& color, const ColorSpace* space);
  void setColor(Color& color);
  void setDeviceColor(Color& color, int components);
  void setGraphicsState(Value values);
  void setSoftMask(Value mask);
  void flattenSoftMask();

  Paint paint(const Color& color, float alpha, Shading& shading);
  bool prepareShading(Value dictionary, const Matrix& matrix, Shading& shading);
  void fillPath(const Path& shape, bool evenOdd);
  void strokePath(const Path& shape);
  void finishPath(bool fill, bool stroke, bool evenOdd);
  void drawTiles(Value pattern, const Path& shape, bool evenOdd);
  void paintShading(Value shading);

  void showText(const char* text, size_t bytes);
  void endText();
  void drawImage(Value image);
  void drawInlineImage(Lexer& lexer);
  const ColorSpace* inlineSpace(size_t at);
  // Position of an inline image's value, 0 if it is missing.
  size_t findInline(const char* key, const char* longKey) const;
  void placeImage(ImageInfo& info, const OpenedStream& data, Value object);

  bool isHiddenLayer(Value layer) const;

  Vec<State> saved;
  size_t floor = 0;  // states of the callers, which Q must not touch
  Vec<Operand> operands;
  cpm::Text texts;
  Path path;
  Path textClip;
  int pendingClip = 0;  // 1: nonzero, 2: even-odd
  Matrix textMatrix, lineMatrix;
  Value resources;
  int depth = 0;
  int hidden = 0;  // marked-content levels inside a hidden layer
  Vec<bool> marks;
  bool uncolored = false;  // color operators are ignored
  bool onlyAlpha = false;  // everything is painted white, to collect coverage
};

Matrix matrixOf(Value array) {
  float m[6] = {1, 0, 0, 1, 0, 0};
  array.numbers(m, 6);
  return {m[0], m[1], m[2], m[3], m[4], m[5]};
}

void addRectangle(Path& path, const Matrix& matrix, float x1, float y1, float x2, float y2) {
  Point p[4];
  matrix.apply(x1, y1, p[0].x, p[0].y);
  matrix.apply(x2, y1, p[1].x, p[1].y);
  matrix.apply(x2, y2, p[2].x, p[2].y);
  matrix.apply(x1, y2, p[3].x, p[3].y);
  path.moveTo(p[0]);
  for (int i = 1; i < 4; i++) path.lineTo(p[i]);
  path.close();
}

void releasePath(Path& path) {
  path.points.release();
  path.tags.release();
  path.starts.release();
  path.closed.release();
}

void Interpreter::save() {
  if (saved.size >= MAX_STATES) cpm::fail(CPM_DAMAGED, "too many saved graphics states");
  retain(state.clip);
  saved.push(state);
}

void Interpreter::restore() {
  if (saved.size <= floor) return;
  release(state.clip);
  state = saved.back();
  --saved.size;
}

void Interpreter::restoreOwn() {
  release(state.clip);
  state = saved.back();
  --saved.size;
}

void Interpreter::setSpace(Color& color, const ColorSpace* space) {
  color.space = space;
  color.pattern = {};
  float initial[MAX_COMPONENTS] = {};
  space->initialColor(initial);
  color.gray = static_cast<uint8_t>(space->gray(initial) * 255 + 0.5f);
}

void Interpreter::setDeviceColor(Color& color, int components) {
  color.space = deviceSpace(components);
  color.pattern = {};
  float values[4];
  for (int i = 0; i < components; i++) values[i] = number(components - 1 - i);
  color.gray = static_cast<uint8_t>(color.space->gray(values) * 255 + 0.5f);
}

void Interpreter::setColor(Color& color) {
  const ColorSpace* space = color.space ? color.space : deviceSpace(1);
  size_t count = operands.size;
  if (space->kind == ColorSpace::Kind::Pattern) {
    color.pattern = resources["Pattern"][name()];
    if (count) --count;
    space = space->base;
    if (!space || !count) return;
  }
  float values[MAX_COMPONENTS] = {};
  for (size_t i = 0; i < count && i < MAX_COMPONENTS; i++) values[i] = operands[i].number;
  color.gray = static_cast<uint8_t>(space->gray(values) * 255 + 0.5f);
}

void Interpreter::setGraphicsState(Value values) {
  if (const Value v = values["LW"]) state.lineWidth = v.number(1);
  if (const Value v = values["LC"]) state.style.cap = v.integer();
  if (const Value v = values["LJ"]) state.style.join = v.integer();
  if (const Value v = values["ML"]) state.style.miterLimit = v.number(10);
  if (const Value v = values["ca"]) state.fillAlpha = clamp01(v.number(1));
  if (const Value v = values["CA"]) state.strokeAlpha = clamp01(v.number(1));
  if (const Value v = values["Font"]; v.size() == 2) {
    state.font = loadFont(v.at(0));
    state.size = v.at(1).number(1);
  }
  if (Value v = values["BM"]) {
    if (v.isArray()) v = v.at(0);
    state.multiply = v.isName("Multiply") || v.isName("Darken") || v.isName("ColorBurn");
  }
  if (const Value v = values["SMask"]) setSoftMask(v);
}

void Interpreter::setSoftMask(Value mask) {
  if (state.clip.soft && !--state.clip.soft->users) free(state.clip.soft);
  state.clip.soft = nullptr;
  const Value group = mask["G"];
  const int width = state.clip.right - state.clip.left;
  const int height = state.clip.bottom - state.clip.top;
  if (!group.isStream() || width <= 0 || height <= 0 || depth >= MAX_DEPTH) return;

  const bool alpha = mask.dict() && mask["S"].isName("Alpha");
  float backdrop = 0;
  if (const Value color = mask["BC"]) {
    float values[MAX_COMPONENTS] = {};
    color.numbers(values, MAX_COMPONENTS);
    const Value space = group["Group"]["CS"];
    backdrop = (space ? loadColorSpace(space, resources) : deviceSpace(color.size()))->gray(values);
  }
  const canvas::Target page = canvas::target;
  const size_t bytes = static_cast<size_t>(page.width) * page.height;
  canvas::target.gray = static_cast<uint8_t*>(malloc(bytes));
  memset(canvas::target.gray, alpha ? 0 : static_cast<int>(backdrop * 255 + 0.5f), bytes);

  save();
  const Clip area = {state.clip.left, state.clip.top, state.clip.right, state.clip.bottom, nullptr, nullptr};
  release(state.clip);
  state.clip = area;
  state.fillAlpha = state.strokeAlpha = state.groupAlpha = 1;
  state.multiply = false;
  state.fill = state.stroke = {};
  const bool before = onlyAlpha;
  onlyAlpha = alpha;
  drawForm(group, depth + 1);
  onlyAlpha = before;
  restoreOwn();

  auto* soft = static_cast<Mask*>(malloc(sizeof(Mask) + static_cast<size_t>(width) * height));
  *soft = {1, state.clip.left, state.clip.top, width, height};
  const Function* transfer = mask["TR"].isDict() ? loadFunction(mask["TR"]) : nullptr;
  uint8_t table[256];
  for (int i = 0; i < 256; i++) {
    const float in = i / 255.0f;
    float out[MAX_COMPONENTS] = {in};
    if (transfer) evaluate(*transfer, &in, 1, out);
    table[i] = static_cast<uint8_t>(clamp01(out[0]) * 255 + 0.5f);
  }
  for (int y = 0; y < height; y++) {
    const uint8_t* from = canvas::target.gray + static_cast<size_t>(y + soft->y) * page.width + soft->x;
    for (int x = 0; x < width; x++) soft->coverage[static_cast<size_t>(y) * width + x] = table[from[x]];
  }
  free(canvas::target.gray);
  canvas::target = page;
  state.clip.soft = soft;
}

// Makes the soft mask a part of the clip, so that a group can set its own.
void Interpreter::flattenSoftMask() {
  Clip& clip = state.clip;
  if (!clip.soft) return;
  const int width = clip.right - clip.left;
  const int height = clip.bottom - clip.top;
  Mask* merged = nullptr;
  if (width > 0 && height > 0) {
    merged = static_cast<Mask*>(malloc(sizeof(Mask) + static_cast<size_t>(width) * height));
    *merged = {1, clip.left, clip.top, width, height};
    const auto at = [](const Mask* mask, int x, int y) {
      return mask->coverage[static_cast<size_t>(y - mask->y) * mask->width + (x - mask->x)];
    };
    for (int y = 0; y < height; y++) {
      for (int x = 0; x < width; x++) {
        int value = at(clip.soft, x + clip.left, y + clip.top);
        if (clip.mask) value = value * at(clip.mask, x + clip.left, y + clip.top) / 255;
        merged->coverage[static_cast<size_t>(y) * width + x] = value;
      }
    }
  }
  release(clip);
  clip.mask = merged;
}

bool Interpreter::prepareShading(Value dictionary, const Matrix& matrix, Shading& shading) {
  shading.type = dictionary["ShadingType"].integer();
  if (shading.type < 1 || shading.type > 3) {
    cpm::logf("PDF shading type %d is not supported", shading.type);
    return false;
  }
  const Function* function = loadFunction(dictionary["Function"]);
  const ColorSpace* space = loadColorSpace(dictionary["ColorSpace"], resources);
  if (!function) return false;
  Matrix forward = matrix;
  if (shading.type == 1) {
    forward = matrixOf(dictionary["Matrix"]).then(matrix);
    dictionary["Domain"].numbers(shading.area, 4);
    shading.function = function;
    shading.space = space;
    return forward.invert(shading.toShading);
  }
  dictionary["Coords"].numbers(shading.coords, 6);
  dictionary["Domain"].numbers(shading.domain, 2);
  for (int i = 0; i < 2; i++) shading.extend[i] = dictionary["Extend"].at(i).boolean();
  for (int i = 0; i < 256; i++) {
    const float t = shading.domain[0] + (shading.domain[1] - shading.domain[0]) * i / 255;
    float color[MAX_COMPONENTS] = {};
    evaluate(*function, &t, 1, color);
    shading.shades[i] = static_cast<uint8_t>(space->gray(color) * 255 + 0.5f);
  }
  return forward.invert(shading.toShading);
}

Paint Interpreter::paint(const Color& color, float alpha, Shading& shading) {
  Paint result;
  result.gray = onlyAlpha ? 255 : color.gray;
  result.alpha = static_cast<uint8_t>(alpha * state.groupAlpha * 255 + 0.5f);
  result.multiply = state.multiply && !onlyAlpha;
  const Value pattern = color.pattern;
  if (pattern && !onlyAlpha) {
    if (pattern["PatternType"].integer() != 2) {
      result.gray = 128;  // strokes and text with tiles
    } else if (prepareShading(pattern["Shading"], matrixOf(pattern["Matrix"]).then(base), shading)) {
      result.shade = shadeAt;
      result.context = &shading;
    } else {
      result.gray = 200;
    }
  }
  return result;
}

void Interpreter::fillPath(const Path& shape, bool evenOdd) {
  if (hidden) return;
  if (state.fill.pattern && state.fill.pattern["PatternType"].integer() == 1) {
    drawTiles(state.fill.pattern, shape, evenOdd);
    return;
  }
  Shading shading;
  canvas::fill(shape, evenOdd, state.clip, paint(state.fill, state.fillAlpha, shading));
}

void Interpreter::strokePath(const Path& shape) {
  if (hidden) return;
  Shading shading;
  StrokeStyle style = state.style;
  const float scale = state.matrix.scale();
  style.width = state.lineWidth * scale;
  for (int i = 0; i < style.dashCount; i++) style.dash[i] *= scale;
  style.dashPhase *= scale;
  canvas::stroke(shape, style, state.clip, paint(state.stroke, state.strokeAlpha, shading));
}

void Interpreter::finishPath(bool fill, bool stroke, bool evenOdd) {
  if (fill) fillPath(path, evenOdd);
  if (stroke) strokePath(path);
  if (pendingClip) canvas::intersect(state.clip, path, pendingClip == 2);
  pendingClip = 0;
  path.clear();
}

void Interpreter::drawTiles(Value pattern, const Path& shape, bool evenOdd) {
  if (depth >= MAX_DEPTH || !pattern.isStream()) return;
  const Matrix matrix = matrixOf(pattern["Matrix"]).then(base);
  float box[4] = {};
  pattern["BBox"].numbers(box, 4);
  const float stepX = fabsf(pattern["XStep"].number());
  const float stepY = fabsf(pattern["YStep"].number());
  Matrix inverse;
  if (!(stepX > 0) || !(stepY > 0) || !matrix.invert(inverse)) return;

  save();
  canvas::intersect(state.clip, shape, evenOdd);
  const Clip& clip = state.clip;
  float left = 1e9f, right = -1e9f, bottom = 1e9f, top = -1e9f;
  for (int corner = 0; corner < 4; corner++) {
    float x, y;
    inverse.apply(corner & 1 ? clip.right : clip.left, corner & 2 ? clip.bottom : clip.top, x, y);
    left = fminf(left, x);
    right = fmaxf(right, x);
    bottom = fminf(bottom, y);
    top = fmaxf(top, y);
  }
  const float firstX = floorf((left - box[2]) / stepX), lastX = ceilf((right - box[0]) / stepX);
  const float firstY = floorf((bottom - box[3]) / stepY), lastY = ceilf((top - box[1]) / stepY);
  Vec<uint8_t> content;
  loadStream(pattern, content);
  Value inner = pattern["Resources"];
  if (!inner) inner = resources;

  const Path outerPath = path;
  path = {};
  const bool outerUncolored = uncolored;
  const Matrix outerBase = base;
  if (pattern["PaintType"].integer() == 2) uncolored = true;
  state.fill.pattern = {};
  state.stroke = state.fill;
  if (!uncolored) state.fill = state.stroke = {};
  const auto drawCell = [&](const Matrix& cell) {
    save();
    state.matrix = base = cell;
    Path edge;
    addRectangle(edge, cell, box[0], box[1], box[2], box[3]);
    canvas::intersect(state.clip, edge, false);
    releasePath(edge);
    if (state.clip.left < state.clip.right && state.clip.top < state.clip.bottom) {
      run(content.data, content.size, inner, depth + 1);
    }
    restoreOwn();
  };
  if (clip.left >= clip.right || clip.top >= clip.bottom) {
    // nothing to see
  } else if ((lastX - firstX) * (lastY - firstY) <= MAX_TILES) {
    for (float row = firstY; row <= lastY; row++) {
      for (float column = firstX; column <= lastX; column++) {
        drawCell(Matrix{1, 0, 0, 1, column * stepX, row * stepY}.then(matrix));
      }
    }
  } else {
    // One enlarged cell gives the average shade.
    constexpr int SIDE = 32;
    uint8_t cell[SIDE * SIDE];
    memset(cell, 255, sizeof(cell));
    const canvas::Target page = canvas::target;
    canvas::target = {cell, SIDE, SIDE};
    save();
    release(state.clip);
    state.clip = {0, 0, SIDE, SIDE};
    drawCell({SIDE / stepX, 0, 0, SIDE / stepY, -box[0] * SIDE / stepX, -box[1] * SIDE / stepY});
    restoreOwn();
    canvas::target = page;
    uint32_t sum = 0;
    for (const uint8_t value : cell) sum += value;
    Paint even;
    even.gray = sum / sizeof(cell);
    even.alpha = static_cast<uint8_t>(state.fillAlpha * state.groupAlpha * 255 + 0.5f);
    even.multiply = state.multiply;
    canvas::fillClip(clip, even);
  }
  content.release();
  releasePath(path);
  path = outerPath;
  uncolored = outerUncolored;
  base = outerBase;
  restoreOwn();
}

void Interpreter::paintShading(Value dictionary) {
  if (hidden) return;
  Shading shading;
  if (!prepareShading(dictionary, state.matrix, shading)) return;
  Paint paint;
  paint.alpha = static_cast<uint8_t>(state.fillAlpha * state.groupAlpha * 255 + 0.5f);
  paint.multiply = state.multiply;
  paint.shade = shadeAt;
  paint.context = &shading;
  canvas::fillClip(state.clip, paint);
}

void Interpreter::showText(const char* text, size_t bytes) {
  if (!state.font) return;
  Font& font = *state.font;
  const auto* at = reinterpret_cast<const uint8_t*>(text);
  const uint8_t* end = at + bytes;
  const bool fills = state.mode == 0 || state.mode == 2 || state.mode == 4 || state.mode == 6;
  const bool strokes = state.mode == 1 || state.mode == 2 || state.mode == 5 || state.mode == 6;
  Shading shading;
  Paint fill;
  if (fills) fill = paint(state.fill, state.fillAlpha, shading);
  Glyph glyph;
  while (nextGlyph(font, at, end, glyph)) {
    cpm::poll();
    const Matrix place =
        Matrix{state.size * state.stretch, 0, 0, state.size, 0, state.rise}.then(textMatrix).then(state.matrix);
    if (isType3(font)) {
      const Value program = type3Glyph(font, glyph.code);
      if (program.isStream() && !hidden && state.mode != 3 && depth < MAX_DEPTH) {
        Vec<uint8_t> content;
        loadStream(program, content);
        save();
        state.matrix = type3Matrix(font).then(place);
        const bool outerUncolored = uncolored;
        const Matrix outerText = textMatrix, outerLine = lineMatrix;
        const Path outerPath = path;
        path = {};
        Value inner = type3Resources(font);
        if (!inner) inner = resources;
        run(content.data, content.size, inner, depth + 1);
        releasePath(path);
        path = outerPath;
        textMatrix = outerText;
        lineMatrix = outerLine;
        uncolored = outerUncolored;
        content.release();
        restoreOwn();
      }
    } else if (!hidden) {
      if (fills) drawGlyph(font, glyph, place, state.clip, fill);
      if (strokes) {
        Path outline;
        addGlyphPath(font, glyph, place, outline);
        strokePath(outline);
        releasePath(outline);
      }
    }
    if (state.mode >= 4) addGlyphPath(font, glyph, place, textClip);
    const float advance =
        (glyph.width * state.size + state.charSpace + (glyph.space ? state.wordSpace : 0)) * state.stretch;
    textMatrix = Matrix{1, 0, 0, 1, advance, 0}.then(textMatrix);
  }
}

void Interpreter::endText() {
  if (state.mode >= 4) canvas::intersect(state.clip, textClip, false);
  textClip.clear();
}

void Interpreter::placeImage(ImageInfo& info, const OpenedStream& data, Value object) {
  const Matrix& m = state.matrix;
  float width = hypotf(m.a, m.b);
  float height = hypotf(m.c, m.d);
  width = fminf(fmaxf(ceilf(width), 1), info.width);
  height = fminf(fmaxf(ceilf(height), 1), info.height);
  const float excess = width * height / MAX_RASTER_PIXELS;
  if (excess > 1) {
    width /= sqrtf(excess);
    height /= sqrtf(excess);
  }
  Raster raster;
  if (!decodeImage(info, data, object, static_cast<int>(width), static_cast<int>(height), raster)) {
    releaseRaster(raster);
    // A light box shows that something is missing.
    if (info.stencil) return;
    Path box;
    addRectangle(box, m, 0, 0, 1, 1);
    Paint light;
    light.gray = 230;
    canvas::fill(box, false, state.clip, light);
    releasePath(box);
    return;
  }
  Value maskObject = object["SMask"];
  const bool soft = maskObject.isStream();
  if (!soft) maskObject = object["Mask"];
  if (!info.stencil && maskObject.isStream()) {
    ImageInfo maskInfo;
    maskInfo.width = maskObject["Width"].integer();
    maskInfo.height = maskObject["Height"].integer();
    maskInfo.bits = maskObject["BitsPerComponent"].integer(soft ? 8 : 1);
    maskInfo.stencil = !soft;
    maskInfo.space = deviceSpace(1);
    maskInfo.hasDecode = maskObject["Decode"].numbers(maskInfo.decode, 8) >= 2;
    const OpenedStream maskData = openStream(maskObject);
    Raster mask;
    if (decodeImage(maskInfo, maskData, maskObject, static_cast<int>(fmaxf(ceilf(hypotf(m.a, m.b)), 1)),
                    static_cast<int>(fmaxf(ceilf(hypotf(m.c, m.d)), 1)), mask)) {
      applyAlpha(raster, mask);
    }
    releaseRaster(mask);
  }
  Shading shading;
  Paint paint = this->paint(state.fill, state.fillAlpha, shading);
  if (!info.stencil) paint.shade = nullptr;
  if (onlyAlpha && !info.stencil) memset(raster.gray, 255, static_cast<size_t>(raster.width) * raster.height);
  drawRaster(raster, info.stencil, m, state.clip, paint);
  releaseRaster(raster);
}

void Interpreter::drawImage(Value image) {
  if (hidden) return;
  ImageInfo info;
  info.width = image["Width"].integer();
  info.height = image["Height"].integer();
  info.bits = image["BitsPerComponent"].integer(8);
  info.stencil = image["ImageMask"].boolean();
  info.hasDecode = image["Decode"].numbers(info.decode, 8) >= 2;
  const Value space = image["ColorSpace"];
  if (!info.stencil && space) info.space = loadColorSpace(space, resources);
  if (state.clip.left >= state.clip.right || state.clip.top >= state.clip.bottom) return;
  const OpenedStream data = openStream(image);
  if (!info.space) info.space = deviceSpace(data.codec == Codec::Jpeg ? 3 : 1);
  placeImage(info, data, image);
}

void Interpreter::finish() {
  saved.release();
  operands.release();
  texts.release();
  releasePath(path);
  releasePath(textClip);
  marks.release();
}

size_t Interpreter::findInline(const char* key, const char* longKey) const {
  for (size_t i = 0; i + 1 < operands.size; i++) {
    if (!strcmp(nameAt(i), key) || !strcmp(nameAt(i), longKey)) return i + 1;
    int nesting = 0;
    do {  // skips the value
      const Token::Kind kind = operands[++i].kind;
      if (kind == Token::ArrayBegin || kind == Token::DictBegin) ++nesting;
      if (kind == Token::ArrayEnd || kind == Token::DictEnd) --nesting;
    } while (nesting > 0 && i + 1 < operands.size);
  }
  return 0;
}

const ColorSpace* Interpreter::inlineSpace(size_t at) {
  if (!at) return deviceSpace(1);
  const auto named = [this](const char* name) -> const ColorSpace* {
    if (!strcmp(name, "G") || !strcmp(name, "DeviceGray")) return deviceSpace(1);
    if (!strcmp(name, "RGB") || !strcmp(name, "DeviceRGB")) return deviceSpace(3);
    if (!strcmp(name, "CMYK") || !strcmp(name, "DeviceCMYK")) return deviceSpace(4);
    return loadColorSpace(resources["ColorSpace"][name], resources);
  };
  if (operands[at].kind != Token::ArrayBegin) return named(nameAt(at));
  if (at + 4 >= operands.size || *nameAt(at + 1) != 'I') return deviceSpace(1);
  auto* space = pageNew<ColorSpace>();
  space->kind = ColorSpace::Kind::Indexed;
  space->base = named(nameAt(at + 2));
  const Operand& colors = operands[at + 4];
  const int parts = space->base->components;
  if (colors.kind != Token::String || !parts) return deviceSpace(1);
  space->paletteSize = colors.length / parts < 256 ? colors.length / parts : 256;
  space->palette = static_cast<uint8_t*>(pageAlloc(space->paletteSize + 1));
  for (int i = 0; i < space->paletteSize; i++) {
    float color[MAX_COMPONENTS];
    for (int c = 0; c < parts; c++) color[c] = static_cast<uint8_t>(texts[colors.text + i * parts + c]) / 255.0f;
    space->palette[i] = static_cast<uint8_t>(space->base->gray(color) * 255 + 0.5f);
  }
  return space;
}

// Called at ID, with the image's dictionary as operands.
void Interpreter::drawInlineImage(Lexer& lexer) {
  const auto integer = [this](const char* key, const char* longKey, int fallback) {
    const size_t at = findInline(key, longKey);
    return at ? static_cast<int>(operands[at].number) : fallback;
  };
  ImageInfo info;
  info.width = integer("W", "Width", 0);
  info.height = integer("H", "Height", 0);
  info.stencil = integer("IM", "ImageMask", 0);
  info.bits = info.stencil ? 1 : integer("BPC", "BitsPerComponent", 8);
  info.space = info.stencil ? deviceSpace(1) : inlineSpace(findInline("CS", "ColorSpace"));
  if (const size_t decode = findInline("D", "Decode")) {
    for (size_t i = 0; i < 8 && decode + 1 + i < operands.size; i++) info.decode[i] = operands[decode + 1 + i].number;
    info.hasDecode = true;
  }
  FaxOptions fax;
  fax.k = integer("K", "K", 0);
  fax.columns = integer("Columns", "Columns", 1728);
  fax.blackIs1 = integer("BlackIs1", "BlackIs1", 0);
  fax.byteAligned = integer("EncodedByteAlign", "EncodedByteAlign", 0);
  if (const size_t parameters = findInline("DP", "DecodeParms")) {
    for (size_t i = parameters; i + 1 < operands.size; i++) {
      const int value = static_cast<int>(operands[i + 1].number);
      if (!strcmp(nameAt(i), "K")) fax.k = value;
      if (!strcmp(nameAt(i), "Columns")) fax.columns = value;
      if (!strcmp(nameAt(i), "BlackIs1")) fax.blackIs1 = value;
      if (!strcmp(nameAt(i), "EncodedByteAlign")) fax.byteAligned = value;
    }
  }
  info.fax = &fax;
  const char* filters[4];
  size_t filterCount = 0;
  if (size_t at = findInline("F", "Filter")) {
    if (operands[at].kind == Token::ArrayBegin) ++at;
    while (filterCount < 4 && *nameAt(at)) filters[filterCount++] = nameAt(at++);
  }

  // One white space follows ID. The end is known for plain data, else it is the next EI between spaces.
  const auto isSpace = [](char c) { return c == ' ' || c == '\n' || c == '\r' || c == '\t' || c == '\0'; };
  const char* start = lexer.at < lexer.end ? lexer.at + 1 : lexer.end;
  const char* end = start;
  if (!filterCount && info.width > 0 && info.height > 0 && info.bits > 0) {
    const size_t bytes = (static_cast<size_t>(info.width) * info.space->components * info.bits + 7) / 8 * info.height;
    end = bytes < static_cast<size_t>(lexer.end - start) ? start + bytes : lexer.end;
  }
  const char* next = end;
  while (next + 2 < lexer.end &&
         !(isSpace(next[0]) && next[1] == 'E' && next[2] == 'I' && (next + 3 == lexer.end || isSpace(next[3])))) {
    ++next;
  }
  if (filterCount) end = next;
  lexer.at = next + 3 < lexer.end ? next + 3 : lexer.end;
  if (hidden || info.width < 1 || info.height < 1) return;
  const OpenedStream data = openMemory(reinterpret_cast<const uint8_t*>(start), end - start, filters, filterCount);
  placeImage(info, data, {});
}

bool Interpreter::isHiddenLayer(Value layer) const {
  const Value config = Value(file->root_obj)["OCProperties"]["D"];
  if (!layer || !config) return false;
  if (const Value members = layer["OCGs"]) {  // a membership: visible if any layer is
    if (!members.isArray()) return isHiddenLayer(members);
    for (size_t i = 0; i < members.size(); i++) {
      if (!isHiddenLayer(members.at(i))) return false;
    }
    return members.size();
  }
  const auto lists = [&](const char* key) {
    const Value list = config[key];
    for (size_t i = 0; i < list.size(); i++) {
      if (list.at(i) == layer) return true;
    }
    return false;
  };
  return config["BaseState"].isName("OFF") ? !lists("ON") : lists("OFF");
}

void Interpreter::drawForm(Value form, int newDepth) {
  if (newDepth >= MAX_DEPTH || hidden || isHiddenLayer(form["OC"])) return;
  Vec<uint8_t> content;
  loadStream(form, content);
  save();
  const Matrix outerBase = base;
  const Matrix outerText = textMatrix, outerLine = lineMatrix;
  state.matrix = matrixOf(form["Matrix"]).then(state.matrix);
  base = state.matrix;
  float box[4];
  if (form["BBox"].numbers(box, 4) == 4) {
    Path edge;
    addRectangle(edge, state.matrix, box[0], box[1], box[2], box[3]);
    canvas::intersect(state.clip, edge, false);
    releasePath(edge);
  }
  if (form["Group"]) {
    flattenSoftMask();
    state.groupAlpha *= state.fillAlpha;
    state.fillAlpha = state.strokeAlpha = 1;
  }
  const Path outerPath = path;
  path = {};
  Value inner = form["Resources"];
  if (!inner) inner = resources;
  if (state.clip.left < state.clip.right && state.clip.top < state.clip.bottom) {
    run(content.data, content.size, inner, newDepth);
  }
  releasePath(path);
  path = outerPath;
  base = outerBase;
  textMatrix = outerText;
  lineMatrix = outerLine;
  content.release();
  restoreOwn();
}

// The appearance's box is moved and scaled onto the annotation's rectangle.
void Interpreter::drawAnnotation(Value annotation) {
  const int flags = annotation["F"].integer();
  if (flags & (1 << 1 | 1 << 5) || annotation["Subtype"].isName("Popup")) return;  // hidden, no view
  Value look = annotation["AP"]["N"];
  if (look && !look.isStream()) look = look[annotation["AS"].name()];
  float box[4], area[4];
  if (!look.isStream() || look["BBox"].numbers(box, 4) != 4 || annotation["Rect"].numbers(area, 4) != 4) return;
  const Matrix matrix = matrixOf(look["Matrix"]);
  float left = 1e9f, right = -1e9f, bottom = 1e9f, top = -1e9f;
  for (int corner = 0; corner < 4; corner++) {
    float x, y;
    matrix.apply(box[corner & 1 ? 2 : 0], box[corner & 2 ? 3 : 1], x, y);
    left = fminf(left, x);
    right = fmaxf(right, x);
    bottom = fminf(bottom, y);
    top = fmaxf(top, y);
  }
  if (!(right > left) || !(top > bottom)) return;
  const float scaleX = fabsf(area[2] - area[0]) / (right - left);
  const float scaleY = fabsf(area[3] - area[1]) / (top - bottom);
  save();
  if (annotation["Subtype"].isName("Highlight")) state.multiply = true;
  state.matrix =
      Matrix{scaleX, 0, 0, scaleY, fminf(area[0], area[2]) - left * scaleX, fminf(area[1], area[3]) - bottom * scaleY}
          .then(state.matrix);
  drawForm(look, 1);
  restoreOwn();
}

void Interpreter::run(const uint8_t* data, size_t bytes, Value newResources, int newDepth) {
  const Value outerResources = resources;
  const int outerDepth = depth;
  const size_t outerFloor = floor;
  const size_t outerMarks = marks.size;
  const int outerHidden = hidden;
  resources = newResources;
  depth = newDepth;
  floor = saved.size;
  operands.clear();
  texts.clear();

  Lexer lexer(data, bytes);
  Token token;
  while (lexer.next(token)) {
    cpm::poll();
    if (token.kind != Token::Operator || token.is("true") || token.is("false") || token.is("null")) {
      if (operands.size >= MAX_OPERANDS) continue;
      Operand operand{token.kind, token.number, static_cast<uint32_t>(texts.size), token.length};
      if (token.kind == Token::Operator) {
        operand = {Token::Number, token.is("true") ? 1.0f : 0.0f, 0, 0};
      } else if (token.kind == Token::Name || token.kind == Token::String) {
        texts.append(token.text, token.length);
        texts.push('\0');
      }
      operands.push(operand);
      continue;
    }
    uint32_t packed = 0;
    if (token.length <= 3) {
      for (uint32_t i = 0; i < token.length; i++) packed = packed << 8 | static_cast<uint8_t>(token.text[i]);
    }
    if (packed) execute(packed, lexer);
    operands.clear();
    texts.clear();
  }
  while (saved.size > floor) restore();
  resources = outerResources;
  depth = outerDepth;
  floor = outerFloor;
  marks.size = outerMarks;
  hidden = outerHidden;
}

void Interpreter::execute(uint32_t name, Lexer& lexer) {
  const auto nextLine = [this](float x, float y) {
    lineMatrix = Matrix{1, 0, 0, 1, x, y}.then(lineMatrix);
    textMatrix = lineMatrix;
  };
  const auto showLast = [this] {
    if (!operands.size || operands.back().kind != Token::String) return;
    // A Type 3 glyph runs its own operators, which reuse the buffer.
    if (state.font && isType3(*state.font)) {
      cpm::Text copy;
      copy.append(texts.data + operands.back().text, operands.back().length);
      showText(copy.data, copy.size);
      copy.release();
    } else {
      showText(texts.data + operands.back().text, operands.back().length);
    }
  };
  switch (name) {
    // Graphics state
    case op("q"):
      save();
      break;
    case op("Q"):
      restore();
      break;
    case op("cm"):
      state.matrix = matrixOperand().then(state.matrix);
      break;
    case op("w"):
      state.lineWidth = number(0);
      break;
    case op("J"):
      state.style.cap = static_cast<int>(number(0));
      break;
    case op("j"):
      state.style.join = static_cast<int>(number(0));
      break;
    case op("M"):
      state.style.miterLimit = number(0);
      break;
    case op("d"): {
      int count = 0;
      for (const Operand& operand : operands) {
        if (operand.kind == Token::ArrayEnd) break;
        if (operand.kind == Token::Number && count < 8) state.style.dash[count++] = fmaxf(operand.number, 0);
      }
      state.style.dashCount = count;
      state.style.dashPhase = number(0);
      break;
    }
    case op("gs"):
      setGraphicsState(resources["ExtGState"][this->name()]);
      break;

    // Paths
    case op("m"):
      path.moveTo(point(0));
      break;
    case op("l"):
      path.lineTo(point(0));
      break;
    case op("c"):
      path.curveTo(point(4), point(2), point(0));
      break;
    case op("v"):
      if (path.empty()) break;
      path.curveTo(path.points.back(), point(2), point(0));
      break;
    case op("y"):
      path.curveTo(point(2), point(0), point(0));
      break;
    case op("h"):
      path.close();
      break;
    case op("re"):
      addRectangle(path, state.matrix, number(3), number(2), number(3) + number(1), number(2) + number(0));
      break;
    case op("s"):
      path.close();
      finishPath(false, true, false);
      break;
    case op("S"):
      finishPath(false, true, false);
      break;
    case op("f"):
    case op("F"):
      finishPath(true, false, false);
      break;
    case op("f*"):
      finishPath(true, false, true);
      break;
    case op("b"):
      path.close();
      finishPath(true, true, false);
      break;
    case op("B"):
      finishPath(true, true, false);
      break;
    case op("b*"):
      path.close();
      finishPath(true, true, true);
      break;
    case op("B*"):
      finishPath(true, true, true);
      break;
    case op("n"):
      finishPath(false, false, false);
      break;
    case op("W"):
      pendingClip = 1;
      break;
    case op("W*"):
      pendingClip = 2;
      break;
    case op("sh"):
      paintShading(resources["Shading"][this->name()]);
      break;

    // Colors
    case op("g"):
    case op("rg"):
    case op("k"):
      if (!uncolored) setDeviceColor(state.fill, name == op("g") ? 1 : name == op("rg") ? 3 : 4);
      break;
    case op("G"):
    case op("RG"):
    case op("K"):
      if (!uncolored) setDeviceColor(state.stroke, name == op("G") ? 1 : name == op("RG") ? 3 : 4);
      break;
    case op("cs"):
    case op("CS"):
      if (!uncolored) {
        // Only the name is given, which loadColorSpace() cannot take by itself.
        const char* wanted = this->name();
        const ColorSpace* space = deviceSpace(!strcmp(wanted, "DeviceRGB") ? 3 : !strcmp(wanted, "DeviceCMYK") ? 4 : 1);
        if (const Value named = resources["ColorSpace"][wanted]) {
          space = loadColorSpace(named, resources);
        } else if (!strcmp(wanted, "Pattern")) {
          auto* pattern = pageNew<ColorSpace>();
          pattern->kind = ColorSpace::Kind::Pattern;
          pattern->components = 0;
          space = pattern;
        }
        setSpace(name == op("cs") ? state.fill : state.stroke, space);
      }
      break;
    case op("sc"):
    case op("scn"):
      if (!uncolored) setColor(state.fill);
      break;
    case op("SC"):
    case op("SCN"):
      if (!uncolored) setColor(state.stroke);
      break;

    // Text
    case op("BT"):
      textMatrix = lineMatrix = {};
      break;
    case op("ET"):
      endText();
      break;
    case op("Tc"):
      state.charSpace = number(0);
      break;
    case op("Tw"):
      state.wordSpace = number(0);
      break;
    case op("Tz"):
      state.stretch = number(0) / 100;
      break;
    case op("TL"):
      state.leading = number(0);
      break;
    case op("Ts"):
      state.rise = number(0);
      break;
    case op("Tr"):
      state.mode = static_cast<int>(number(0));
      break;
    case op("Tf"): {
      const Value font = resources["Font"][this->name(1)];
      if (font.isDict()) state.font = loadFont(font);
      state.size = number(0);
      break;
    }
    case op("Td"):
      nextLine(number(1), number(0));
      break;
    case op("TD"):
      state.leading = -number(0);
      nextLine(number(1), number(0));
      break;
    case op("Tm"):
      textMatrix = lineMatrix = matrixOperand();
      break;
    case op("T*"):
      nextLine(0, -state.leading);
      break;
    case op("Tj"):
      showLast();
      break;
    case op("\""):
      state.wordSpace = number(2);
      state.charSpace = number(1);
      [[fallthrough]];
    case op("'"):
      nextLine(0, -state.leading);
      showLast();
      break;
    case op("TJ"): {
      const Vec<Operand> items = operands;  // see showLast()
      const cpm::Text strings = texts;
      operands = {};
      texts = {};
      for (const Operand& item : items) {
        if (item.kind == Token::Number) {
          const float move = -item.number / 1000 * state.size * state.stretch;
          textMatrix = Matrix{1, 0, 0, 1, move, 0}.then(textMatrix);
        } else if (item.kind == Token::String) {
          showText(strings.data + item.text, item.length);
        }
      }
      operands.release();
      texts.release();
      operands = items;
      texts = strings;
      break;
    }
    case op("d1"):
      uncolored = true;
      break;

    // Objects
    case op("Do"): {
      const Value object = resources["XObject"][this->name()];
      if (isHiddenLayer(object["OC"])) break;
      if (object["Subtype"].isName("Image")) {
        drawImage(object);
      } else if (object.isStream()) {
        drawForm(object, depth + 1);
      }
      break;
    }
    case op("ID"):
      drawInlineImage(lexer);
      break;
    case op("BMC"):
    case op("BDC"): {
      const bool layer =
          name == op("BDC") && !strcmp(this->name(1), "OC") && isHiddenLayer(resources["Properties"][this->name()]);
      marks.push(layer);
      hidden += layer;
      break;
    }
    case op("EMC"):
      if (marks.size) hidden -= marks[--marks.size];
      break;
    default:
      break;
  }
}

}  // namespace

void drawPage(Value page, const Matrix& matrix) {
  Vec<uint8_t> content;
  const Value contents = page["Contents"];
  if (contents.isArray()) {
    for (size_t i = 0; i < contents.size(); i++) {
      loadStream(contents.at(i), content);
      content.push('\n');
    }
  } else {
    loadStream(contents, content);
  }
  // An interpreter owns a few buffers that a failed call leaves to the shutdown.
  auto* interpreter = cpm::create<Interpreter>();
  interpreter->state.matrix = interpreter->base = matrix;
  interpreter->state.clip.right = canvas::target.width;
  interpreter->state.clip.bottom = canvas::target.height;
  interpreter->state.fill.space = interpreter->state.stroke.space = deviceSpace(1);
  const State initial = interpreter->state;
  interpreter->run(content.data, content.size, inherited(page, "Resources"), 0);
  content.release();
  const Value annotations = page["Annots"];
  for (size_t i = 0; i < annotations.size(); i++) {
    release(interpreter->state.clip);
    interpreter->state = initial;
    interpreter->drawAnnotation(annotations.at(i));
  }
  release(interpreter->state.clip);
  interpreter->finish();
  free(interpreter);
}

}  // namespace pdf
