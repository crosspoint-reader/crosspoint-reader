"""Check that turning touch off also disables the center reader-menu tap.

Run: python3 test/test_touch_off_menu_tap.py (requires a C++20 compiler).
"""

from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
reader = (ROOT / "src/activities/reader/ReaderUtils.h").read_text()
menu = reader[reader.index("inline tap_zones::Action tappedZoneAction("):reader.index("struct TouchPageTurn")]
menu += reader[reader.index("inline bool isTouchMenuTap("):reader.index("// One helper, blocking or deferred")]

harness = r"""
#include <cassert>
#include <cstdint>
#include "util/TapZones.h"

#define FREEINK_CAP_TOUCH 1

struct GfxRenderer {
  int getScreenWidth() const { return 300; }
  int getScreenHeight() const { return 600; }
};

struct MappedInputManager {
  bool touch = true;
  bool tapped = false;
  int tapX = 0;
  int tapY = 0;
  bool menuSwipe = false;
  bool swipeUp = false;
  bool hasTouch() const { return touch; }
  bool wasScreenTapped(int& x, int& y) const {
    x = tapX;
    y = tapY;
    return tapped;
  }
  bool wasMenuGesture() const { return menuSwipe; }
  bool wasReaderMenuSwipeUp() const { return swipeUp; }
};

struct CrossPointSettings {
  enum TOUCH_READER_CONTROLS { TOUCH_READER_OFF = 0, TOUCH_READER_ON = 1 };
  uint8_t touchReaderControls = TOUCH_READER_ON;
  uint8_t menuSwipeUp = 0;
  tap_zones::Grid tapZones = tap_zones::DEFAULTS;
} SETTINGS;

namespace ReaderUtils {
""" + menu + r"""
}

int main() {
  GfxRenderer renderer;
  MappedInputManager input;

  // Center tap opens the menu while touch is on.
  input.tapped = true;
  input.tapX = 150;
  input.tapY = 300;
  assert(ReaderUtils::isTouchMenuGesture(renderer, input));

  // A tap outside the center cell never opens it.
  input.tapX = 20;
  assert(!ReaderUtils::isTouchMenuGesture(renderer, input));

  // Moving the Menu cell moves the tap with it.
  SETTINGS.tapZones[tap_zones::CENTER] = static_cast<uint8_t>(tap_zones::Action::None);
  SETTINGS.tapZones[0] = static_cast<uint8_t>(tap_zones::Action::Menu);
  input.tapY = 10;
  assert(ReaderUtils::isTouchMenuGesture(renderer, input));
  SETTINGS.tapZones = tap_zones::DEFAULTS;
  input.tapY = 300;

  // Touch off: the same center tap is ignored.
  input.tapX = 150;
  SETTINGS.touchReaderControls = CrossPointSettings::TOUCH_READER_OFF;
  assert(!ReaderUtils::isTouchMenuTap(renderer, input));
  assert(!ReaderUtils::isTouchMenuGesture(renderer, input));

  // Touch off keeps the deliberate Swipe Up menu gesture (home-key boards).
  input.tapped = false;
  SETTINGS.menuSwipeUp = 1;
  input.swipeUp = true;
  assert(ReaderUtils::isTouchMenuGesture(renderer, input));
  return 0;
}
"""

with tempfile.TemporaryDirectory() as directory:
    source = Path(directory) / "touch_off_menu_tap.cpp"
    binary = Path(directory) / "touch_off_menu_tap"
    source.write_text(harness)
    subprocess.run(["c++", "-std=c++20", "-Wall", "-Werror", f"-I{ROOT / 'src'}", str(source), "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
print("touch-off menu tap: ok")
