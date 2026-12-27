"""The screen shift moves the viewable insets with the panel, in every orientation, without changing the content size."""

from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
source = (ROOT / "lib/GfxRenderer/GfxRenderer.cpp").read_text()


def method(signature):
    start = source.index(signature)
    return source[start : source.index("\n}\n", start) + 3]


program = r"""
#include <algorithm>
#include <cassert>
#include <cstdint>
namespace BoardConfig {
struct ViewableInsets { uint8_t top, right, bottom, left; };
struct { ViewableInsets viewableInsets; } ACTIVE{{9, 7, 3, 7}};
}
struct GfxRenderer {
  enum Orientation { Portrait, LandscapeClockwise, PortraitInverted, LandscapeCounterClockwise } orientation;
  int8_t viewableShiftX = 0, viewableShiftY = 0;
  bool uiScaleActive_ = false;
  struct PhysicalScope { explicit PhysicalScope(const GfxRenderer&) {} };
  static int lp(int v) { return v; }
  void setViewableShift(int right, int down);
  void getOrientedViewableTRBL(int* outTop, int* outRight, int* outBottom, int* outLeft) const;
};
""" + method("void GfxRenderer::setViewableShift(") + method("void GfxRenderer::getOrientedViewableTRBL(") + r"""
int main() {
  GfxRenderer r;
  int t, ri, b, l;
  const auto is = [&](GfxRenderer::Orientation o, int top, int right, int bottom, int left) {
    r.orientation = o;
    r.getOrientedViewableTRBL(&t, &ri, &b, &l);
    return t == top && ri == right && b == bottom && l == left;
  };
  assert(is(GfxRenderer::Portrait, 9, 7, 3, 7));
  r.setViewableShift(2, -1);
  assert(is(GfxRenderer::Portrait, 8, 5, 4, 9));
  assert(is(GfxRenderer::LandscapeClockwise, 9, 8, 5, 4));
  assert(is(GfxRenderer::PortraitInverted, 4, 9, 8, 5));
  assert(is(GfxRenderer::LandscapeCounterClockwise, 5, 4, 9, 8));
  // An inset never goes below zero, and each pair keeps its sum.
  r.setViewableShift(50, 50);
  assert(is(GfxRenderer::Portrait, 12, 0, 0, 14));
  r.setViewableShift(-50, -50);
  assert(is(GfxRenderer::Portrait, 0, 14, 12, 0));
}
"""

with tempfile.TemporaryDirectory() as tmp:
    cpp = Path(tmp) / "shift.cpp"
    cpp.write_text(program)
    subprocess.run(["c++", "-std=c++20", str(cpp), "-o", str(Path(tmp) / "shift")], check=True)
    subprocess.run([str(Path(tmp) / "shift")], check=True)
print("ok")
