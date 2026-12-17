"""Check that turning touch off also disables the center reader-menu tap.

Run: python3 test/test_touch_off_menu_tap.py (requires a C++20 compiler).
"""

from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
reader = (ROOT / "src/activities/reader/ReaderUtils.h").read_text()
zone = reader[reader.index("inline bool isInMenuTapZone("):reader.index("inline TouchPageTurn detectTouchPageTurn(")]
menu = reader[reader.index("inline bool isTouchMenuTap("):reader.index("// One helper, blocking or deferred")]

harness = r"""
#include <cassert>
#include <cstdint>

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
  enum SHOW_READER_MENU { READER_MENU_OFF = 0, READER_MENU_TAP = 1, READER_MENU_SWIPE_UP = 2 };
  uint8_t touchReaderControls = TOUCH_READER_ON;
  uint8_t showReaderMenu = READER_MENU_TAP;
} SETTINGS;

namespace ReaderUtils {
""" + zone + menu + r"""
}

int main() {
  GfxRenderer renderer;
  MappedInputManager input;

  // Center tap opens the menu while touch is on.
  input.tapped = true;
  input.tapX = 150;
  input.tapY = 300;
  assert(ReaderUtils::isTouchMenuGesture(renderer, input));

  // A tap outside the center third never opens it.
  input.tapX = 20;
  assert(!ReaderUtils::isTouchMenuGesture(renderer, input));

  // Touch off: the same center tap is ignored.
  input.tapX = 150;
  SETTINGS.touchReaderControls = CrossPointSettings::TOUCH_READER_OFF;
  assert(!ReaderUtils::isTouchMenuTap(renderer, input));
  assert(!ReaderUtils::isTouchMenuGesture(renderer, input));

  // Touch off keeps the deliberate Swipe Up menu gesture (home-key boards).
  input.tapped = false;
  SETTINGS.showReaderMenu = CrossPointSettings::READER_MENU_SWIPE_UP;
  input.swipeUp = true;
  assert(ReaderUtils::isTouchMenuGesture(renderer, input));
  return 0;
}
"""

with tempfile.TemporaryDirectory() as directory:
    source = Path(directory) / "touch_off_menu_tap.cpp"
    binary = Path(directory) / "touch_off_menu_tap"
    source.write_text(harness)
    subprocess.run(["c++", "-std=c++20", "-Wall", "-Werror", str(source), "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
print("touch-off menu tap: ok")
