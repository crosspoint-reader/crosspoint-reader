#include "Color.h"

#include <ctype.h>
#include <math.h>

namespace pdf {

float clamp01(float value) { return value > 0 ? value < 1 ? value : 1 : 0; }

struct Function {
  int type = 2;
  int inputs = 1;
  int outputs = 1;
  float domain[2 * 8] = {0, 1};
  float range[2 * MAX_COMPONENTS];
  bool hasRange = false;
  // Type 0
  int size[8];
  float encode[2 * 8];
  float decode[2 * MAX_COMPONENTS];
  uint8_t* samples = nullptr;  // 8 bits each
  // Type 2
  float c0[MAX_COMPONENTS];
  float c1[MAX_COMPONENTS];
  float exponent = 1;
  // Type 3, and an array of one-result functions (type -1)
  Function** parts = nullptr;
  int partCount = 0;
  float* bounds = nullptr;
  float* partEncode = nullptr;
  // Type 4
  struct Step* program = nullptr;
  int programSize = 0;
};

// One instruction of a type 4 function. A block is skipped by jumping over it.
struct Step {
  uint8_t code;  // index in OPERATORS, or one of the values below
  float number;
  int target;
};

namespace {

using cpm::Vec;

constexpr int MAX_NESTING = 8;
constexpr int STACK_SIZE = 100;
constexpr int MAX_PROGRAM = 4096;

constexpr const char* OPERATORS[] = {"abs",   "add",   "and", "atan", "bitshift", "ceiling", "copy",     "cos",
                                     "cvi",   "cvr",   "div", "dup",  "eq",       "exch",    "exp",      "false",
                                     "floor", "ge",    "gt",  "idiv", "index",    "le",      "ln",       "log",
                                     "lt",    "mod",   "mul", "ne",   "neg",      "not",     "or",       "pop",
                                     "roll",  "round", "sin", "sqrt", "sub",      "true",    "truncate", "xor"};
constexpr int OPERATOR_COUNT = sizeof(OPERATORS) / sizeof(OPERATORS[0]);
enum : uint8_t { PUSH = 100, JUMP_IF_FALSE, JUMP };

float clampTo(float value, float a, float b) { return value < a ? a : value > b ? b : value; }

// Compiles "{ ... }". Blocks end in "if" or "ifelse", which become jumps.
struct Compiler {
  const char* at;
  const char* end;
  Vec<Step> steps;

