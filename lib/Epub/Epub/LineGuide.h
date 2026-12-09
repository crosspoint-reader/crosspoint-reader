#pragma once

#include <algorithm>
#include <cstdint>

namespace lineguide {

enum class Mode : uint8_t { Off = 0, Dots = 1, Dashes = 2 };
enum class Tone : uint8_t { Light = 0, Medium = 1 };

constexpr uint8_t OFFSET_MIN = 0;
constexpr uint8_t OFFSET_MAX = 12;
constexpr uint8_t OFFSET_DEFAULT = 2;

struct Config {
  Mode mode = Mode::Off;
  uint8_t offsetPx = OFFSET_DEFAULT;
  Tone tone = Tone::Light;
  float lineCompression = 1.2f;
  bool bwOnly = false;
};

void setConfig(const Config& c);
const Config& config();

struct Scope {
  Config previous;
  explicit Scope(const Config& next) : previous(config()) { setConfig(next); }
  ~Scope() { setConfig(previous); }
  Scope(const Scope&) = delete;
  Scope& operator=(const Scope&) = delete;
};

struct Span {
  int16_t x0 = 0;
  int16_t x1 = 0;
  int16_t y = 0;
  bool valid = false;
};

// firstX/lastX/lastW: absolute x of first word, last word, width of last word.
// baselineY: absolute baseline; descent: font descent (abs taken if negative);
// gapBelow: free px between descender bottom and next line top.
Span computeSpan(int firstX, int lastX, int lastW, int baselineY, int descent, int gapBelow, uint8_t offsetPx);

// General bounds form (supports RTL where first word is on the right).
Span computeSpanFromBounds(int minLeftX, int maxRightX, int baselineY, int descent, int gapBelow, uint8_t offsetPx);

// Packs marks overlapping [chunkX0, chunkX0 + chunkW) into a 1-row 2bpp MSB-first
// bitmap (zero-filled first). Buffer must hold at least (chunkW + 3) / 4 bytes.
// When sparseLight is true (BW-only Light tone), widens dot/dash spacing so Light
// stays visually lighter than Medium without grayscale planes.
void packMarks2bpp(const Span& s, Mode m, int fontPx, uint8_t ink2bpp, int chunkX0, int chunkW, uint8_t* out2bpp,
                   bool sparseLight = false);

// Calls plot(x, w) for each dot/dash in [x0, x1):
// Dots = 1 px every 4 px (2 px wide if fontPx >= 28), Dashes = 3 px on, 3 px off.
template <typename F>
void forEachMark(const Span& s, const Mode m, const int fontPx, F plot, const bool sparseLight = false) {
  if (!s.valid || m == Mode::Off || s.x1 <= s.x0) return;
  int markW = 0;
  int step = 0;
  if (m == Mode::Dots) {
    markW = fontPx >= 28 ? 2 : 1;
    step = sparseLight ? 6 : 4;
  } else if (m == Mode::Dashes) {
    markW = sparseLight ? 2 : 3;
    step = 6;
  } else {
    return;
  }
  for (int x = s.x0; x < s.x1; x += step) {
    const int w = std::min(markW, static_cast<int>(s.x1) - x);
    if (w > 0) plot(x, w);
  }
}

}  // namespace lineguide
