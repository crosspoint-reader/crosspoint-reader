"""Run with python3 test/test_selection_buttons.py (requires a host C++ compiler)."""

from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
source = (ROOT / "src/activities/reader/ClipSelectionActivity.cpp").read_text()
header = (ROOT / "src/activities/reader/ClipSelectionActivity.h").read_text()
# Compile the production input loop with controllable button and touch frames.
shared = (ROOT / "src/util/WordSelectionInput.h").read_text()
helpers = "class WordSelectionInput" + shared.split("class WordSelectionInput", 1)[1] + "\nusing Input = WordSelectionInput;\n"


def section(text, start, end):
    offset = text.index(start)
    return text[offset:text.index(end, offset)]


methods = (
    section(source, "void ClipSelectionActivity::loopButtons()", "Rect ClipSelectionActivity::handleRect")
    + section(source, "int ClipSelectionActivity::dragWordAt", "bool ClipSelectionActivity::selectionContains")
    + section(source, "void ClipSelectionActivity::selectIndex", "void ClipSelectionActivity::moveToPage")
)
drag_members = section(header, "enum class TouchDrag", "int lastRenderedSelected")
drag_constants = section(source, "constexpr int TOUCH_DRAG_MOVEMENT_PX", "constexpr int TOUCH_PAGE_END_DWELL_SLOP_PX")
members = "std::array<uint8_t, 16> pendingButtons" + header.split(
    "std::array<uint8_t, 16> pendingButtons", 1
)[1].split("  int fontId", 1)[0]
harness = r"""
#include <algorithm>
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <functional>
#include "clippings/SelectionGeometry.h"
using selectionGeometry::HandleHit;
""" + drag_constants + r"""
uint32_t clockMs = 0;
uint32_t millis() { return clockMs; }
int overflows = 0;
#define LOG_ERR(...) (++overflows)
struct RenderLock {
  enum class Mode { Try };
  static inline bool busy = true;
  RenderLock() = default;
  explicit RenderLock(Mode) {}
  bool ownsLock() const { return !busy; }
};
struct MappedInputManager {
  enum class Button { ScreenLeft, ScreenRight, ScreenUp, ScreenDown, Confirm, Back, NavPrevious, NavNext };
  uint8_t pressed = 0, released = 0, held = 0;
  bool wasPressed(Button b) const { return pressed & (1 << static_cast<int>(b)); }
  bool wasReleased(Button b) const { return released & (1 << static_cast<int>(b)); }
  bool isPressed(Button b) const { return held & (1 << static_cast<int>(b)); }
  enum class SwipeDir { None, Left, Right, Up, Down };
  enum class Touch { None, Press, Hold, Tap, Swipe };
  Touch touch = Touch::None;
  int x = 0, y = 0;
  bool suppressed = false;
  void suppressTouchContact() { suppressed = true; }
  bool hasTouch() const { return true; }
  bool point(bool active, int& tx, int& ty) const {
    if (suppressed) return false;
    if (active) { tx = x; ty = y; }
    return active;
  }
  bool wasScreenTouchPressed(int& tx, int& ty) const { return point(touch == Touch::Press, tx, ty); }
  bool isScreenTouchHeld(int& tx, int& ty) const { return point(touch == Touch::Press || touch == Touch::Hold, tx, ty); }
  bool wasScreenTapped(int& tx, int& ty) const { return point(touch == Touch::Tap, tx, ty); }
  SwipeDir wasSwipe() const { return !suppressed && touch == Touch::Swipe ? SwipeDir::Left : SwipeDir::None; }
};
""" + helpers + r"""
struct ClippingResult { enum class Action { Clip, Lookup, Bookmark }; };
constexpr ClippingResult::Action SELECTION_ACTIONS[] = {ClippingResult::Action::Bookmark};
struct ClipSelectionActivity {
  MappedInputManager mappedInput;
  int selected = 3, confirmed = -1;
  enum class Mode { Clip, DefinitionLookup };
  Mode mode = Mode::Clip;
  bool isLookup() const { return false; }
  void moveVertical(int) {}
  bool handleButtons(uint8_t);
  void loopButtons();
  void loop();
  void tryGrabHandle(int, int);
  void beginTouchDrag(int, int);
  HandleHit handleHit(int, int, int, int) const;
  int dragWordAt(int, int) const;
  void selectIndex(int);
  struct Popup {
    bool handleButtons(bool, bool, bool, bool, const std::function<void()>&) { return false; }
    bool isActive() const { return false; }
    bool handleInput(const MappedInputManager&, const std::function<void()>&) { return false; }
  } actionPopup;
  struct WordBox { int x, y = 80, width = 40, height = 20, pageOffset = 0; bool isRtl = false; };
  WordBox words[24] = {{40}, {100}, {160}, {220}, {280}};
  size_t wordCount = 5;
  int rangeStart = 1, currentPageOffset = 0, pageRequest = -1;
  bool cancelled = false;
  Rect handleRect(int index, bool start) const {
    return Rect{words[index].x + (start ? -24 : words[index].width), 100, 24, 24};
  }
  int textOffset() const { return 0; }
  int actionAt(int x, int y) const { return x == 70 && y == 100 ? 0 : -1; }
  int firstAction() const { return 0; }
  ClippingResult::Action confirmedAction = ClippingResult::Action::Lookup;
  void confirmSelection(ClippingResult::Action action) { confirmed = selected; confirmedAction = action; }
  int wordAt(int, int) const { return -1; }
  bool selectionContains(int, int) const { return false; }
  int nextPageStartIndexForTouchDrag() const { return -1; }
  bool isWithinCurrentPageEndDwellSlop(int, int) const { return false; }
  void moveToPage(int page) { pageRequest = page; }
  void requestUpdate() {}
  void cancel() { cancelled = true; }
""" + members + drag_members + "};\n" + methods + r"""
static void checkHandleCapture() {
  using Touch = MappedInputManager::Touch;
  using Drag = ClipSelectionActivity::TouchDrag;
  ClipSelectionActivity a;
  auto frame = [&](Touch touch, int x = 0, int y = 110) {
    if (touch == Touch::Press) a.mappedInput.suppressed = false;
    a.mappedInput.touch = touch;
    a.mappedInput.x = x;
    a.mappedInput.y = y;
    a.loop();
    a.mappedInput.pressed = a.mappedInput.released = 0;
  };
  // Slide onto the start of [1,3]. Movement before capture must not move the word.
  frame(Touch::Press, 50);
  assert(a.touchDrag == Drag::Seeking && a.selected == 3 && a.rangeStart == 1);
  frame(Touch::Hold, 80);
  assert(a.touchDrag == Drag::Selecting && a.selected == 1 && a.rangeStart == 3);
  frame(Touch::Hold, 80);
  assert(!a.touchDragHasMoved && a.selected == 1);
  frame(Touch::Hold, 20);
  assert(a.selected == 0 && a.rangeStart == 3);
  frame(Touch::Swipe);
  assert(a.touchDrag == Drag::Idle && a.pageRequest == -1);

  // Grab the opposite end directly, with the selection now reversed.
  frame(Touch::Press, 270);
  assert(a.touchDrag == Drag::Selecting && a.selected == 3 && a.rangeStart == 0);
  frame(Touch::Hold, 315);
  frame(Touch::Tap, 270);
  assert(a.touchDrag == Drag::Idle && a.selected == 4 && a.rangeStart == 0 && !a.cancelled);

  frame(Touch::Press, 180);
  frame(Touch::Hold, 330);
  assert(a.touchDrag == Drag::Idle);
  frame(Touch::None);
  frame(Touch::Press, 370);
  assert(a.touchDrag == Drag::Seeking);
  frame(Touch::Swipe);
  assert(a.touchDrag == Drag::Idle && a.pageRequest == 1);

  // The fake action button overlaps the start target's padding.
  a = ClipSelectionActivity{};
  frame(Touch::Press, 70, 100);
  assert(a.touchDrag == Drag::Idle);
  frame(Touch::Tap, 70, 100);
  assert(a.confirmedAction == SELECTION_ACTIONS[0]);
  a = ClipSelectionActivity{};
  frame(Touch::Press, 50);
  frame(Touch::Tap, 50);
  assert(a.touchDrag == Drag::Idle && a.cancelled);

  // A button that moves the selection owns the rest of this contact.
  a = ClipSelectionActivity{};
  frame(Touch::Press, 50);
  a.mappedInput.pressed = Input::INPUT_RIGHT;
  frame(Touch::Hold, 50);
  assert(a.selected == 4 && a.touchDrag == Drag::Idle && a.mappedInput.suppressed);
  frame(Touch::Hold, 80);
  frame(Touch::Swipe);
  assert(a.selected == 4 && a.rangeStart == 1 && a.pageRequest == -1);

  // A fresh contact can still capture after a direction key hits the boundary.
  frame(Touch::Press, 50);
  a.mappedInput.pressed = Input::INPUT_RIGHT;
  frame(Touch::Hold, 50);
  assert(a.touchDrag == Drag::Seeking && !a.mappedInput.suppressed);
  frame(Touch::Hold, 80);
  a.mappedInput.released = Input::INPUT_BACK;
  frame(Touch::Hold, 80);
  assert(a.touchDrag == Drag::Selecting && a.rangeStart == 4 && !a.mappedInput.suppressed);

  for (auto button : {Input::INPUT_BACK, Input::INPUT_CONFIRM}) {
    a = ClipSelectionActivity{};
    frame(Touch::Press, 50);
    a.mappedInput.released = button;
    frame(Touch::Hold, 50);
    assert(a.touchDrag == Drag::Idle && a.mappedInput.suppressed);
    if (button == Input::INPUT_BACK) assert(a.rangeStart == -1);
    else assert(a.confirmed == 3 && a.confirmedAction == ClippingResult::Action::Clip);
    frame(Touch::Hold, 80);
    frame(Touch::Tap, 50);
    assert(!a.cancelled && a.touchDrag == Drag::Idle);
  }
}
int main() {
  checkHandleCapture();
  ClipSelectionActivity activity;
  activity.wordCount = std::size(activity.words);
  activity.selected = 5;
  auto poll = [&](uint32_t time, uint8_t pressed, uint8_t held, uint8_t released = 0) {
    clockMs = time;
    activity.mappedInput = {pressed, released, held};
    activity.loopButtons();
  };
  // Two quick taps and Confirm arrive while refresh owns the lock.
  poll(0, Input::INPUT_RIGHT, Input::INPUT_RIGHT);
  poll(40, 0, 0);
  poll(90, Input::INPUT_RIGHT, Input::INPUT_RIGHT);
  poll(130, 0, 0);
  poll(180, 0, 0, Input::INPUT_CONFIRM);
  poll(220, Input::INPUT_LEFT, Input::INPUT_LEFT);
  poll(250, 0, 0);
  assert(activity.selected == 5 && activity.pendingButtonCount == 4);
  RenderLock::busy = false;
  poll(700, 0, 0);
  assert(activity.selected == 7 && activity.confirmed == 7);
  assert(activity.pendingButtonCount == 1);
  poll(710, 0, 0);
  assert(activity.selected == 6 && activity.pendingButtonCount == 0);
  // Hold repeats are captured during refresh, then stop upon release.
  RenderLock::busy = true;
  poll(1000, Input::INPUT_RIGHT, Input::INPUT_RIGHT);
  poll(1499, 0, Input::INPUT_RIGHT);
  assert(activity.pendingButtonCount == 1);
  poll(1500, 0, Input::INPUT_RIGHT);
  poll(2000, 0, Input::INPUT_RIGHT);
  poll(2010, 0, 0);
  RenderLock::busy = false;
  poll(3000, 0, 0);
  assert(activity.selected == 9 && activity.pendingButtonCount == 0);
  // A new press resets the repeat delay; unsigned elapsed time survives wrap.
  poll(UINT32_MAX - 100, Input::INPUT_LEFT, Input::INPUT_LEFT);
  poll(398, 0, Input::INPUT_LEFT);
  assert(activity.selected == 8);
  poll(399, 0, Input::INPUT_LEFT);
  assert(activity.selected == 7);
  poll(410, 0, 0);
  // Overflow preserves the queued prefix and reports failure instead of overwriting it.
  RenderLock::busy = true;
  for (int i = 0; i < 17; ++i) poll(500 + i, Input::INPUT_RIGHT, 0);
  assert(activity.pendingButtonCount == 16 && overflows == 1);
  RenderLock::busy = false;
  poll(600, 0, 0);
  assert(activity.selected == 23 && activity.pendingButtonCount == 0);
}
"""
# Exercise the empty selector's production popup path, including dismissal without a callback.
loop_prefix = "void ClipSelectionActivity::loop() {" + source.split(
    "void ClipSelectionActivity::loop() {", 1
)[1].split("  int touchX = 0;", 1)[0] + "}\n"
popup_source = (ROOT / "src/components/OptionPopup.h").read_text()
popup_buttons = "  bool handleButtons(" + popup_source.split("  bool handleButtons(", 1)[1].split(
    "  bool processRender(", 1
)[0]
popup_confirm = "  void confirmSelection()" + popup_source.split("  void confirmSelection()", 1)[1].split(
    "  void activate(", 1
)[0]
popup_harness = r"""
#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstddef>
#include <functional>
#include <vector>
struct RenderLock { ~RenderLock() {} };
struct Input { bool touch = false, back = false, confirm = false, outsideTap = false;
  bool hasTouch() const { return touch; }
};
struct Popup {
  bool active = true;
  std::atomic<int> selectedIndex{0};
  int pendingScroll = 0;
  bool followSelection = false;
  std::vector<int> ownedStrings{0};
  std::function<void(int)> onSelectCallback;
  bool isActive() const { return active; }
""" + popup_buttons + popup_confirm + r"""
  // Model an outside release after the shared touch router finds no dialog hit.
  bool handleInput(const Input& input, const std::function<void()>& update) {
    if (active && input.outsideTap) { active = false; update(); return true; }
    return handleButtons(false, false, input.confirm, input.back, update);
  }
};
struct ClipSelectionActivity {
  size_t wordCount = 0;  // extractWords() could not allocate its array.
  Popup actionPopup;
  Input mappedInput;
  int cancellations = 0;
  void requestUpdate() {}
  void cancel() { ++cancellations; }
  void loopButtons() {
    actionPopup.handleButtons(false, false, mappedInput.confirm, mappedInput.back, [this] { requestUpdate(); });
  }
  void loop();
};
""" + loop_prefix + r"""
int main() {
  for (const bool touch : {false, true}) {
    ClipSelectionActivity selection;
    selection.actionPopup.onSelectCallback = [&](int) { selection.cancel(); };
    selection.mappedInput.touch = touch;
    selection.loop();
    assert(selection.actionPopup.isActive() && selection.cancellations == 0);
    selection.mappedInput.back = !touch;
    selection.mappedInput.outsideTap = touch;
    selection.loop();
    assert(!selection.actionPopup.isActive() && selection.cancellations == 0);
    selection.mappedInput.back = selection.mappedInput.outsideTap = false;
    selection.loop();
    assert(selection.cancellations == 1);
  }
  ClipSelectionActivity confirmed;
  confirmed.actionPopup.onSelectCallback = [&](int) { confirmed.cancel(); };
  confirmed.mappedInput.confirm = true;
  confirmed.loop();
  assert(confirmed.cancellations == 1);
  Popup longPopup;
  longPopup.ownedStrings.resize(129);
  int chosen = -1;
  longPopup.onSelectCallback = [&](int index) { chosen = index; };
  longPopup.handleButtons(true, false, false, false, [] {});
  assert(longPopup.selectedIndex == 128);
  longPopup.handleButtons(false, true, false, false, [] {});
  assert(longPopup.selectedIndex == 0);
  for (int i = 0; i < 20; ++i) longPopup.handleButtons(false, true, false, false, [] {});
  longPopup.handleButtons(false, false, true, false, [] {});
  assert(chosen == 20);

  ClipSelectionActivity usable;
  usable.wordCount = 1;
  usable.mappedInput.back = true;
  usable.loop();
  usable.mappedInput.back = false;
  usable.loop();
  assert(usable.cancellations == 0);
}
"""
with tempfile.TemporaryDirectory() as directory:
    cpp = Path(directory) / "selection.cpp"
    executable = Path(directory) / "selection"
    cpp.write_text(harness)
    subprocess.run(["c++", "-std=c++20", "-I", str(ROOT / "src"), str(cpp), "-o", str(executable)], check=True)
    subprocess.run([str(executable)], check=True)
    cpp.write_text(popup_harness)
    subprocess.run(["c++", "-std=c++20", "-Wall", "-Wextra", "-Werror", str(cpp), "-o", str(executable)], check=True)
    subprocess.run([str(executable)], check=True)
print("Selection button, touch and popup regression checks passed")