  void emit(uint8_t code, float number = 0) {
    if (steps.size >= MAX_PROGRAM) cpm::fail(CPM_DAMAGED, "PDF function is too long");
    steps.push({code, number, 0});
  }
  bool block(int depth) {
    if (depth > MAX_NESTING) return false;
    size_t firstBlock = SIZE_MAX;
    size_t secondBlock = SIZE_MAX;
    while (at < end) {
      if (isspace(static_cast<unsigned char>(*at))) {
        ++at;
        continue;
      }
      if (*at == '}') {
        ++at;
        return true;
      }
      if (*at == '{') {
        ++at;
        (firstBlock == SIZE_MAX ? firstBlock : secondBlock) = steps.size;
        emit(JUMP_IF_FALSE);
        if (!block(depth + 1)) return false;
        emit(JUMP);
        steps.back().target = steps.size;
        continue;
      }
      const char* word = at;
      while (at < end && !isspace(static_cast<unsigned char>(*at)) && *at != '{' && *at != '}') ++at;
      char name[24];
      const size_t length = at - word < 23 ? at - word : 23;
      memcpy(name, word, length);
      name[length] = '\0';
      if (!strcmp(name, "if") && firstBlock != SIZE_MAX) {
        steps[firstBlock].target = steps.size;
        firstBlock = SIZE_MAX;
      } else if (!strcmp(name, "ifelse") && secondBlock != SIZE_MAX) {
        // The condition was tested at the first block, so the second one is entered by the failed test.
        steps[firstBlock].target = secondBlock + 1;
        steps[secondBlock - 1].target = steps.size;
        firstBlock = secondBlock = SIZE_MAX;
      } else if (isdigit(static_cast<unsigned char>(*name)) || *name == '-' || *name == '.' || *name == '+') {
        emit(PUSH, strtof(name, nullptr));
      } else {
        int code = 0;
        while (code < OPERATOR_COUNT && strcmp(OPERATORS[code], name)) ++code;
        if (code == OPERATOR_COUNT) return false;
        emit(code);
      }
    }
    return depth == 0;
  }
};

int runProgram(const Function& function, const float* in, int inputs, float* out) {
  float stack[STACK_SIZE];
  int top = 0;
  for (int i = 0; i < inputs; i++) stack[top++] = in[i];
  for (int at = 0; at < function.programSize; at++) {
    const Step& step = function.program[at];
    if (step.code == PUSH) {
      if (top == STACK_SIZE) return 0;
      stack[top++] = step.number;
      continue;
    }
    if (step.code == JUMP) {
      at = step.target - 1;
      continue;
    }
    if (step.code == JUMP_IF_FALSE) {
      if (!top) return 0;
      if (stack[--top] == 0) at = step.target - 1;
      continue;
    }
    const char* name = OPERATORS[step.code];
    const auto is = [name](const char* expected) { return !strcmp(name, expected); };
    if (is("true") || is("false")) {
      if (top == STACK_SIZE) return 0;
      stack[top++] = is("true");
      continue;
    }
    if (!top) return 0;
    float& a = stack[top - 1];
    constexpr float DEGREES = 57.29577951f;
    if (is("abs")) {
      a = fabsf(a);
    } else if (is("ceiling")) {
      a = ceilf(a);
    } else if (is("floor")) {
      a = floorf(a);
    } else if (is("round")) {
      a = floorf(a + 0.5f);
    } else if (is("truncate") || is("cvi")) {
      a = truncf(a);
    } else if (is("cvr")) {
    } else if (is("neg")) {
      a = -a;
    } else if (is("not")) {
      a = a == 0;
    } else if (is("sqrt")) {
      a = a > 0 ? sqrtf(a) : 0;
    } else if (is("sin")) {
      a = sinf(a / DEGREES);
    } else if (is("cos")) {
      a = cosf(a / DEGREES);
    } else if (is("ln")) {
      a = a > 0 ? logf(a) : 0;
    } else if (is("log")) {
      a = a > 0 ? log10f(a) : 0;
    } else if (is("pop")) {
      --top;
    } else if (is("dup")) {
      if (top == STACK_SIZE) return 0;
      stack[top] = a;
      ++top;
    } else if (is("index")) {
      const int depth = static_cast<int>(a);
      if (depth < 0 || depth > top - 2) return 0;
      a = stack[top - 2 - depth];
    } else if (is("copy")) {
      const int count = static_cast<int>(a);
      --top;
      if (count < 0 || count > top || top + count > STACK_SIZE) return 0;
      memcpy(stack + top, stack + top - count, count * sizeof(float));
      top += count;
    } else {
      if (top < 2) return 0;
      const float b = stack[--top];
      float& x = stack[top - 1];
      if (is("add")) {
        x += b;
      } else if (is("sub")) {
        x -= b;
      } else if (is("mul")) {
        x *= b;
      } else if (is("div")) {
        x = b != 0 ? x / b : 0;
      } else if (is("idiv")) {
        x = b != 0 ? truncf(x / b) : 0;
      } else if (is("mod")) {
        x = b != 0 ? fmodf(x, b) : 0;
      } else if (is("exp")) {
        x = powf(x, b);
      } else if (is("atan")) {
        x = atan2f(x, b) * DEGREES;
        if (x < 0) x += 360;
      } else if (is("exch")) {
        const float swap = x;
        x = b;
        stack[top++] = swap;
      } else if (is("eq")) {
        x = x == b;
      } else if (is("ne")) {
        x = x != b;
      } else if (is("gt")) {
        x = x > b;
      } else if (is("ge")) {
        x = x >= b;
      } else if (is("lt")) {
        x = x < b;
      } else if (is("le")) {
        x = x <= b;
      } else if (is("and")) {
        x = static_cast<int>(x) & static_cast<int>(b);
      } else if (is("or")) {
        x = static_cast<int>(x) | static_cast<int>(b);
      } else if (is("xor")) {
        x = static_cast<int>(x) ^ static_cast<int>(b);
      } else if (is("bitshift")) {
        const int shift = static_cast<int>(clampTo(b, -31, 31));
        x = shift >= 0 ? static_cast<uint32_t>(x) << shift : static_cast<uint32_t>(x) >> -shift;
      } else if (is("roll")) {
        const int count = static_cast<int>(x);
        --top;
        if (count < 0 || count > top) return 0;
        if (!count) continue;
        int turn = static_cast<int>(b) % count;
        if (turn < 0) turn += count;
        float moved[STACK_SIZE];
        float* first = stack + top - count;
        for (int i = 0; i < count; i++) moved[(i + turn) % count] = first[i];
        memcpy(first, moved, count * sizeof(float));
      }
    }
  }
  const int results = top < function.outputs ? top : function.outputs;
  memcpy(out, stack + top - results, results * sizeof(float));
  return results;
}

// Linear in the first input, nearest in the others.
void sample(const Function& function, const float* in, float* out) {
  int first = 0;
  int stride = 1;
  float fraction = 0;
  bool atEnd = true;
  for (int i = 0; i < function.inputs; i++) {
    const float low = function.domain[i * 2];
    const float high = function.domain[i * 2 + 1];
    const float position = high > low ? (clampTo(in[i], low, high) - low) / (high - low) : 0;
    const float e = clampTo(function.encode[i * 2] + position * (function.encode[i * 2 + 1] - function.encode[i * 2]),
                            0, static_cast<float>(function.size[i] - 1));
    const int index = static_cast<int>(i ? e + 0.5f : e);
    if (!i) {
      fraction = e - index;
      atEnd = index + 1 >= function.size[0];
    }
    first += index * stride;
    stride *= function.size[i];
  }
  for (int j = 0; j < function.outputs; j++) {
    const float a = function.samples[first * function.outputs + j];
    const float b = atEnd ? a : function.samples[(first + 1) * function.outputs + j];
    const float value = (a + (b - a) * fraction) / 255;
    out[j] = function.decode[j * 2] + value * (function.decode[j * 2 + 1] - function.decode[j * 2]);
  }
}

bool loadSamples(Value value, Function& function) {
  if (!function.hasRange || value["Size"].size() < static_cast<size_t>(function.inputs)) return false;
  size_t total = function.outputs;
  for (int i = 0; i < function.inputs; i++) {
    function.size[i] = value["Size"].at(i).integer();
    if (function.size[i] < 1 || total > (1 << 20) / static_cast<size_t>(function.size[i])) return false;
    total *= function.size[i];
    function.encode[i * 2] = 0;
    function.encode[i * 2 + 1] = function.size[i] - 1;
  }
  value["Encode"].numbers(function.encode, function.inputs * 2);
  memcpy(function.decode, function.range, sizeof(function.decode));
  value["Decode"].numbers(function.decode, function.outputs * 2);
  const int bits = value["BitsPerSample"].integer(8);
  Vec<uint8_t> data;
  loadStream(value, data);
  if (bits < 1 || bits > 32 || data.size < (total * bits + 7) / 8) {
    data.release();
    return false;
  }
  function.samples = static_cast<uint8_t*>(pageAlloc(total));
  size_t bit = 0;
  for (size_t i = 0; i < total; i++, bit += bits) {
    if (bits >= 8) {
      function.samples[i] = data[bit / 8];  // the top byte is precise enough for gray
    } else {
      const int raw = data[bit / 8] >> (8 - bits - bit % 8) & ((1 << bits) - 1);
      function.samples[i] = raw * 255 / ((1 << bits) - 1);
    }
  }
  data.release();
  return true;
}

}  // namespace

Function* loadFunction(Value value, int depth) {
  if (depth > MAX_NESTING || !value) return nullptr;
  auto* function = pageNew<Function>();
  if (value.isArray()) {
    function->type = -1;
    function->partCount = value.size() < MAX_COMPONENTS ? value.size() : MAX_COMPONENTS;
    function->outputs = function->partCount;
    function->parts = static_cast<Function**>(pageAlloc(function->partCount * sizeof(Function*)));
    for (int i = 0; i < function->partCount; i++) {
      if (!(function->parts[i] = loadFunction(value.at(i), depth + 1))) return nullptr;
    }
    return function;
  }
  function->type = value["FunctionType"].integer(-2);
  function->inputs = value["Domain"].size() / 2;
  if (function->inputs < 1 || function->inputs > 8) return nullptr;
  value["Domain"].numbers(function->domain, 16);
  const size_t ranges = value["Range"].numbers(function->range, 2 * MAX_COMPONENTS);
  if (ranges > 2 * MAX_COMPONENTS) return nullptr;
  function->hasRange = ranges >= 2;
  if (function->hasRange) function->outputs = ranges / 2;

  switch (function->type) {
    case 0:
      return loadSamples(value, *function) ? function : nullptr;
    case 2: {
      function->c0[0] = 0;
      function->c1[0] = 1;
      const size_t count = value["C0"].numbers(function->c0, MAX_COMPONENTS);
      value["C1"].numbers(function->c1, MAX_COMPONENTS);
      function->outputs = count < 1 ? 1 : count > MAX_COMPONENTS ? MAX_COMPONENTS : count;
      function->exponent = value["N"].number(1);
      return function;
    }
    case 3: {
      const Value parts = value["Functions"];
      function->partCount = parts.size();
      if (!function->partCount || value["Bounds"].size() + 1 < parts.size()) return nullptr;
      function->parts = static_cast<Function**>(pageAlloc(parts.size() * sizeof(Function*)));
      function->bounds = static_cast<float*>(pageAlloc(parts.size() * sizeof(float)));
      function->partEncode = static_cast<float*>(pageAlloc(parts.size() * 2 * sizeof(float)));
      value["Bounds"].numbers(function->bounds, parts.size());
      value["Encode"].numbers(function->partEncode, parts.size() * 2);
      for (size_t i = 0; i < parts.size(); i++) {
        if (!(function->parts[i] = loadFunction(parts.at(i), depth + 1))) return nullptr;
      }
      function->outputs = function->parts[0]->outputs;
      return function;
    }
    case 4: {
      Vec<uint8_t> source;
      loadStream(value, source);
      Compiler compiler{reinterpret_cast<const char*>(source.begin()), reinterpret_cast<const char*>(source.end()), {}};
      while (compiler.at < compiler.end && *compiler.at++ != '{') {
      }
      const bool good = compiler.block(0) && function->hasRange;
      function->programSize = compiler.steps.size;
      function->program = static_cast<Step*>(pageAlloc(compiler.steps.size * sizeof(Step) + 1));
      if (compiler.steps.size) memcpy(function->program, compiler.steps.data, compiler.steps.size * sizeof(Step));
      compiler.steps.release();
      source.release();
      return good ? function : nullptr;
    }
    default:
      return nullptr;
  }
}

int evaluate(const Function& function, const float* in, int inputs, float* out) {
  if (function.type == -1) {
    for (int i = 0; i < function.partCount; i++) {
      float result[MAX_COMPONENTS] = {};
      evaluate(*function.parts[i], in, inputs, result);
      out[i] = result[0];
    }
    return function.partCount;
  }
  if (inputs < function.inputs) return 0;
  const float x = clampTo(in[0], function.domain[0], function.domain[1]);
  int results = function.outputs;
  if (function.type == 0) {
    sample(function, in, out);
  } else if (function.type == 2) {
    const float power = function.exponent == 1 ? x : powf(x, function.exponent);
    for (int i = 0; i < results; i++) out[i] = function.c0[i] + power * (function.c1[i] - function.c0[i]);
  } else if (function.type == 3) {
    int part = 0;
    while (part < function.partCount - 1 && x >= function.bounds[part]) ++part;
    const float low = part ? function.bounds[part - 1] : function.domain[0];
    const float high = part < function.partCount - 1 ? function.bounds[part] : function.domain[1];
    const float position = high > low ? (x - low) / (high - low) : 0;
    const float* encode = function.partEncode + part * 2;
    const float inner = encode[0] + position * (encode[1] - encode[0]);
    results = evaluate(*function.parts[part], &inner, 1, out);
  } else {
    results = runProgram(function, in, function.inputs, out);
  }
  if (function.hasRange) {
    for (int i = 0; i < results && i < function.outputs; i++) {
      out[i] = clampTo(out[i], function.range[i * 2], function.range[i * 2 + 1]);
    }
  }
  return results;
}

float ColorSpace::gray(const float* c) const {
  switch (kind) {
    case Kind::Gray:
      return clamp01(c[0]);
    case Kind::Rgb:
      return 0.299f * clamp01(c[0]) + 0.587f * clamp01(c[1]) + 0.114f * clamp01(c[2]);
    case Kind::Cmyk:
      return clamp01((1 - clamp01(c[3])) *
                     (1 - 0.299f * clamp01(c[0]) - 0.587f * clamp01(c[1]) - 0.114f * clamp01(c[2])));
    case Kind::Lab: {
      // Lightness to linear light to the sRGB curve.
      const float f = (c[0] + 16) / 116;
      const float y = f > 6.0f / 29 ? f * f * f : (f - 16.0f / 116) * 0.12842f;
      return clamp01(y > 0.0031308f ? 1.055f * powf(y, 1 / 2.4f) - 0.055f : 12.92f * y);
    }
    case Kind::Indexed: {
      const int index = static_cast<int>(c[0]);
      return paletteSize ? palette[index < 0 ? 0 : index >= paletteSize ? paletteSize - 1 : index] / 255.0f : 0;
    }
    case Kind::Tint: {
      float converted[MAX_COMPONENTS] = {};
      if (tint && evaluate(*tint, c, components, converted)) return base->gray(converted);
      float ink = 0;
      for (int i = 0; i < components; i++) ink = c[i] > ink ? c[i] : ink;
      return 1 - clamp01(ink);
    }
    case Kind::Pattern:
      return 0.5f;
  }
  return 0;
}

void ColorSpace::initialColor(float* out) const {
  for (int i = 0; i < components; i++) out[i] = kind == Kind::Tint || (kind == Kind::Cmyk && i == 3) ? 1 : 0;
}

void ColorSpace::defaultDecode(int component, int bits, float& low, float& high) const {
  low = 0;
  high = 1;
  if (kind == Kind::Indexed) high = (1 << bits) - 1;
  if (kind == Kind::Lab) {
    low = range[component * 2];
    high = range[component * 2 + 1];
  }
}

const ColorSpace* deviceSpace(int components) {
  static const ColorSpace GRAY{};
  static const ColorSpace RGB{ColorSpace::Kind::Rgb, 3};
  static const ColorSpace CMYK{ColorSpace::Kind::Cmyk, 4};
  return components == 4 ? &CMYK : components == 3 ? &RGB : &GRAY;
}

const ColorSpace* loadColorSpace(Value value, Value resources, int depth) {
  if (depth > MAX_NESTING) return deviceSpace(1);
  const char* name = value.isArray() ? value.at(0).name() : value.name();
  const auto is = [name](const char* expected) { return !strcmp(name, expected); };
  if (is("DeviceGray") || is("G") || is("CalGray")) return deviceSpace(1);
  if (is("DeviceRGB") || is("RGB") || is("CalRGB")) return deviceSpace(3);
  if (is("DeviceCMYK") || is("CMYK")) return deviceSpace(4);
  if (!value.isArray()) {
    if (const Value named = resources["ColorSpace"][name]) return loadColorSpace(named, resources, depth + 1);
    if (is("Pattern")) {
      auto* space = pageNew<ColorSpace>();
      space->kind = ColorSpace::Kind::Pattern;
      space->components = 0;
      return space;
    }
    return deviceSpace(1);
  }
  if (is("ICCBased")) {
    const int components = value.at(1)["N"].integer(3);
    if (components == 1 || components == 3 || components == 4) return deviceSpace(components);
    return loadColorSpace(value.at(1)["Alternate"], resources, depth + 1);
  }
  auto* space = pageNew<ColorSpace>();
  if (is("Lab")) {
    space->kind = ColorSpace::Kind::Lab;
    space->components = 3;
    value.at(1)["Range"].numbers(space->range + 2, 4);
  } else if (is("Indexed") || is("I")) {
    space->kind = ColorSpace::Kind::Indexed;
    space->base = loadColorSpace(value.at(1), resources, depth + 1);
    const int last = value.at(2).integer();
    const int parts = space->base->components;
    space->paletteSize = last < 0 || last > 255 ? 256 : last + 1;
    space->palette = static_cast<uint8_t*>(pageAlloc(space->paletteSize));
    Vec<uint8_t> data;
    const char* text;
    size_t bytes;
    if (value.at(3).string(text, bytes)) {
      data.append(reinterpret_cast<const uint8_t*>(text), bytes);
    } else {
      loadStream(value.at(3), data);
    }
    for (int i = 0; parts && i < space->paletteSize && static_cast<size_t>((i + 1) * parts) <= data.size; i++) {
      float color[MAX_COMPONENTS];
      for (int c = 0; c < parts; c++) {
        float low, high;
        space->base->defaultDecode(c, 8, low, high);
        color[c] = low + data[i * parts + c] * (high - low) / 255;
      }
      space->palette[i] = static_cast<uint8_t>(space->base->gray(color) * 255 + 0.5f);
    }
    data.release();
  } else if (is("Separation") || is("DeviceN")) {
    space->kind = ColorSpace::Kind::Tint;
    space->components = is("DeviceN") ? value.at(1).size() : 1;
    if (space->components < 1 || space->components > MAX_COMPONENTS) return deviceSpace(1);
    space->base = loadColorSpace(value.at(2), resources, depth + 1);
    // Black ink is full black, not the dark gray of its printed look.
    if (!value.at(1).isName("Black") && !value.at(1).isName("All")) space->tint = loadFunction(value.at(3));
  } else if (is("Pattern")) {
    space->kind = ColorSpace::Kind::Pattern;
    space->base = loadColorSpace(value.at(1), resources, depth + 1);
    space->components = space->base->components;
  } else {
    return deviceSpace(1);
  }
  return space;
}

}  // namespace pdf
