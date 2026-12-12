"""Run with python3 test/test_long_press_actions.py (requires a host C++ compiler)."""

from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
source = (ROOT / "src/activities/reader/ClipSelectionActivity.cpp").read_text()


def between(start, end):
    first = source.index(start)
    return source[first:source.index(end, first)]


# The action table with its lookup and label helpers, and the two functions that apply the Hold on text settings.
table = between("struct SelectionAction {", "const char* cleanWordStart")
available = between("uint8_t ClipSelectionActivity::availableActions", "void ClipSelectionActivity::buildActions")

harness = r"""
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <iterator>

struct ClippingResult { enum class Action : uint8_t { Lookup, Clip, Bookmark }; };
enum class StrId { STR_LOOKUP, STR_CLIP, STR_BOOKMARK_OPTION };
struct I18n {
  const char* get(StrId id) const {
    switch (id) {
      case StrId::STR_LOOKUP: return "Look Up";
      case StrId::STR_CLIP: return "Clip";
      case StrId::STR_BOOKMARK_OPTION: return "Bookmark";
    }
    return "";
  }
};
I18n I18N;
struct CrossPointSettings {
  uint8_t longPressLookupAction = 1;
  uint8_t longPressClipAction = 1;
  uint8_t longPressBookmarkAction = 1;
};
CrossPointSettings SETTINGS;
struct ClipSelectionActivity {
  static uint8_t availableActions(bool lookupAvailable, bool fromLongPress, std::array<ClippingResult::Action, 3>& out);
  static bool longPressRunsAtOnce(bool lookupAvailable);
  static bool longPressOnlyLooksUp();
};

namespace {
""" + table + r"""
}  // namespace

""" + available + r"""

using A = ClippingResult::Action;

static void set(uint8_t lookup, uint8_t clip, uint8_t bookmark) {
  SETTINGS.longPressLookupAction = lookup;
  SETTINGS.longPressClipAction = clip;
  SETTINGS.longPressBookmarkAction = bookmark;
}

static uint8_t offered(bool lookupAvailable, bool fromLongPress, std::array<A, 3>& out) {
  out = {};
  return ClipSelectionActivity::availableActions(lookupAvailable, fromLongPress, out);
}

// The button labels buildActions shows for the offered actions, joined with "|".
static bool labelsAre(bool lookupAvailable, bool fromLongPress, const char* expected) {
  std::array<A, 3> out{};
  const uint8_t total = offered(lookupAvailable, fromLongPress, out);
  char joined[64] = "";
  for (uint8_t i = 0; i < total; ++i) {
    if (i > 0) std::strcat(joined, "|");
    std::strcat(joined, actionLabel(out[i]));
  }
  return std::strcmp(joined, expected) == 0;
}

int main() {
  std::array<A, 3> out{};

  // Defaults: every action, in display order; nothing runs at once.
  set(1, 1, 1);
  assert(offered(true, true, out) == 3 && out[0] == A::Lookup && out[1] == A::Clip && out[2] == A::Bookmark);
  assert(!ClipSelectionActivity::longPressRunsAtOnce(true));
  assert(labelsAre(true, true, "Look Up|Clip|Bookmark"));
  // Without a dictionary, Look Up is never offered.
  assert(offered(false, true, out) == 2 && out[0] == A::Clip && out[1] == A::Bookmark);
  assert(labelsAre(false, true, "Clip|Bookmark"));

  // Turned-off actions are left out of a long-press.
  set(1, 0, 1);
  assert(offered(true, true, out) == 2 && out[0] == A::Lookup && out[1] == A::Bookmark);
  assert(labelsAre(true, true, "Look Up|Bookmark"));

  // Only Look Up: runs at once. Without a dictionary the reader shows No Dictionary Set before the selection opens.
  set(1, 0, 0);
  assert(offered(true, true, out) == 1 && out[0] == A::Lookup);
  assert(ClipSelectionActivity::longPressRunsAtOnce(true));
  assert(ClipSelectionActivity::longPressOnlyLooksUp());
  assert(offered(false, true, out) == 2 && out[0] == A::Clip && out[1] == A::Bookmark);
  assert(!ClipSelectionActivity::longPressRunsAtOnce(false));
  assert(labelsAre(false, true, "Clip|Bookmark"));

  // Look Up with another action is not look-up-only.
  set(1, 1, 0);
  assert(!ClipSelectionActivity::longPressOnlyLooksUp());

  // Only Bookmark: runs at once.
  set(0, 0, 1);
  assert(!ClipSelectionActivity::longPressOnlyLooksUp());
  assert(offered(true, true, out) == 1 && out[0] == A::Bookmark);
  assert(ClipSelectionActivity::longPressRunsAtOnce(true));
  assert(ClipSelectionActivity::longPressRunsAtOnce(false));
  assert(labelsAre(true, true, "Bookmark"));

  // Only Clip: offered alone, but keeps the handles instead of running at once.
  set(0, 1, 0);
  assert(offered(true, true, out) == 1 && out[0] == A::Clip);
  assert(!ClipSelectionActivity::longPressRunsAtOnce(true));
  assert(labelsAre(true, true, "Clip"));

  // Everything off: fall back to every usable action.
  set(0, 0, 0);
  assert(offered(true, true, out) == 3);
  assert(!ClipSelectionActivity::longPressOnlyLooksUp());
  assert(labelsAre(true, true, "Look Up|Clip|Bookmark"));
  assert(!ClipSelectionActivity::longPressRunsAtOnce(true));

  // Selections not started by a long-press (Create Clipping) ignore the settings.
  set(1, 0, 0);
  assert(offered(true, false, out) == 3);
  assert(labelsAre(true, false, "Look Up|Clip|Bookmark"));
  assert(offered(false, false, out) == 2 && out[0] == A::Clip && out[1] == A::Bookmark);
  return 0;
}
"""

with tempfile.TemporaryDirectory() as directory:
    cpp = Path(directory) / "long_press_actions.cpp"
    executable = Path(directory) / "long_press_actions"
    cpp.write_text(harness)
    subprocess.run(["c++", "-std=c++20", "-Wall", "-Wextra", "-Werror", str(cpp), "-o", str(executable)], check=True)
    subprocess.run([str(executable)], check=True)
print("Long-press action regression checks passed")
