#pragma once

#include "Stream.h"

namespace pdf {

constexpr int MAX_COMPONENTS = 32;

// A PDF function (types 0, 2, 3 and 4). Lives in page memory.
struct Function;
Function* loadFunction(Value value, int depth = 0);
// Returns the number of results, at most MAX_COMPONENTS.
int evaluate(const Function& function, const float* in, int inputs, float* out);

struct ColorSpace {
  enum class Kind : uint8_t { Gray, Rgb, Cmyk, Lab, Indexed, Tint, Pattern };
  Kind kind = Kind::Gray;
  int components = 1;
  const ColorSpace* base = nullptr;  // of Indexed, Tint and Pattern
  const Function* tint = nullptr;
  uint8_t* palette = nullptr;  // Indexed: gray values
  int paletteSize = 0;
  float range[8] = {0, 100, -100, 100, -100, 100, 0, 1};  // Lab: of the encoded components

  // Everything is shown in gray, 0 is black.
  float gray(const float* components) const;
  void initialColor(float* components) const;
  // Range that image samples map to when there is no /Decode.
  void defaultDecode(int component, int bits, float& low, float& high) const;
};

// `resources` resolves named spaces. Never null: an unknown space becomes gray, RGB or CMYK by its size.
const ColorSpace* loadColorSpace(Value value, Value resources, int depth = 0);
const ColorSpace* deviceSpace(int components);

float clamp01(float value);

}  // namespace pdf
