"""XTC zoom regression checks for direct RenderLock ownership.

Run one check at a time:
  python3 test/xtc_zoom/test_xtc_zoom_regressions.py local_turn_waits

Generate the harness source for the CMake build:
  python3 test/xtc_zoom/test_xtc_zoom_regressions.py --emit-source out.cpp

The checks compile the current XtcReaderActivity method bodies with narrow
stubs. They are regression checks for the implemented behavior; a check is red
when its contract is missing or has regressed.

Approved trade-off: a local action may wait for an in-progress e-ink refresh.
A separate press/release pair that is entirely sampled inside that wait may be
missed. These checks therefore require local actions to block and to mutate
only while they own RenderLock. They do not require a lossless input backlog.
Remote turns keep the existing nonblocking caller contract and must refuse
immediately while the lock is held.

Session page-identity accounting lives in the real component seam at
test/reader_session/ReaderSessionIdentityTest.cpp. The combined lifecycle
checks below compile ReaderActivity::loop(), notePageTurn() and
completeSessionRender() directly so the page-turn/note/render ordering and
EPUB lock contract are exercised, not copied into the harness.

The ``unsupported_*`` checks cover the X4 Pro configuration: local navigation
serializes with rendering, remote navigation uses a nonblocking lock, XTC reports
no session page identity, progress is written per completed render, and chapter
selection only changes the page.
"""

from pathlib import Path
import re
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
ACTIVITY_CPP = (ROOT / "src/activities/reader/XtcReaderActivity.cpp").read_text()
ACTIVITY_HEADER = ROOT / "src/activities/reader/XtcReaderActivity.h"
READER_ACTIVITY_CPP = (ROOT / "src/activities/reader/ReaderActivity.cpp").read_text()
READER_ACTIVITY_HEADER = ROOT / "src/activities/reader/ReaderActivity.h"
READER_UTILS = (ROOT / "src/activities/reader/ReaderUtils.h").read_text()
READER_SESSION_CPP = ROOT / "src/activities/reader/ReaderSession.cpp"


def extract_inline_member(path: Path, name: str) -> str:
    """Return an inline member definition from a production header.

    The harness cannot use the real activity classes because their dependencies
    pull in the firmware. Extracting the small inline members that implement
    shared-reader policy keeps the test double following production instead of
    copying a stale body. A member guarded by XTC_ZOOM_SUPPORTED keeps its
    guard, so an unsupported build sees exactly the members production sees.
    """
    text = path.read_text()
    match = re.search(r"^[^\n]*\b" + re.escape(name) + r"\s*\(", text, re.MULTILINE)
    if match is None:
        return ""

    brace = text.find("{", match.end())
    if brace == -1:
        return ""
    depth = 0
    end = brace
    while end < len(text):
        character = text[end]
        if character == "{":
            depth += 1
        elif character == "}":
            depth -= 1
            if depth == 0:
                break
        end += 1
    if end >= len(text):
        return ""

    member = text[match.start() : end + 1].strip()
    conditionals: list[str] = []
    for line in text[: match.start()].splitlines():
        stripped = line.strip()
        if stripped.startswith("#if"):
            conditionals.append(stripped)
        elif stripped.startswith("#endif") and conditionals:
            conditionals.pop()
    if any("XTC_ZOOM_SUPPORTED" in condition for condition in conditionals):
        return "#if XTC_ZOOM_SUPPORTED\n" + member + "\n#endif"
    return member


# The XTC page identity override is shared-reader policy that only a zoom build
# may add. The reader's remote fallback is always the develop pageTurn/skipPages
# route. Both are read from the current production headers.
SESSION_IDENTITY_OVERRIDE = extract_inline_member(ACTIVITY_HEADER, "getSessionPageIdentity")
RA_REMOTE_PAGE_TURN = extract_inline_member(READER_ACTIVITY_HEADER, "remotePageTurn")

# Methods whose dependencies are deliberately outside this activity seam, plus
# the recording progress stub supplied by the harness.
BLACKLIST = {
    "loadBook",
    "renderPage",
    "getStatusBarInfo",
    "renderStatusBarOverlay",
    "applyInitialOrientation",
}


def slice_between(text: str, start: str, end: str) -> str:
    return text[text.index(start) : text.index(end, text.index(start))]


def extract_methods(text: str, class_name: str) -> list[tuple[str, str]]:
    """Return (name, definition) for every class method in text.

    A small brace matcher keeps this independent of method order and of any
    simplification to neighbouring methods.
    """
    pattern = re.compile(r"^([^\n{};]*?)" + re.escape(class_name) + r"::(\w+)\s*\(", re.M)
    methods: list[tuple[str, str]] = []
    position = 0
    while True:
        match = pattern.search(text, position)
        if not match:
            break

        name = match.group(2)
        open_paren = text.index("(", match.end() - 1)
        depth = 0
        index = open_paren
        while index < len(text):
            character = text[index]
            if character == "(":
                depth += 1
            elif character == ")":
                depth -= 1
                if depth == 0:
                    break
            index += 1
        if index >= len(text):
            break

        brace = text.find("{", index)
        if brace == -1:
            break
        depth = 0
        end = brace
        while end < len(text):
            character = text[end]
            if character == "{":
                depth += 1
            elif character == "}":
                depth -= 1
                if depth == 0:
                    break
            end += 1
        if end >= len(text):
            break

        methods.append((name, text[match.start() : end + 1]))
        position = end + 1
    return methods


def extract_render_current_pass(text: str) -> str:
    """Capture renderPage's real pass-routing lambda as a narrow harness method."""
    start = text.index("const auto renderCurrentPass = [&](const xtcpage::RenderPass pass) {")
    brace = text.index("{", start)
    depth = 0
    end = brace
    while end < len(text):
        if text[end] == "{":
            depth += 1
        elif text[end] == "}":
            depth -= 1
            if depth == 0:
                break
        end += 1
    assert end < len(text), "renderCurrentPass lambda has no closing brace"
    body = text[brace + 1 : end].replace("pageBuffer.get()", "pageBuffer")
    return (
        "bool XtcReaderActivity::renderCurrentPassForTest(const uint8_t* pageBuffer, size_t pageBufferSize, "
        "uint16_t pageWidth, uint16_t pageHeight, uint8_t bitDepth, xtcpage::RenderPass pass) {"
        + body
        + "}"
    )


RENDER_CURRENT_PASS = extract_render_current_pass(ACTIVITY_CPP)


def declaration(definition: str, class_name: str) -> str:
    match = re.search(re.escape(class_name) + r"::(\w+)\s*\(", definition)
    assert match is not None
    signature = definition[: match.start()] + match.group(1) + definition[match.end() - 1 :]
    signature = signature.replace(class_name + "::", "")
    brace = signature.find("{")
    overrides = {"handleFormatInput", "onExit", "prepareForSleep", "pageTurn", "skipPages",
                 "remotePageTurn", "isAtEndOfBook", "onReturnFromEndOfBook"}
    suffix = " override;" if class_name == "XtcReaderActivity" and match.group(1) in overrides else ";"
    return signature[:brace].strip() + suffix


METHODS = extract_methods(ACTIVITY_CPP, "XtcReaderActivity")
RA_METHODS = {name: definition for name, definition in extract_methods(READER_ACTIVITY_CPP, "ReaderActivity")}
REQUIRED_RA_METHODS = {
    "loop",
    "notePageTurn",
    "recordPageTurnLocked",
    "completeSessionRender",
    "handleEndOfBookPageTurn",
    "handleBackNavigation",
}
missing_ra_methods = REQUIRED_RA_METHODS - set(RA_METHODS)
assert not missing_ra_methods, f"ReaderActivity methods not found: {sorted(missing_ra_methods)}"
REQUIRED_METHODS = {
    "handleZoomInput",
    "openReaderMenu",
    "setViewModeLocked",
    "pageTurn",
    "skipPages",
    "remotePageTurn",
    "syncPageViewport",
    "loadProgress",
    "onReturnFromEndOfBook",
    "onExit",
    "prepareForSleep",
}
missing_methods = REQUIRED_METHODS - {name for name, _ in METHODS}
assert not missing_methods, f"XtcReaderActivity methods not found: {sorted(missing_methods)}"

DETECT_TURN = slice_between(
    READER_UTILS,
    "struct FrontPageTurnButtons",
    "struct TouchPageTurn",
)

BACK_NAV = slice_between(
    READER_UTILS,
    "struct BackNavCallback",
    "}  // namespace ReaderUtils",
)

HARNESS = r"""
#include <atomic>
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <future>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include "XtcZoom.h"
#include "XtcZoomBuild.h"
#include "XtcPageRender.h"
#include "ReaderSession.h"

#define LOG_ERR(tag, ...) do { (void)(tag); } while (0)
#define LOG_DBG(tag, ...) do { (void)(tag); } while (0)

class HalFile;
// Injectable progress-write seam. The real XtcReaderActivity::saveProgress
// compiles against this namespace instead of src/activities/reader/ProgressFile.h,
// so a check can fail one write and then succeed the next deterministically.
namespace ProgressFile {
bool openForRead(const char*, const std::string&, HalFile&);
struct WriteCall {
  uint32_t page = 0;
};
inline std::vector<WriteCall> calls;
// Consumed in order; empty means every write succeeds.
inline std::vector<bool> results;

inline void reset() {
  calls.clear();
  results.clear();
}

inline bool writeAtomic(const std::string&, const uint8_t* data, size_t len) {
  uint32_t page = 0;
  if (len >= 4) {
    page = static_cast<uint32_t>(data[0]) | (static_cast<uint32_t>(data[1]) << 8) |
           (static_cast<uint32_t>(data[2]) << 16) | (static_cast<uint32_t>(data[3]) << 24);
  }
  calls.push_back(WriteCall{page});
  bool result = true;
  if (!results.empty()) {
    result = results.front();
    results.erase(results.begin());
  }
  return result;
}

inline int writeCount() { return static_cast<int>(calls.size()); }
inline uint32_t lastWrittenPage() { return calls.empty() ? UINT32_MAX : calls.back().page; }
}  // namespace ProgressFile

enum class HomeButtonAction : uint8_t { Home, Ignore, NextPage, FileBrowser };

struct CrossPointSettings {
  enum LONG_PRESS_BUTTON_BEHAVIOR { OFF = 0, CHAPTER_SKIP = 1 };
  enum class SHORT_PWRBTN : uint8_t { IGNORE = 0, PAGE_TURN = 2 };
  enum XTC_STATUS_BAR_MODE { XTC_STATUS_BAR_HIDE = 0, XTC_STATUS_BAR_BOTTOM = 1, XTC_STATUS_BAR_TOP = 2 };
  struct StatusBarSpec {
    uint8_t xtcMode = XTC_STATUS_BAR_HIDE;
  };

  uint8_t longPressButtonBehavior = CHAPTER_SKIP;
  uint8_t xtcLongConfirmAction = 0;
  uint8_t tiltPageTurn = 0;
  bool backShortToFileBrowser = false;
  SHORT_PWRBTN shortPwrBtn = SHORT_PWRBTN::IGNORE;
  uint8_t xtcStatusBarMode = XTC_STATUS_BAR_HIDE;

  StatusBarSpec statusBarSpec() const { return StatusBarSpec{xtcStatusBarMode}; }
};
CrossPointSettings SETTINGS;

struct UITheme {
  static UITheme& getInstance() {
    static UITheme theme;
    return theme;
  }
  int getStatusBarHeight() const { return 32; }
};

class MappedInputManager {
 public:
  enum class Button { None, Back, Confirm, Left, Right, Up, Down, Power, PageBack, PageForward, NavNext,
                      NavPrevious };

  bool backGesture = false;
  Button pressButton = Button::None;
  bool pressEdge = false;
  Button releaseButton = Button::None;
  bool releaseEdge = false;
  Button heldButton = Button::None;
  bool held = false;
  unsigned long heldMs = 0;
  bool heldByButton[16]{};
  // Fixture detail retained so a check can describe each button's own press.
  // getButtonHeldTime() reads this; the shared heldMs fixture remains for the
  // checks that deliberately construct a shared-age gesture.
  unsigned long heldMsByButton[16]{};
  bool pressEdgeByButton[16]{};
  bool releaseEdgeByButton[16]{};
  mutable bool longFired[16]{};
  mutable uint16_t suppressedReleaseButtons = 0;
  mutable uint16_t zoomReleaseButtons = 0;

  bool wasPressed(Button button) const {
    if (button == Button::Back && backGesture) return true;
    if (button == Button::NavNext) return wasPressed(Button::Down) || wasPressed(Button::Right);
    if (button == Button::NavPrevious) return wasPressed(Button::Up) || wasPressed(Button::Left);
    const auto index = static_cast<size_t>(button);
    const bool pressed = (pressEdge && button == pressButton) || pressEdgeByButton[index];
    // A new press starts a new gesture; it is no longer the owned release.
    if (pressed) suppressedReleaseButtons &= static_cast<uint16_t>(~(1u << index));
    if (pressed) zoomReleaseButtons &= static_cast<uint16_t>(~(1u << index));
    return pressed;
  }
  bool wasReleased(Button button) const {
    if (button == Button::Back && backGesture) return true;
    if (button == Button::NavNext) return wasReleased(Button::Down) || wasReleased(Button::Right);
    if (button == Button::NavPrevious) return wasReleased(Button::Up) || wasReleased(Button::Left);
    const auto index = static_cast<size_t>(button);
    const bool released = (releaseEdge && button == releaseButton) || releaseEdgeByButton[index];
    return released;
  }
  bool wasReleasedForZoom(Button button) const {
    if (button == Button::NavNext) return wasReleasedForZoom(Button::Down) || wasReleasedForZoom(Button::Right);
    if (button == Button::NavPrevious) return wasReleasedForZoom(Button::Up) || wasReleasedForZoom(Button::Left);
    return wasReleased(button) && (zoomReleaseButtons & (1u << static_cast<size_t>(button))) == 0;
  }
  bool hasZoomOwnedInput() const {
    for (size_t index = 0; index < 16; ++index) {
      const auto button = static_cast<Button>(index);
      if ((zoomReleaseButtons & (1u << index)) != 0 && (isPressed(button) || wasReleased(button))) return true;
    }
    return false;
  }
  // Physical held state, mirroring MappedInputManager::isPressed() so the
  // reader can reconcile ownership against what the hardware still reports.
  bool isPressed(Button button) const {
    if (button == Button::NavNext) return isPressed(Button::Down) || isPressed(Button::Right);
    if (button == Button::NavPrevious) return isPressed(Button::Up) || isPressed(Button::Left);
    return heldByButton[static_cast<size_t>(button)] || (held && button == heldButton);
  }
  // Mirrors the shared hold timer the harness still needs for its regression
  // fixtures (`heldMs`). Real page-turn age now comes from getButtonHeldTime()
  // below, but checks that deliberately arm a shared-age gesture keep the old
  // path. Arming the one-shot hides the matching release in wasReleased().
  bool wasLongPressed(Button button, unsigned long threshold) const {
    if (!isPressed(button)) return false;
    const auto index = static_cast<size_t>(button);
    if (longFired[index] || getHeldTime() < threshold) return false;
    longFired[index] = true;
    suppressedReleaseButtons |= static_cast<uint16_t>(1u << index);
    return true;
  }
  bool wasLongPressedByButtonAge(Button button, unsigned long threshold) const {
    if (!isPressed(button)) return false;
    const auto index = static_cast<size_t>(button);
    // Back/Confirm's local sampler independently gates the hold in the activity.
    // Side-button timing is exercised here and against the real mapper seam.
    const auto age = button == Button::Back || button == Button::Confirm
                         ? getHeldTime() : getButtonHeldTime(button);
    if (longFired[index] || age < threshold) return false;
    longFired[index] = true;
    zoomReleaseButtons |= static_cast<uint16_t>(1u << index);
    return true;
  }
  bool consumeSuppressedRelease() const {
    uint16_t released = 0;
    for (size_t index = 0; index < 16; ++index) {
      if ((suppressedReleaseButtons & (1u << index)) != 0 && wasReleased(static_cast<Button>(index))) {
        released |= static_cast<uint16_t>(1u << index);
      }
    }
    suppressedReleaseButtons &= static_cast<uint16_t>(~released);
    return released != 0;
  }
  bool isNavDirectionSwapped() const { return false; }
  HomeButtonAction homeButtonAction() const { return HomeButtonAction::Ignore; }
  bool wasPowerSingleClick() const { return false; }
  bool wasBackGesture() const { return backGesture; }
  unsigned long getHeldTime() const { return heldMs; }
  unsigned long getButtonHeldTime(Button button) const {
    return heldMsByButton[static_cast<size_t>(button)];
  }
  unsigned long getButtonReleasedTime(Button button) const {
    return heldMsByButton[static_cast<size_t>(button)];
  }
};

struct ActivityManager {
  int fileBrowserCalls = 0;
  int goToReaderCalls = 0;
  std::string lastReaderPath;
  void goToFileBrowser(const char*) { ++fileBrowserCalls; }
  void goToReader(const std::string& path) {
    ++goToReaderCalls;
    lastReaderPath = path;
  }
};

struct TiltSensor {
  bool wasTiltedForward() const { return false; }
  bool wasTiltedBack() const { return false; }
};
TiltSensor halTiltSensor;

struct GfxRenderer;

namespace ReaderUtils {
constexpr unsigned long SKIP_HOLD_MS = 700;
constexpr unsigned long GO_HOME_MS = 1000;
constexpr unsigned long GO_BACK_OR_HOME_MS = 1000;
struct TouchPageTurn {
  bool prev = false;
  bool next = false;
  unsigned long heldMs = 0;
};
inline TouchPageTurn detectTouchPageTurn(const GfxRenderer&, const MappedInputManager&) { return {}; }
inline bool isTouchMenuGesture(const GfxRenderer&, const MappedInputManager&) { return false; }
@DETECT_TURN@
@BACK_NAV@
}  // namespace ReaderUtils

namespace haptic_feedback {
inline void touchAction(bool = false) {}
}  // namespace haptic_feedback

class XtcReaderActivity;
struct ReaderActivity;
struct RenderLock {
  enum class Mode { Blocking, Try };
  static std::mutex mutex;
  static std::condition_variable available;
  static bool locked;
  static std::atomic<bool> held;
  static std::atomic<int> tryAttempts;
  static std::atomic<int> blockingAttempts;
  static std::atomic<int> recursiveAttempts;
  static thread_local bool holdsLock;
  static void (*afterRelease)();
  static void (*beforeBlocking)();
  static void (*beforeTry)();

  bool owns = false;
  explicit RenderLock(Mode mode = Mode::Blocking) {
    if (holdsLock) {
      // A recursive acquisition would deadlock the firmware. Record it and
      // leave the caller unowned so the test fails without hanging.
      ++recursiveAttempts;
      return;
    }
    if (mode == Mode::Try) {
      ++tryAttempts;
      if (beforeTry) beforeTry();
      std::unique_lock<std::mutex> guard(mutex, std::try_to_lock);
      if (guard.owns_lock() && !locked) {
        locked = true;
        owns = true;
        held.store(true);
        holdsLock = true;
      }
    } else {
      ++blockingAttempts;
      // Test seam: run after the caller's pre-lock checks but before the lock
      // is acquired, so a check can land a competing action in that window.
      if (beforeBlocking) {
        const auto hook = beforeBlocking;
        beforeBlocking = nullptr;
        hook();
      }
      std::unique_lock<std::mutex> guard(mutex);
      available.wait(guard, [] { return !locked; });
      locked = true;
      owns = true;
      held.store(true);
      holdsLock = true;
    }
  }
  explicit RenderLock(XtcReaderActivity&) : RenderLock(Mode::Blocking) {}
  explicit RenderLock(ReaderActivity&) : RenderLock(Mode::Blocking) {}
  ~RenderLock() {
    if (!owns) return;
    {
      std::lock_guard<std::mutex> guard(mutex);
      locked = false;
      held.store(false);
      holdsLock = false;
    }
    available.notify_all();
    if (afterRelease) {
      const auto hook = afterRelease;
      afterRelease = nullptr;
      hook();
    }
  }
  bool ownsLock() const { return owns; }
  static bool peek() {
    std::lock_guard<std::mutex> guard(mutex);
    return locked;
  }
};
std::mutex RenderLock::mutex;
std::condition_variable RenderLock::available;
bool RenderLock::locked = false;
std::atomic<bool> RenderLock::held{false};
std::atomic<int> RenderLock::tryAttempts{0};
std::atomic<int> RenderLock::blockingAttempts{0};
std::atomic<int> RenderLock::recursiveAttempts{0};
thread_local bool RenderLock::holdsLock = false;
void (*RenderLock::afterRelease)() = nullptr;
void (*RenderLock::beforeBlocking)() = nullptr;
void (*RenderLock::beforeTry)() = nullptr;

struct TrackedPage {
  static std::atomic<int> unlockedWrites;
  std::atomic<uint32_t> value{0};

  TrackedPage& operator=(uint32_t next) {
    store(next);
    return *this;
  }
  operator uint32_t() const { return value.load(); }
  uint32_t load() const { return value.load(); }
  uint32_t load(std::memory_order order) const { return value.load(order); }
  void store(uint32_t next) {
    if (!RenderLock::holdsLock) ++unlockedWrites;
    value.store(next);
  }
  void store(uint32_t next, std::memory_order order) {
    if (!RenderLock::holdsLock) ++unlockedWrites;
    value.store(next, order);
  }
  uint32_t exchange(uint32_t next) {
    if (!RenderLock::holdsLock) ++unlockedWrites;
    return value.exchange(next);
  }
  uint32_t exchange(uint32_t next, std::memory_order order) {
    if (!RenderLock::holdsLock) ++unlockedWrites;
    return value.exchange(next, order);
  }
  TrackedPage& operator++() {
    if (!RenderLock::holdsLock) ++unlockedWrites;
    ++value;
    return *this;
  }
  uint32_t operator++(int) {
    if (!RenderLock::holdsLock) ++unlockedWrites;
    return value++;
  }
  TrackedPage& operator--() {
    if (!RenderLock::holdsLock) ++unlockedWrites;
    --value;
    return *this;
  }
  uint32_t operator--(int) {
    if (!RenderLock::holdsLock) ++unlockedWrites;
    return value--;
  }
};
std::atomic<int> TrackedPage::unlockedWrites{0};

struct HeldLock {
  std::atomic<bool> ready{false};
  std::atomic<bool> release{false};
  std::thread thread;

  HeldLock()
      : thread([this] {
          RenderLock lock;
          ready.store(true);
          while (!release.load()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
          }
        }) {}

  ~HeldLock() { finish(); }

  void waitReady() const {
    while (!ready.load()) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  }

  void finish() {
    if (!thread.joinable()) return;
    release.store(true);
    thread.join();
  }
};

struct PageResult {
  uint32_t page = 0;
};
struct MenuResult {
  int action = -1;
  uint8_t orientation = 0;
  uint8_t pageTurnOption = 0;
};
struct ActivityResult {
  bool isCancelled = false;
  std::variant<PageResult, MenuResult> data;
};
using ActivityResultHandler = std::function<void(const ActivityResult&)>;

namespace xtc {
struct PageInfo {
  uint16_t width = 528;
  uint16_t height = 792;
  uint8_t bitDepth = 1;
};
inline const char* errorToString(int) { return ""; }
}  // namespace xtc

struct ScreenshotInfo {
  enum class ReaderType { Xtc };
  ReaderType readerType = ReaderType::Xtc;
  char title[64]{};
  uint32_t totalPages = 0;
  uint32_t progressPercent = 0;
  uint32_t endProgressPercent = 0;
  int currentPage = 0;
};

// The initial-progress checks load a book that has no progress.bin yet.
class HalFile {
 public:
  size_t read(void*, size_t) { return 0; }
};
class HalStorage {
 public:
  static HalStorage& getInstance() {
    static HalStorage storage;
    return storage;
  }
  bool openFileForRead(const char*, const std::string&, HalFile&) { return false; }
};
#define Storage HalStorage::getInstance()
bool ProgressFile::openForRead(const char* module, const std::string& cachePath, HalFile& file) {
  return Storage.openFileForRead(module, cachePath + "/progress.bin", file);
}

struct Xtc {
  uint32_t pageCount = 10;
  std::vector<int> chapters{1};
  uint16_t pageWidth = 528;
  uint16_t pageHeight = 792;
  uint8_t pageBitDepth = 1;
  std::vector<xtc::PageInfo> pageGeometry;
  mutable int pageInfoCalls = 0;
  bool pageInfoFails = false;
  std::string cachePath = "/.crosspoint/cache";

  bool hasChapters() const { return !chapters.empty(); }
  std::string getTitle() const { return "rotation test"; }
  const std::vector<int>& getChapters() const { return chapters; }
  uint32_t getPageCount() const { return pageCount; }
  uint32_t calculateProgress(uint32_t page) const {
    return pageCount == 0 ? 0 : (page + 1u) * 100u / pageCount;
  }
  std::string getCachePath() const { return cachePath; }
  bool getPageInfo(uint32_t page, xtc::PageInfo& info) const {
    ++pageInfoCalls;
    if (pageInfoFails) return false;
    info = page < pageGeometry.size() ? pageGeometry[page] : xtc::PageInfo{pageWidth, pageHeight, pageBitDepth};
    return true;
  }
  int getLastError() const { return 0; }
};

struct XtcReaderChapterSelectionActivity {
  template <typename... Args>
  explicit XtcReaderChapterSelectionActivity(Args&&...) {}
};

struct XtcReaderMenuActivity {
  enum class Action : int { Chapters, Zoom, Rotation };
  static bool lastHasChapters;
  XtcReaderMenuActivity(GfxRenderer&, MappedInputManager&, bool hasChapters) { lastHasChapters = hasChapters; }
};
bool XtcReaderMenuActivity::lastHasChapters = false;

template <typename T, typename... Args>
std::unique_ptr<T> makeUniqueNoThrow(Args&&... args) {
  return std::make_unique<T>(std::forward<Args>(args)...);
}

struct GfxRenderer {
  enum class Orientation { Portrait, LandscapeClockwise, LandscapeCounterClockwise };
  struct Pixel {
    uint16_t x;
    uint16_t y;
    bool black;
  };
  int width = 528;
  int height = 792;
  Orientation orientation = Orientation::Portrait;
  int orientationChanges = 0;
  std::vector<Pixel> drawnPixels;
  // X3/X4 portrait bezel insets from BoardConfig::ViewableInsets defaults.
  int insetTop = 0;
  int insetRight = 0;
  int insetBottom = 0;
  int insetLeft = 0;
  int getScreenWidth() const { return width; }
  int getScreenHeight() const { return height; }
  void setOrientation(Orientation next) {
    orientation = next;
    ++orientationChanges;
    const bool landscape = next == Orientation::LandscapeClockwise || next == Orientation::LandscapeCounterClockwise;
    width = landscape ? 792 : 528;
    height = landscape ? 528 : 792;
  }
  void drawPixel(uint16_t x, uint16_t y, bool black) { drawnPixels.push_back(Pixel{x, y, black}); }
  void getOrientedViewableTRBL(int* top, int* right, int* bottom, int* left) const {
    *top = insetTop;
    *right = insetRight;
    *bottom = insetBottom;
    *left = insetLeft;
  }
};

uint32_t gMillis = 0;
int64_t gEpoch = 100;
int gProgressBp = 0;

uint32_t millis() { return gMillis; }

// Real HAL boundary used by the reader activities. HalGPIO::isXteinkDevice()
// checks BoardConfig::ACTIVE.board in lib/hal/HalGPIO.cpp; the harness keeps
// the same call shape and lets a check disable it without a real board profile.
struct HalGPIO {
  bool xteinkDevice = true;
  bool isXteinkDevice() const { return xteinkDevice; }
};
HalGPIO gpio;

namespace trustedtime {
inline int64_t trustedNow() { return gEpoch; }
}  // namespace trustedtime

// Faithful model of the real EndOfBookOptions input contract
// (src/activities/reader/EndOfBookOptions.cpp). Compiling the real class would
// pull in UiAppHost/freeink::ui row routing; the physical-button dispatch and
// the menu-active gate below mirror handleMenuInput() exactly, including the
// Confirm -> Back -> NavPrevious/NavNext order.
struct EndOfBookOptions {
  enum class Action { None, Redraw, OpenBook, GoHome, LastPage };

  bool loaded = true;
  int nameCount = 1;  // one suggestion; the menu also renders a trailing "Home" row.
  int selector = 0;
  int redrawCount = 0;
  int lastPageCount = 0;

  bool menuActive() const { return loaded && nameCount > 0; }

  Action handleMenuInput(const MappedInputManager& input, std::string* openPath) {
    const bool usePress = SETTINGS.longPressButtonBehavior == CrossPointSettings::OFF;
    const auto triggered = [&](MappedInputManager::Button button) {
      return usePress ? input.wasPressed(button) : input.wasReleased(button);
    };
    if (input.wasReleased(MappedInputManager::Button::Confirm)) {
      if (selector < nameCount) {
        if (openPath) *openPath = "suggestion.epub";
        return Action::OpenBook;
      }
      return Action::GoHome;
    }
    if (input.wasReleased(MappedInputManager::Button::Back) &&
        input.getHeldTime() < ReaderUtils::GO_HOME_MS) {
      ++lastPageCount;
      return Action::LastPage;
    }
    const int itemCount = nameCount + 1;  // + the "Home" entry.
    if (triggered(MappedInputManager::Button::NavPrevious)) {
      selector = (selector + itemCount - 1) % itemCount;
      ++redrawCount;
      return Action::Redraw;
    }
    if (triggered(MappedInputManager::Button::NavNext)) {
      selector = (selector + 1) % itemCount;
      ++redrawCount;
      return Action::Redraw;
    }
    return Action::None;
  }
};

struct ReaderActivity {
  virtual ~ReaderActivity() = default;

  MappedInputManager mappedInput;
  GfxRenderer renderer;
  ReaderSession readerSession;
  ActivityManager activityManager;
  std::string bookPath = "book.xtc";
  std::unique_ptr<EndOfBookOptions> endOfBookOptions;
  std::atomic<bool> endOfBookOptionsReady{false};
  int updateCount = 0;
  int goHomeCount = 0;
  bool sessionTurnRecorded = false;
  int chapterMenuLaunches = 0;
  int readerMenuLaunches = 0;
  int lastActivityKind = 0;

  void onGoHome() { ++goHomeCount; }
  virtual void onExit() {}
  virtual void prepareForSleep() {}
@RA_REMOTE_PAGE_TURN@
  virtual bool pageTurn(bool) = 0;
  virtual bool skipPages(int) = 0;
  virtual bool handleFormatInput() { return false; }
  virtual bool suppressesFrontPageTurn() const { return false; }
  virtual bool suppressesBackNavigation() const { return false; }
  virtual bool usesZoomButtonInput() const { return false; }
  virtual bool getSessionPageIdentity(uint32_t&) const { return false; }
  virtual int getProgressBasisPoints() const { return gProgressBp; }
  virtual bool isAtEndOfBook() const { return false; }
  virtual void onReturnFromEndOfBook() {}

  void requestUpdate() { ++updateCount; }
  void rememberBookOnceRendered() {}
  void clearEndOfBookOptionsIfNeeded() {}
  // Faithful model of ReaderActivity::handleEndOfBookMenu(): the real method's
  // defaulted argument cannot survive the method-extraction harness, so the
  // dispatch is inlined here to drive the real menu input contract.
  bool handleEndOfBookMenu(bool suppressConfirmRelease = false) {
    if (suppressConfirmRelease || !isAtEndOfBook() || !endOfBookOptions ||
        !endOfBookOptionsReady.load(std::memory_order_acquire) || !endOfBookOptions->menuActive()) {
      return false;
    }
    std::string openPath;
    switch (endOfBookOptions->handleMenuInput(mappedInput, &openPath)) {
      case EndOfBookOptions::Action::OpenBook:
        activityManager.goToReader(openPath);
        return true;
      case EndOfBookOptions::Action::GoHome:
        onGoHome();
        return true;
      case EndOfBookOptions::Action::LastPage:
        onReturnFromEndOfBook();
        requestUpdate();
        return true;
      case EndOfBookOptions::Action::Redraw:
        requestUpdate();
        return true;
      case EndOfBookOptions::Action::None:
        return false;
    }
    return false;
  }
  ReaderSession& session() { return readerSession; }
  void completeSessionRenderForTest() { completeSessionRender(); }

@RA_DECLS@
};

class XtcReaderActivity : public ReaderActivity {
 public:
  enum class StatusBarOverlayPosition { Bottom, Top };
  enum class PageEntry { Top, Bottom };

  struct StatusBarBand {
    bool visible = false;
    int clearY = 0;
    int clearHeight = 0;
    int paddingBottom = 0;
  };
  struct ViewportBounds {
    int32_t originX = 0;
    int32_t originY = 0;
    uint16_t width = 0;
    uint16_t height = 0;
  };

  std::shared_ptr<Xtc> xtc = std::make_shared<Xtc>();
  TrackedPage currentPage;
  bool useLivePageProgress = false;
  int getProgressBasisPoints() const override {
    return useLivePageProgress ? static_cast<int>(xtc->calculateProgress(currentPage.load())) * 100 : gProgressBp;
  }
  xtczoom::ViewState zoom;
  PageEntry pageEntry = PageEntry::Top;
  uint32_t zoomPage = UINT32_MAX;
  std::atomic<uint32_t> pendingProgressPage{UINT32_MAX};
  std::atomic<bool> viewportDirty{true};
  std::atomic<uint32_t> autoFitPage{UINT32_MAX};
  std::atomic<uint32_t> autoBottomPage{UINT32_MAX};
  uint32_t lastSavedPage = UINT32_MAX;
  std::atomic<bool> closing{false};
  static constexpr uint8_t kFrontLeftOwned = 1u << 0;
  static constexpr uint8_t kFrontRightOwned = 1u << 1;
  uint8_t frontPressOwnedMask = 0;
  bool chapterMenuTracking = false;

  struct ButtonHold {
    bool tracked = false;
    bool longHandled = false;
    bool zoomOwned = false;
    bool startedAtEnd = false;
    unsigned long startedAt = 0;
  };
  struct ButtonSample {
    bool pressed = false;
    bool pressEdge = false;
    bool releaseEdge = false;
    bool longHandled = false;
    bool zoomOwned = false;
    bool startedAtEnd = false;
    unsigned long heldMs = 0;
  };
  ButtonHold backHold;
  ButtonHold confirmHold;
  bool zoomFrontOnlyConsumed = false;
  bool zoomBackReleaseConsumed = false;

  static uint8_t frontOwnershipBit(const xtczoom::Button button) {
    switch (button) {
      case xtczoom::Button::FrontLeft:
        return kFrontLeftOwned;
      case xtczoom::Button::FrontRight:
        return kFrontRightOwned;
      default:
        return 0;
    }
  }

  int renderedPageCount = 0;
  uint32_t lastRenderedPage = UINT32_MAX;
  ActivityResultHandler resultHandler;

  bool suppressesFrontPageTurn() const override {
    // Mirrors src/activities/reader/XtcReaderActivity.h: owned front gesture
    // stays suppressed at end-of-book; only zoom without an owned front is
    // released there.
    return frontPressOwnedMask != 0 || (zoom.mode != xtczoom::Mode::Normal && !isAtEndOfBook());
  }
  bool suppressesBackNavigation() const override {
    return backHold.zoomOwned || zoomBackReleaseConsumed ||
           (zoom.mode != xtczoom::Mode::Normal && !isAtEndOfBook() &&
            mappedInput.isPressed(MappedInputManager::Button::Back));
  }
  bool usesZoomButtonInput() const override {
    return zoom.mode != xtczoom::Mode::Normal || frontPressOwnedMask != 0 || backHold.zoomOwned ||
           confirmHold.zoomOwned ||
           mappedInput.hasZoomOwnedInput();
  }
  bool renderCurrentPassForTest(const uint8_t* pageBuffer, size_t pageBufferSize, uint16_t pageWidth,
                                uint16_t pageHeight, uint8_t bitDepth, xtcpage::RenderPass pass);
@SESSION_IDENTITY_OVERRIDE@

  // renderPage is deliberately blacklisted (it pulls the display renderer);
  // renderBook's real body records through this seam instead. Both the current
  // page-taking signature and the develop no-argument signature are kept so
  // the harness follows renderBook after the zoom-only changes are gated.
  void renderPage() { renderPage(currentPage.load()); }
  void renderPage(uint32_t page) {
    ++renderedPageCount;
    lastRenderedPage = page;
  }
  template <typename T>
  void startActivityForResult(std::unique_ptr<T>&&, ActivityResultHandler handler) {
    if constexpr (std::is_same_v<T, XtcReaderMenuActivity>) {
      ++readerMenuLaunches;
      lastActivityKind = 2;
    } else if constexpr (std::is_same_v<T, XtcReaderChapterSelectionActivity>) {
      ++chapterMenuLaunches;
      lastActivityKind = 1;
    }
    resultHandler = std::move(handler);
  }

@DECLS@
};

@METHODS@

@RENDER_CURRENT_PASS@

@RA_METHODS@

class PlainReader : public ReaderActivity {
 public:
  bool pageTurn(bool) override { return false; }
  bool skipPages(int) override { return false; }
};

int fail(const char* message) {
  std::cerr << "FAIL: " << message << "\n";
  return 1;
}

struct RotationPanEventResultForTest {
  bool consumed;
  bool viewportChanged;
};

RotationPanEventResultForTest rotationPanEventForTest(XtcReaderActivity& activity, bool forward) {
  xtczoom::ButtonEvent event;
  event.button = forward ? xtczoom::Button::FrontRight : xtczoom::Button::FrontLeft;
  event.released = true;
  bool viewportChanged = false;
  const bool consumed = activity.applyZoomEventLocked(event, viewportChanged);
  return {consumed, viewportChanged};
}

bool waitBriefly(const std::atomic<bool>& done) {
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  return done.load();
}

struct ForcedRender {
  std::mutex mutex;
  std::condition_variable condition;
  bool requested = false;
  bool done = false;
  bool handoffCompleted = false;
  ReaderActivity* activity = nullptr;
};

ForcedRender* forcedRender = nullptr;

void renderAfterReleaseHook() {
  ForcedRender* forced = forcedRender;
  if (!forced) return;
  {
    std::lock_guard<std::mutex> guard(forced->mutex);
    forced->requested = true;
  }
  forced->condition.notify_all();

  std::unique_lock<std::mutex> lock(forced->mutex);
  forced->handoffCompleted =
      forced->condition.wait_for(lock, std::chrono::seconds(2), [forced] { return forced->done; });
}

int checkCombinedDwellRace() {
  XtcReaderActivity activity;
  activity.xtc->pageCount = 1000;
  activity.currentPage = 4;
  activity.syncPageViewport(4, 528, 792, 1);

  // Equal rounded progress on all three pages; identity must separate them.
  gProgressBp = 0;

  gMillis = 0;
  gEpoch = 100;
  {
    RenderLock lock;
    activity.completeSessionRenderForTest();
  }

  ForcedRender forced;
  forced.activity = &activity;
  forcedRender = &forced;
  RenderLock::afterRelease = renderAfterReleaseHook;
  std::thread renderThread([&forced] {
    std::unique_lock<std::mutex> lock(forced.mutex);
    if (!forced.condition.wait_for(lock, std::chrono::seconds(2), [&forced] { return forced.requested; })) {
      return;
    }
    lock.unlock();

    {
      RenderLock renderLock;
      forced.activity->completeSessionRenderForTest();
    }

    {
      std::lock_guard<std::mutex> guard(forced.mutex);
      forced.done = true;
    }
    forced.condition.notify_all();
  });

  gMillis = 1000;
  gEpoch = 101;
  auto& input = activity.mappedInput;
  input.releaseButton = MappedInputManager::Button::PageForward;
  input.releaseEdge = true;
  input.heldMs = 0;
  activity.loop();  // pageTurn(5), forced render(5), then notePageTurn()
  input.releaseEdge = false;

  RenderLock::afterRelease = nullptr;
  forcedRender = nullptr;
  renderThread.join();
  if (!forced.handoffCompleted) {
    return fail("forced render did not complete during the turn handoff");
  }

  // A zoom-only redraw on page 5 must not consume a late note for page 5.
  gMillis = 5000;
  gEpoch = 105;
  {
    RenderLock lock;
    activity.completeSessionRenderForTest();
  }

  // The next turn to page 6 must count only the real page-5 dwell.
  gMillis = 10000;
  gEpoch = 110;
  input.releaseButton = MappedInputManager::Button::PageForward;
  input.releaseEdge = true;
  activity.loop();
  input.releaseEdge = false;
  {
    RenderLock lock;
    activity.completeSessionRenderForTest();
  }

  // ReaderSession ignores dwells under MIN_DWELL_SECONDS (2s). The 1s page-4
  // interval is therefore not a contribution; the valid dwell is page 5's 9s.
  // The race would additionally count the 4s page-5 interval at the zoom
  // redraw and then count page 5 from its original anchor, producing 13s.
  if (activity.session().durationSeconds() != 9u) {
    std::cerr << "FAIL: combined pageTurn/note/render ordering double-counted dwell (duration="
              << activity.session().durationSeconds() << ", page=" << activity.currentPage.load() << ")\n";
    return 1;
  }
  if (activity.session().startProgressBp() != 0 || activity.session().endProgressBp() != 0) {
    return fail("equal-percent page test did not keep equal progress");
  }
  return 0;
}

int checkEpubNoteLockOrdering() {
  PlainReader reader;
  gProgressBp = 100;
  gMillis = 0;
  gEpoch = 100;
  {
    RenderLock lock;
    reader.completeSessionRenderForTest();
  }

  std::mutex mutex;
  std::condition_variable condition;
  bool holding = false;
  bool finishRender = false;

  std::thread renderThread([&] {
    RenderLock lock;
    {
      std::lock_guard<std::mutex> guard(mutex);
      holding = true;
    }
    condition.notify_all();

    std::unique_lock<std::mutex> waitLock(mutex);
    condition.wait(waitLock, [&] { return finishRender; });
    waitLock.unlock();

    gMillis = 10000;
    gEpoch = 110;
    reader.completeSessionRenderForTest();
  });

  bool gotHolding = false;
  {
    std::unique_lock<std::mutex> lock(mutex);
    gotHolding = condition.wait_for(lock, std::chrono::seconds(2), [&] { return holding; });
  }
  if (!gotHolding) {
    {
      std::lock_guard<std::mutex> guard(mutex);
      finishRender = true;
    }
    condition.notify_all();
    renderThread.join();
    return fail("EPUB render thread did not acquire the render lock");
  }

  gMillis = 5000;
  gEpoch = 105;
  std::atomic<bool> noteStarted{false};
  std::atomic<bool> noteReturnedEarly{false};
  std::thread noteThread([&] {
    noteStarted.store(true);
    reader.notePageTurn(true, true);
    noteReturnedEarly.store(true);
  });
  while (!noteStarted.load()) {
    std::this_thread::yield();
  }

  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  const bool returnedEarly = noteReturnedEarly.load();

  {
    std::lock_guard<std::mutex> guard(mutex);
    finishRender = true;
  }
  condition.notify_all();
  renderThread.join();
  noteThread.join();

  gMillis = 15000;
  gEpoch = 115;
  {
    RenderLock lock;
    reader.completeSessionRenderForTest();
  }

  if (returnedEarly) {
    return fail("EPUB notePageTurn did not wait for the in-progress render");
  }
  if (reader.session().durationSeconds() != 5u) {
    return fail("EPUB notePageTurn was consumed by the wrong render");
  }
  return 0;
}

int checkFrontHeldThroughZoomExit() {
  XtcReaderActivity activity;
  activity.xtc->pageCount = 20;
  activity.currentPage = 5;
  activity.zoom.mode = xtczoom::Mode::Zoom;
  activity.zoomPage = 5;
  xtczoom::setPage(activity.zoom, 528, 792, 528, 792);
  SETTINGS.longPressButtonBehavior = CrossPointSettings::CHAPTER_SKIP;

  auto& input = activity.mappedInput;
  const auto leftIndex = static_cast<size_t>(MappedInputManager::Button::Left);
  const auto backIndex = static_cast<size_t>(MappedInputManager::Button::Back);

  input.pressButton = MappedInputManager::Button::Left;
  input.pressEdge = true;
  input.heldByButton[leftIndex] = true;
  input.heldMsByButton[leftIndex] = 0;
  input.heldMs = 0;
  activity.loop();
  input.pressEdge = false;
  if (activity.zoom.mode != xtczoom::Mode::Zoom) {
    return fail("test setup: front press did not leave zoom active");
  }

  input.pressButton = MappedInputManager::Button::Back;
  input.pressEdge = true;
  input.heldByButton[backIndex] = true;
  input.heldMsByButton[backIndex] = 0;
  input.heldMs = 0;
  activity.loop();
  input.pressEdge = false;

  gMillis += ReaderUtils::SKIP_HOLD_MS;
  input.heldMsByButton[backIndex] = ReaderUtils::SKIP_HOLD_MS;
  input.heldMsByButton[leftIndex] = ReaderUtils::SKIP_HOLD_MS;
  input.heldMs = ReaderUtils::SKIP_HOLD_MS;
  activity.loop();
  if (activity.zoom.mode == xtczoom::Mode::Zoom) {
    return fail("test setup: long Back did not exit zoom");
  }
  input.heldByButton[backIndex] = false;

  // The front button was pressed while zoom owned it and is still held. Its
  // held frame must not become a shared long-press skip after zoom exits.
  activity.loop();

  if (activity.currentPage.load() != 5) {
    return fail("front button held through zoom exit triggered a page skip");
  }

  // Releasing the front button after zoom exit must only end the owned press.
  input.releaseButton = MappedInputManager::Button::Left;
  input.releaseEdge = true;
  input.heldByButton[leftIndex] = false;
  input.heldMs = 0;
  activity.loop();
  input.releaseEdge = false;

  if (activity.currentPage.load() != 5) {
    return fail("front button release after zoom exit leaked into page navigation");
  }
  return 0;
}

void primeLongZoomButton(XtcReaderActivity& activity, MappedInputManager::Button button,
                         unsigned long holdMs);

void releaseConfirm(XtcReaderActivity& activity) {
  activity.mappedInput.pressButton = MappedInputManager::Button::Confirm;
  activity.mappedInput.pressEdge = true;
  activity.handleFormatInput();
  activity.mappedInput.pressEdge = false;
  activity.mappedInput.releaseButton = MappedInputManager::Button::Confirm;
  activity.mappedInput.releaseEdge = true;
  activity.handleFormatInput();
  activity.mappedInput.releaseEdge = false;
}

#if XTC_ZOOM_SUPPORTED
int checkReaderMenuEntryAndResults() {
  XtcReaderActivity rotation;
  rotation.xtc->chapters = {1, 5};
  releaseConfirm(rotation);
  if (rotation.readerMenuLaunches != 1 || rotation.chapterMenuLaunches != 0 ||
      rotation.lastActivityKind != 2 || !XtcReaderMenuActivity::lastHasChapters) {
    return fail("fresh Confirm release did not open the chapter-capable reader menu");
  }

  ActivityResult selectedRotation;
  selectedRotation.data = MenuResult{static_cast<int>(XtcReaderMenuActivity::Action::Rotation), 0, 0};
  rotation.resultHandler(selectedRotation);
  if (rotation.zoom.mode != xtczoom::Mode::Rotation ||
      rotation.renderer.orientation != GfxRenderer::Orientation::LandscapeCounterClockwise) {
    return fail("reader-menu Rotation result did not enter Rotation");
  }

  XtcReaderActivity zoom;
  releaseConfirm(zoom);
  ActivityResult selectedZoom;
  selectedZoom.data = MenuResult{static_cast<int>(XtcReaderMenuActivity::Action::Zoom), 0, 0};
  zoom.resultHandler(selectedZoom);
  if (zoom.zoom.mode != xtczoom::Mode::Zoom || zoom.renderer.orientation != GfxRenderer::Orientation::Portrait) {
    return fail("reader-menu Zoom result did not enter Zoom");
  }

  XtcReaderActivity cancelled;
  releaseConfirm(cancelled);
  ActivityResult cancel;
  cancel.isCancelled = true;
  cancel.data = MenuResult{};
  cancelled.resultHandler(cancel);
  if (cancelled.zoom.mode != xtczoom::Mode::Normal || cancelled.readerMenuLaunches != 1) {
    return fail("cancelling the reader menu changed the reader mode");
  }

  XtcReaderActivity chapters;
  chapters.xtc->chapters = {1, 5};
  releaseConfirm(chapters);
  ActivityResult selectChapters;
  selectChapters.data = MenuResult{static_cast<int>(XtcReaderMenuActivity::Action::Chapters), 0, 0};
  chapters.resultHandler(selectChapters);
  if (chapters.chapterMenuLaunches != 1 || chapters.lastActivityKind != 1) {
    return fail("Chapters reader-menu result did not open the existing chapter activity");
  }
  ActivityResult chapterSelected;
  chapterSelected.data = PageResult{7};
  chapters.resultHandler(chapterSelected);
  if (chapters.currentPage.load() != 7) {
    return fail("chapter selection result did not update the reader page");
  }

  XtcReaderActivity chapterBack;
  chapterBack.xtc->chapters = {1, 5};
  chapterBack.currentPage = 4;
  releaseConfirm(chapterBack);
  chapterBack.resultHandler(selectChapters);
  ActivityResult chapterCancelled;
  chapterCancelled.isCancelled = true;
  auto chapterHandler = std::move(chapterBack.resultHandler);
  chapterHandler(chapterCancelled);
  if (chapterBack.readerMenuLaunches != 2 || chapterBack.lastActivityKind != 2 ||
      chapterBack.currentPage.load() != 4 || !chapterBack.chapterMenuTracking) {
    return fail("Back from chapters did not return to the reader menu without changing the page");
  }
  auto reopenedMenuHandler = std::move(chapterBack.resultHandler);
  reopenedMenuHandler(cancel);
  if (chapterBack.readerMenuLaunches != 2 || chapterBack.chapterMenuTracking) {
    return fail("Back from the reopened reader menu did not return to the page");
  }

  XtcReaderActivity noChapters;
  noChapters.xtc->chapters.clear();
  releaseConfirm(noChapters);
  if (noChapters.readerMenuLaunches != 1 || XtcReaderMenuActivity::lastHasChapters) {
    return fail("reader menu did not receive the missing-chapters state");
  }
  return 0;
}

int checkReaderMenuChapterDwellExclusion() {
  XtcReaderActivity activity;
  activity.xtc->pageCount = 20;
  activity.xtc->chapters = {1, 5};
  activity.currentPage = 5;

  gMillis = 0;
  gEpoch = 100;
  {
    RenderLock lock;
    activity.completeSessionRenderForTest();
  }

  gMillis = 10000;
  gEpoch = 110;
  activity.openReaderMenu();
  ActivityResult selectChapters;
  selectChapters.data = MenuResult{static_cast<int>(XtcReaderMenuActivity::Action::Chapters), 0, 0};
  activity.resultHandler(selectChapters);
  if (activity.chapterMenuLaunches != 1) {
    return fail("reader-menu Chapters result did not open its child for dwell test");
  }

  gMillis = 30000;
  gEpoch = 130;
  ActivityResult chapterCancelled;
  chapterCancelled.isCancelled = true;
  auto chapterHandler = std::move(activity.resultHandler);
  chapterHandler(chapterCancelled);
  if (activity.readerMenuLaunches != 2 || !activity.chapterMenuTracking) {
    return fail("chapter cancellation did not reopen the reader menu and retain dwell exclusion");
  }

  gMillis = 40000;
  gEpoch = 140;
  ActivityResult menuCancelled;
  menuCancelled.isCancelled = true;
  auto menuHandler = std::move(activity.resultHandler);
  menuHandler(menuCancelled);

  {
    RenderLock lock;
    activity.readerSession.noteTurn(true, true);
  }
  gMillis = 45000;
  gEpoch = 145;
  {
    RenderLock lock;
    activity.completeSessionRenderForTest();
  }
  if (activity.session().durationSeconds() != 5u) {
    return fail("menu-to-chapter dwell was counted or counted more than once");
  }
  return 0;
}
#endif

int checkLongConfirmPreferenceEntry() {
  struct Case {
    uint8_t preference;
    xtczoom::Mode expected;
  };
  const Case cases[] = {
      {0, xtczoom::Mode::Zoom},
      {1, xtczoom::Mode::Rotation},
  };

  for (const Case& testCase : cases) {
    XtcReaderActivity activity;
    activity.xtc->pageCount = 20;
    activity.currentPage = 5;
    SETTINGS.xtcLongConfirmAction = testCase.preference;
    primeLongZoomButton(activity, MappedInputManager::Button::Confirm, ReaderUtils::SKIP_HOLD_MS);

    if (!activity.handleZoomInput()) {
      return fail("long Confirm shortcut was not consumed");
    }
    if (activity.zoom.mode != testCase.expected) {
      return fail("long Confirm did not enter the selected reader mode");
    }
    if (activity.renderer.orientation !=
        (testCase.expected == xtczoom::Mode::Rotation ? GfxRenderer::Orientation::LandscapeCounterClockwise
                                                       : GfxRenderer::Orientation::Portrait)) {
      return fail("long Confirm did not set the selected mode's orientation");
    }
  }

  // Invalid values must resolve to the default Zoom shortcut, not enter a
  // third state or leave the reader in its previous mode.
  XtcReaderActivity invalid;
  invalid.xtc->pageCount = 20;
  invalid.currentPage = 5;
  SETTINGS.xtcLongConfirmAction = 255;
  primeLongZoomButton(invalid, MappedInputManager::Button::Confirm, ReaderUtils::SKIP_HOLD_MS);
  if (!invalid.handleZoomInput() || invalid.zoom.mode != xtczoom::Mode::Zoom) {
    return fail("invalid long Confirm preference did not fall back to Zoom");
  }

  // The shortcut is an entry preference only: long Confirm in either active
  // mode exits to portrait Normal regardless of its configured value.
  for (const auto activeMode : {xtczoom::Mode::Zoom, xtczoom::Mode::Rotation}) {
    XtcReaderActivity active;
    active.xtc->pageCount = 20;
    active.currentPage = 5;
    active.zoom.mode = activeMode;
    SETTINGS.xtcLongConfirmAction = 1;
    if (activeMode == xtczoom::Mode::Rotation) {
      active.zoom.rotation = xtczoom::Rotation::Clockwise;
      active.renderer.setOrientation(GfxRenderer::Orientation::LandscapeClockwise);
    }
    primeLongZoomButton(active, MappedInputManager::Button::Confirm, ReaderUtils::SKIP_HOLD_MS);
    if (!active.handleZoomInput() || active.zoom.mode != xtczoom::Mode::Normal ||
        active.renderer.orientation != GfxRenderer::Orientation::Portrait) {
      return fail("long Confirm did not exit an active mode to portrait Normal");
    }
  }
  return 0;
}

void prepareZoomActivity(XtcReaderActivity& activity) {
  activity.xtc->pageCount = 20;
  activity.currentPage = 5;
  activity.zoom.mode = xtczoom::Mode::Zoom;
  activity.zoomPage = 5;
  xtczoom::setPage(activity.zoom, 528, 792, 528, 792);
  SETTINGS.longPressButtonBehavior = CrossPointSettings::CHAPTER_SKIP;
}

void ownFrontPress(XtcReaderActivity& activity, MappedInputManager::Button front) {
  auto& input = activity.mappedInput;
  const auto index = static_cast<size_t>(front);
  input.pressButton = front;
  input.pressEdge = true;
  input.heldByButton[index] = true;
  input.heldMsByButton[index] = 0;
  input.heldMs = 0;
  activity.loop();
  input.pressEdge = false;
}

void normalFrontClick(XtcReaderActivity& activity, MappedInputManager::Button front) {
  auto& input = activity.mappedInput;
  const auto index = static_cast<size_t>(front);

  input.pressButton = front;
  input.pressEdge = true;
  input.heldByButton[index] = true;
  input.heldMsByButton[index] = 0;
  input.heldMs = 0;
  activity.loop();
  input.pressEdge = false;

  input.releaseButton = front;
  input.releaseEdge = true;
  input.heldByButton[index] = false;
  activity.loop();
  input.releaseEdge = false;
}

// A long zoom gesture must start from a real press edge. The zoom sampler no
// longer borrows the SDK's shared group timer when a press edge was missed.
void primeLongZoomButton(XtcReaderActivity& activity, MappedInputManager::Button button,
                         unsigned long holdMs = ReaderUtils::SKIP_HOLD_MS) {
  auto& input = activity.mappedInput;
  const auto index = static_cast<size_t>(button);

  gMillis = 0;
  input.pressEdgeByButton[index] = true;
  input.heldByButton[index] = true;
  input.heldMs = 0;
  input.heldMsByButton[index] = 0;
  activity.handleZoomInput();
  input.pressEdgeByButton[index] = false;

  gMillis = holdMs;
  input.heldMs = holdMs;
  input.heldMsByButton[index] = holdMs;
}

int checkRemoteBackBeforeRender() {
  XtcReaderActivity activity;
  activity.xtc->pageCount = 20;
  activity.currentPage = 5;
  gProgressBp = 0;

  gMillis = 0;
  gEpoch = 100;
  {
    RenderLock lock;
    activity.completeSessionRenderForTest();
  }

  auto& input = activity.mappedInput;
  gMillis = 1000;
  gEpoch = 101;
  input.releaseButton = MappedInputManager::Button::PageForward;
  input.releaseEdge = true;
  input.heldMs = 0;
  activity.loop();  // local forward to page 6, note recorded under lock
  input.releaseEdge = false;
  if (activity.currentPage.load() != 6) {
    return fail("test setup: local forward did not reach page 6");
  }

  gMillis = 2000;
  gEpoch = 102;
  if (!activity.remotePageTurn(false, false) || activity.currentPage.load() != 5) {
    return fail("test setup: remote backward did not return to page 5");
  }

  // The forward note belongs to page 6. Rendering page 5 must not consume it.
  gMillis = 3000;
  gEpoch = 103;
  {
    RenderLock lock;
    activity.completeSessionRenderForTest();
  }

  gMillis = 4000;
  gEpoch = 104;
  input.releaseButton = MappedInputManager::Button::PageForward;
  input.releaseEdge = true;
  activity.loop();  // forward to page 6 again
  input.releaseEdge = false;
  if (activity.currentPage.load() != 6) {
    return fail("test setup: second forward did not reach page 6");
  }

  gMillis = 10000;
  gEpoch = 110;
  {
    RenderLock lock;
    activity.completeSessionRenderForTest();
  }

  // Page 5 was visible from t=0 to t=10000. The cancelled page-6 note must not
  // add the page-5 redraw interval again.
  if (activity.session().durationSeconds() != 10u) {
    std::cerr << "FAIL: remote backward before render let a cancelled forward note count (duration="
              << activity.session().durationSeconds() << ", page=" << activity.currentPage.load() << ")\n";
    return 1;
  }
  return 0;
}

int checkFrontSameFrameExitRelease() {
  struct Case {
    MappedInputManager::Button front;
    MappedInputManager::Button exit;
    uint32_t expectedPage;
    const char* name;
  };
  const Case cases[] = {
      {MappedInputManager::Button::Left, MappedInputManager::Button::Back, 4, "left/back"},
      {MappedInputManager::Button::Right, MappedInputManager::Button::Back, 6, "right/back"},
      {MappedInputManager::Button::Left, MappedInputManager::Button::Confirm, 4, "left/confirm"},
      {MappedInputManager::Button::Right, MappedInputManager::Button::Confirm, 6, "right/confirm"},
  };

  for (const Case& testCase : cases) {
    XtcReaderActivity activity;
    prepareZoomActivity(activity);
    ownFrontPress(activity, testCase.front);

    auto& input = activity.mappedInput;
    const auto exitIndex = static_cast<size_t>(testCase.exit);
    const auto frontIndex = static_cast<size_t>(testCase.front);

    // Long exit and the front release arrive in the same frame. Prime the
    // exit button as a local press first, then advance the shared clock so the
    // long threshold is reached without a fresh press edge.
    input.pressButton = testCase.exit;
    input.pressEdge = true;
    input.heldByButton[exitIndex] = true;
    input.heldMsByButton[exitIndex] = 0;
    input.heldMs = 0;
    activity.loop();
    input.pressEdge = false;

    gMillis += ReaderUtils::SKIP_HOLD_MS;
    input.heldMsByButton[exitIndex] = ReaderUtils::SKIP_HOLD_MS;
    input.heldMs = ReaderUtils::SKIP_HOLD_MS;
    input.releaseButton = testCase.front;
    input.releaseEdge = true;
    input.heldByButton[frontIndex] = false;
    activity.loop();
    input.releaseEdge = false;
    input.heldByButton[exitIndex] = false;

    if (activity.zoom.mode == xtczoom::Mode::Zoom) {
      std::cerr << "FAIL: " << testCase.name << " exit did not leave zoom\n";
      return 1;
    }
    if (activity.currentPage.load() != 5) {
      return fail("owned front release changed the page on the zoom-exit frame");
    }

    normalFrontClick(activity, testCase.front);
    if (activity.currentPage.load() != testCase.expectedPage) {
      std::cerr << "FAIL: " << testCase.name
                << " same-frame front release left ownership stuck (page=" << activity.currentPage.load() << ")\n";
      return 1;
    }
  }
  return 0;
}

int checkFrontMultiHoldOwnership() {
  struct Case {
    MappedInputManager::Button first;
    MappedInputManager::Button second;
    MappedInputManager::Button exit;
    const char* name;
  };
  const Case cases[] = {
      {MappedInputManager::Button::Left, MappedInputManager::Button::Right, MappedInputManager::Button::Back,
       "left-first/back"},
      {MappedInputManager::Button::Right, MappedInputManager::Button::Left, MappedInputManager::Button::Back,
       "right-first/back"},
      {MappedInputManager::Button::Left, MappedInputManager::Button::Right, MappedInputManager::Button::Confirm,
       "left-first/confirm"},
      {MappedInputManager::Button::Right, MappedInputManager::Button::Left, MappedInputManager::Button::Confirm,
       "right-first/confirm"},
  };

  for (const Case& testCase : cases) {
    XtcReaderActivity activity;
    prepareZoomActivity(activity);
    ownFrontPress(activity, testCase.first);

    auto& input = activity.mappedInput;
    const auto firstIndex = static_cast<size_t>(testCase.first);
    const auto secondIndex = static_cast<size_t>(testCase.second);
    const auto exitIndex = static_cast<size_t>(testCase.exit);

    // Press the second front button while the first remains held.
    input.pressButton = testCase.second;
    input.pressEdge = true;
    input.heldByButton[secondIndex] = true;
    input.heldMsByButton[secondIndex] = 0;
    input.heldMs = 0;
    activity.loop();
    input.pressEdge = false;

    // Exit zoom while both are held. Prime the exit button first so its own
    // press age, not the already-held fronts', reaches the long threshold.
    input.pressButton = testCase.exit;
    input.pressEdge = true;
    input.heldByButton[exitIndex] = true;
    input.heldMsByButton[exitIndex] = 0;
    input.heldMs = 0;
    activity.loop();
    input.pressEdge = false;

    gMillis += ReaderUtils::SKIP_HOLD_MS;
    input.heldMsByButton[exitIndex] = ReaderUtils::SKIP_HOLD_MS;
    input.heldMs = ReaderUtils::SKIP_HOLD_MS;
    activity.loop();
    input.heldByButton[exitIndex] = false;

    if (activity.zoom.mode == xtczoom::Mode::Zoom) {
      std::cerr << "FAIL: " << testCase.name << " exit did not leave zoom\n";
      return 1;
    }

    // Release one front button; the other is still held and must stay owned.
    input.releaseButton = testCase.first;
    input.releaseEdge = true;
    input.heldByButton[firstIndex] = false;
    activity.loop();
    input.releaseEdge = false;

    input.heldByButton[secondIndex] = true;
    input.heldMsByButton[secondIndex] = ReaderUtils::SKIP_HOLD_MS;
    input.heldMs = ReaderUtils::SKIP_HOLD_MS;
    const uint32_t pageBefore = activity.currentPage.load();
    activity.loop();

    if (activity.currentPage.load() != pageBefore) {
      std::cerr << "FAIL: " << testCase.name
                << " releasing one front button exposed the still-held other as a page skip\n";
      return 1;
    }
  }
  return 0;
}

void longBackExit(XtcReaderActivity& activity) {
  auto& input = activity.mappedInput;
  const auto backIndex = static_cast<size_t>(MappedInputManager::Button::Back);
  input.pressButton = MappedInputManager::Button::Back;
  input.pressEdge = true;
  input.heldByButton[backIndex] = true;
  input.heldMsByButton[backIndex] = 0;
  input.heldMs = 0;
  activity.loop();
  input.pressEdge = false;

  gMillis += ReaderUtils::SKIP_HOLD_MS;
  input.heldMsByButton[backIndex] = ReaderUtils::SKIP_HOLD_MS;
  input.heldMs = ReaderUtils::SKIP_HOLD_MS;
  activity.loop();
  input.heldByButton[backIndex] = false;
}

int checkFrontReleaseOffscreen() {
  const MappedInputManager::Button fronts[] = {MappedInputManager::Button::Left,
                                               MappedInputManager::Button::Right};
  const uint32_t expectedPages[] = {4, 6};

  for (size_t i = 0; i < 2; ++i) {
    // The owned Back release and the front release are lost off-screen.
    {
      XtcReaderActivity activity;
      prepareZoomActivity(activity);
      ownFrontPress(activity, fronts[i]);
      longBackExit(activity);
      if (activity.zoom.mode == xtczoom::Mode::Zoom) return fail("test setup: long Back did not exit zoom");

      auto& input = activity.mappedInput;
      const auto frontIndex = static_cast<size_t>(fronts[i]);
      input.releaseEdgeByButton[static_cast<size_t>(MappedInputManager::Button::Back)] = true;
      input.releaseEdgeByButton[frontIndex] = true;
      input.heldByButton[frontIndex] = false;
      // Model a release frame lost off-screen (sleep or a child activity): the
      // reader never samples it.
      input.releaseEdgeByButton[static_cast<size_t>(MappedInputManager::Button::Back)] = false;
      input.releaseEdgeByButton[frontIndex] = false;

      normalFrontClick(activity, fronts[i]);
      if (activity.currentPage.load() != expectedPages[i]) {
        std::cerr << "FAIL: front " << static_cast<int>(fronts[i])
                  << " stayed owned after an off-screen release frame (page="
                  << activity.currentPage.load() << ")\n";
        return 1;
      }
    }

    // The release happens in a child activity; the reader resumes afterwards.
    {
      XtcReaderActivity activity;
      prepareZoomActivity(activity);
      ownFrontPress(activity, fronts[i]);
      longBackExit(activity);
      if (activity.zoom.mode == xtczoom::Mode::Zoom) return fail("test setup: long Back did not exit zoom");

      activity.openChapterSelection();
      if (!activity.resultHandler) return fail("test setup: child activity was not captured");

      auto& input = activity.mappedInput;
      const auto frontIndex = static_cast<size_t>(fronts[i]);
      input.releaseEdgeByButton[frontIndex] = true;
      input.heldByButton[frontIndex] = false;
      // The child handles this release; the reader loop is not called.
      input.releaseEdgeByButton[frontIndex] = false;

      ActivityResult result;
      result.data = PageResult{5};
      activity.resultHandler(result);

      normalFrontClick(activity, fronts[i]);
      if (activity.currentPage.load() != expectedPages[i]) {
        std::cerr << "FAIL: front " << static_cast<int>(fronts[i])
                  << " stayed owned after release in a child activity (page=" << activity.currentPage.load()
                  << ")\n";
        return 1;
      }
    }
  }
  return 0;
}

int checkFrontSimultaneousEdges() {
  // Both presses in one frame: both must be owned independently.
  {
    XtcReaderActivity activity;
    prepareZoomActivity(activity);
    auto& input = activity.mappedInput;
    const auto leftIndex = static_cast<size_t>(MappedInputManager::Button::Left);
    const auto rightIndex = static_cast<size_t>(MappedInputManager::Button::Right);

    input.pressEdgeByButton[leftIndex] = true;
    input.pressEdgeByButton[rightIndex] = true;
    input.heldByButton[leftIndex] = true;
    input.heldByButton[rightIndex] = true;
    input.heldMs = 0;
    activity.loop();
    input.pressEdgeByButton[leftIndex] = false;
    input.pressEdgeByButton[rightIndex] = false;

    longBackExit(activity);
    if (activity.zoom.mode == xtczoom::Mode::Zoom) return fail("test setup: long Back did not exit zoom");

    // Release Left; Right is still held and must remain owned.
    input.releaseEdgeByButton[leftIndex] = true;
    input.heldByButton[leftIndex] = false;
    activity.loop();
    input.releaseEdgeByButton[leftIndex] = false;

    input.heldMsByButton[rightIndex] = ReaderUtils::SKIP_HOLD_MS;
    input.heldMs = ReaderUtils::SKIP_HOLD_MS;
    const uint32_t pageBefore = activity.currentPage.load();
    activity.loop();
    if (activity.currentPage.load() != pageBefore) {
      return fail("simultaneous front presses did not own both buttons");
    }
  }

  // Two owned fronts released in one frame: both must clear, and the next
  // normal click must navigate.
  {
    XtcReaderActivity activity;
    prepareZoomActivity(activity);
    ownFrontPress(activity, MappedInputManager::Button::Left);
    ownFrontPress(activity, MappedInputManager::Button::Right);
    longBackExit(activity);
    if (activity.zoom.mode == xtczoom::Mode::Zoom) return fail("test setup: long Back did not exit zoom");

    auto& input = activity.mappedInput;
    const auto leftIndex = static_cast<size_t>(MappedInputManager::Button::Left);
    const auto rightIndex = static_cast<size_t>(MappedInputManager::Button::Right);
    input.releaseEdgeByButton[leftIndex] = true;
    input.releaseEdgeByButton[rightIndex] = true;
    input.heldByButton[leftIndex] = false;
    input.heldByButton[rightIndex] = false;
    activity.loop();
    input.releaseEdgeByButton[leftIndex] = false;
    input.releaseEdgeByButton[rightIndex] = false;

    normalFrontClick(activity, MappedInputManager::Button::Left);
    if (activity.currentPage.load() != 4) {
      return fail("simultaneous front releases left ownership behind");
    }
  }
  return 0;
}

int checkFrontHeldAcrossEndOfBook() {
  const MappedInputManager::Button fronts[] = {MappedInputManager::Button::Left,
                                               MappedInputManager::Button::Right};
  for (const MappedInputManager::Button front : fronts) {
    XtcReaderActivity activity;
    prepareZoomActivity(activity);
    activity.xtc->pageCount = 7;
    activity.currentPage = 5;
    ownFrontPress(activity, front);

    auto& input = activity.mappedInput;
    input.releaseButton = MappedInputManager::Button::PageForward;
    input.heldMs = 0;
    input.releaseEdge = true;
    activity.loop();  // page 6
    input.releaseEdge = false;
    input.releaseEdge = true;
    activity.loop();  // page 7: end of book
    input.releaseEdge = false;
    if (activity.currentPage.load() != 7) {
      return fail("test setup: side forward did not reach end of book");
    }

    // Side navigation still works while the front gesture remains owned.
    input.releaseButton = MappedInputManager::Button::PageBack;
    input.releaseEdge = true;
    activity.loop();
    input.releaseEdge = false;
    if (activity.currentPage.load() != 6) {
      return fail("side Back did not continue to work at end of book");
    }
    input.releaseButton = MappedInputManager::Button::PageForward;
    input.releaseEdge = true;
    activity.loop();
    input.releaseEdge = false;
    if (activity.currentPage.load() != 7) {
      return fail("side forward did not return to end of book");
    }

    const auto frontIndex = static_cast<size_t>(front);
    input.heldByButton[frontIndex] = true;
    input.heldMsByButton[frontIndex] = ReaderUtils::SKIP_HOLD_MS;
    input.heldMs = ReaderUtils::SKIP_HOLD_MS;
    const int goHomeBefore = activity.goHomeCount;
    activity.loop();

    if (activity.goHomeCount != goHomeBefore || activity.currentPage.load() != 7) {
      std::cerr << "FAIL: front " << static_cast<int>(front)
                << " activated the end-of-book action while still owned (page="
                << activity.currentPage.load() << ", goHome=" << activity.goHomeCount - goHomeBefore << ")\n";
      return 1;
    }
  }
  return 0;
}

int checkHeldFrontSkip() {
  XtcReaderActivity activity;
  activity.currentPage = 5;
  activity.zoom.mode = xtczoom::Mode::Zoom;
  xtczoom::setPage(activity.zoom, 528, 792, 528, 792);

  auto& input = activity.mappedInput;
  input.pressButton = MappedInputManager::Button::Left;
  input.pressEdge = true;
  input.heldButton = MappedInputManager::Button::Left;
  input.held = true;
  input.heldMs = 0;
  if (!activity.handleZoomInput()) {
    return fail("front pan press was not consumed by zoom");
  }

  input.pressEdge = false;
  input.heldMs = ReaderUtils::SKIP_HOLD_MS;
  const bool consumed = activity.handleZoomInput();
  if (!consumed) {
    const auto turn = ReaderUtils::detectPageTurn(input, activity.zoom.mode == xtczoom::Mode::Normal);
    if (turn.prev || turn.next) {
      return fail("held front pan frame leaked into detectPageTurn long-press skip");
    }
  }
  return 0;
}

int checkRemoteBackLocalForwardSameIdentity() {
  XtcReaderActivity activity;
  activity.xtc->pageCount = 100;
  activity.currentPage = 50;
  gMillis = 0;
  gEpoch = 100;
  activity.completeSessionRenderForTest();
  gMillis = 10000;
  gEpoch = 110;
  if (!activity.remotePageTurn(false, false) || !activity.pageTurn(true))
    return fail("navigation round trip could not return to the rendered page");
  activity.notePageTurn(true, true);
  activity.completeSessionRenderForTest();
  if (activity.readerSession.durationSeconds() != 10)
    return fail("same-identity navigation did not commit the first dwell");
  gMillis = 15000;
  gEpoch = 115;
  activity.pageTurn(true);
  activity.notePageTurn(true, true);
  activity.completeSessionRenderForTest();
  if (activity.readerSession.durationSeconds() != 15)
    return fail("a same-identity navigation counted the old dwell twice");
  return 0;
}

int checkSideReleaseAfterZoomExit() {
  for (const auto side : {MappedInputManager::Button::PageForward, MappedInputManager::Button::PageBack}) {
    XtcReaderActivity activity;
    prepareZoomActivity(activity);
    activity.xtc->pageCount = 100;
    activity.currentPage = 50;
    auto& input = activity.mappedInput;
    const auto sideIndex = static_cast<size_t>(side);
    const auto confirmIndex = static_cast<size_t>(MappedInputManager::Button::Confirm);
    gMillis = 0;
    input.heldByButton[sideIndex] = true;
    input.pressEdgeByButton[sideIndex] = true;
    activity.loop();
    input.pressEdgeByButton[sideIndex] = false;
    gMillis = 700;
    input.heldMs = 700;
    input.heldMsByButton[sideIndex] = 700;
    activity.loop();
    const auto afterLong = activity.currentPage.load();
    if (afterLong != (side == MappedInputManager::Button::PageForward ? 60u : 40u))
      return fail("the side long action did not navigate exactly once");
    gMillis = 800;
    input.heldByButton[confirmIndex] = true;
    input.pressEdgeByButton[confirmIndex] = true;
    activity.loop();
    input.pressEdgeByButton[confirmIndex] = false;
    gMillis = 1500;
    input.heldMs = 1500;
    input.heldMsByButton[confirmIndex] = 700;
    activity.loop();
    if (activity.zoom.mode == xtczoom::Mode::Zoom) return fail("Confirm did not exit zoom");
    gMillis = 1550;
    input.heldByButton[confirmIndex] = false;
    input.releaseEdgeByButton[confirmIndex] = true;
    activity.loop();
    input.releaseEdgeByButton[confirmIndex] = false;
    gMillis = 1600;
    activity.loop();
    gMillis = 1650;
    input.heldByButton[sideIndex] = false;
    input.releaseEdgeByButton[sideIndex] = true;
    input.heldMsByButton[sideIndex] = 1650;
    input.heldMs = 1650;
    activity.loop();
    if (activity.currentPage.load() != afterLong)
      return fail("a side release repeated its long action after zoom exit");
  }
  return 0;
}

int checkOverlappingExitGestures() {
  for (const auto first : {MappedInputManager::Button::Confirm, MappedInputManager::Button::Back}) {
    XtcReaderActivity activity;
    prepareZoomActivity(activity);
    activity.syncPageViewport(5, 528, 792, 1);
    auto& input = activity.mappedInput;
    const auto other = first == MappedInputManager::Button::Confirm
                           ? MappedInputManager::Button::Back : MappedInputManager::Button::Confirm;
    const auto firstIndex = static_cast<size_t>(first);
    const auto otherIndex = static_cast<size_t>(other);
    gMillis = 0;
    input.heldByButton[firstIndex] = true;
    input.pressEdgeByButton[firstIndex] = true;
    activity.loop();
    input.pressEdgeByButton[firstIndex] = false;
    gMillis = 500;
    input.heldMs = 500;
    input.heldMsByButton[firstIndex] = 500;
    input.heldByButton[otherIndex] = true;
    input.pressEdgeByButton[otherIndex] = true;
    activity.loop();
    input.pressEdgeByButton[otherIndex] = false;
    gMillis = 700;
    input.heldMs = 700;
    input.heldMsByButton[firstIndex] = 700;
    input.heldMsByButton[otherIndex] = 200;
    activity.loop();
    if (activity.zoom.mode == xtczoom::Mode::Zoom) return fail("the first long gesture did not exit zoom");
    gMillis = 740;
    input.heldMs = 740;
    activity.loop();
    gMillis = 750;
    input.heldByButton[otherIndex] = false;
    input.releaseEdgeByButton[otherIndex] = true;
    input.heldMsByButton[otherIndex] = 250;
    activity.loop();
    if (activity.zoom.mode == xtczoom::Mode::Zoom || activity.resultHandler || activity.goHomeCount != 0 ||
        activity.activityManager.fileBrowserCalls != 0) {
      return fail("an overlapping zoom-owned gesture escaped after the other key exited zoom");
    }
  }
  return 0;
}

int checkFrontLongOwnership() {
  XtcReaderActivity activity;
  activity.currentPage = 5;
  activity.zoom.mode = xtczoom::Mode::Zoom;
  activity.syncPageViewport(5, 528, 792, 1);
  // Pre-position at the bottom-left corner so the front-left pan has travel.
  xtczoom::pan(activity.zoom.viewport, xtczoom::PanDirection::Down);

  auto& input = activity.mappedInput;
  const auto leftIndex = static_cast<size_t>(MappedInputManager::Button::Left);
  input.heldButton = MappedInputManager::Button::Left;
  input.held = true;
  input.heldMs = ReaderUtils::SKIP_HOLD_MS;
  input.longFired[leftIndex] = false;

  if (activity.handleZoomInput()) {
    return fail("a held front button without a fresh edge was consumed");
  }
  if (input.longFired[leftIndex]) {
    return fail("zoom swallowed the front button's shared long-press ownership");
  }

  input.held = false;
  input.releaseButton = MappedInputManager::Button::Left;
  input.releaseEdge = true;
  input.heldMs = 50;
  const int64_t before = activity.zoom.viewport.offsetY;
  if (!activity.handleZoomInput()) {
    return fail("front pan release was not consumed while zoomed");
  }
  if (activity.zoom.viewport.offsetY == before) {
    return fail("front pan release did not move the viewport");
  }
  return 0;
}

int checkTouchBackGesture() {
  XtcReaderActivity activity;
  activity.currentPage = 5;
  activity.zoom.mode = xtczoom::Mode::Zoom;
  xtczoom::setPage(activity.zoom, 528, 792, 528, 792);
  const int64_t offsetBefore = activity.zoom.viewport.offsetX;

  activity.mappedInput.backGesture = true;
  bool ok = true;
  const bool consumed = activity.handleZoomInput();
  if (consumed || activity.zoom.viewport.offsetX != offsetBefore) {
    std::cerr << "FAIL: touch Back swipe was consumed as a physical zoom pan\n";
    ok = false;
  }

  ActivityManager manager;
  int homeCalls = 0;
  const ReaderUtils::BackNavCallback goHome{&homeCalls, [](void* ctx) { ++*static_cast<int*>(ctx); }};
  const bool handled = ReaderUtils::handleBackNavigation(activity.mappedInput, manager, "book", goHome);
  if (handled || manager.fileBrowserCalls != 0 || homeCalls != 0) {
    std::cerr << "FAIL: touch Back swipe unexpectedly ran reader Back navigation\n";
    ok = false;
  }

  return ok ? 0 : 1;
}

int checkEndReturnRecentersSamePage() {
  XtcReaderActivity activity;
  activity.currentPage = 9;
  activity.syncPageViewport(9, 528, 792, 1);
  activity.zoom.mode = xtczoom::Mode::Zoom;
  const int64_t topLeftX = activity.zoom.viewport.offsetX;

  if (!xtczoom::pan(activity.zoom.viewport, xtczoom::PanDirection::Right)) {
    return fail("test setup could not pan the viewport");
  }

  activity.currentPage = 10;
  activity.onReturnFromEndOfBook();
  activity.syncPageViewport(9, 528, 792, 1);

  if (activity.zoom.viewport.offsetX != topLeftX) {
    return fail("returning from the end screen to the same last page kept a stale offset");
  }
  return 0;
}

int checkMonoStatusBarEdgeReachable() {
  XtcReaderActivity activity;
  activity.currentPage = 9;

  bool ok = true;
  for (const uint8_t mode :
       {CrossPointSettings::XTC_STATUS_BAR_BOTTOM, CrossPointSettings::XTC_STATUS_BAR_TOP}) {
    SETTINGS.xtcStatusBarMode = mode;
    activity.viewportDirty.store(true);
    activity.syncPageViewport(9, 528, 792, 1);

    const int visibleTop = activity.zoom.viewport.originY;
    const int visibleBottom = visibleTop + static_cast<int>(activity.zoom.viewport.viewportHeight);

    int firstSourceRowScreenY = -1;
    for (int destY = 0; destY < static_cast<int>(activity.zoom.viewport.viewportHeight); ++destY) {
      uint16_t sourceX = 0;
      uint16_t sourceY = 0;
      if (xtczoom::mapPixel(activity.zoom.viewport, 264, destY, sourceX, sourceY) && sourceY == 0) {
        firstSourceRowScreenY = visibleTop + destY;
        break;
      }
    }

    const int64_t bottom =
        static_cast<int64_t>(activity.zoom.viewport.scaledHeight) - activity.zoom.viewport.viewportHeight;
    while (activity.zoom.viewport.offsetY < bottom) {
      if (!xtczoom::pan(activity.zoom.viewport, xtczoom::PanDirection::Down)) {
        SETTINGS.xtcStatusBarMode = CrossPointSettings::XTC_STATUS_BAR_HIDE;
        return fail("status-bar viewport could not reach the last source row");
      }
    }
    int lastSourceRowScreenY = -1;
    for (int destY = 0; destY < static_cast<int>(activity.zoom.viewport.viewportHeight); ++destY) {
      uint16_t sourceX = 0;
      uint16_t sourceY = 0;
      if (xtczoom::mapPixel(activity.zoom.viewport, 264, destY, sourceX, sourceY) && sourceY == 791) {
        lastSourceRowScreenY = visibleTop + destY;
      }
    }

    if (firstSourceRowScreenY < visibleTop || firstSourceRowScreenY >= visibleBottom ||
        lastSourceRowScreenY < visibleTop || lastSourceRowScreenY >= visibleBottom) {
      std::cerr << "FAIL: status bar mode " << static_cast<int>(mode)
                << " leaves an image edge outside the visible viewport\n";
      ok = false;
    }
  }
  SETTINGS.xtcStatusBarMode = CrossPointSettings::XTC_STATUS_BAR_HIDE;
  return ok ? 0 : 1;
}

int checkPageChangeLocks() {
  XtcReaderActivity activity;
  bool ok = true;

  {
    TrackedPage sharedPage;
    std::thread writer([&] {
      for (uint32_t page = 0; page < 10000; ++page) sharedPage.store(page);
    });
    std::thread reader([&] {
      for (int i = 0; i < 10000; ++i) (void)sharedPage.load();
    });
    writer.join();
    reader.join();
    if (sharedPage.load() != 9999) return fail("concurrent page observation lost the final value");
  }
  {
    HeldLock held;
    held.waitReady();
    TrackedPage::unlockedWrites = 0;
    activity.currentPage.store(5);
    const bool detected = TrackedPage::unlockedWrites.load() == 1;
    held.finish();
    if (!detected) {
      return fail("page ownership check accepted a write by a non-owner thread");
    }
  }

  activity.currentPage = 5;
  TrackedPage::unlockedWrites = 0;
  activity.pageTurn(true);
  if (TrackedPage::unlockedWrites != 0) {
    std::cerr << "FAIL: pageTurn mutates currentPage outside RenderLock\n";
    ok = false;
  }

  activity.currentPage = 5;
  TrackedPage::unlockedWrites = 0;
  activity.skipPages(10);
  if (TrackedPage::unlockedWrites != 0) {
    std::cerr << "FAIL: skipPages mutates currentPage outside RenderLock\n";
    ok = false;
  }

  activity.currentPage = 10;
  TrackedPage::unlockedWrites = 0;
  activity.onReturnFromEndOfBook();
  if (TrackedPage::unlockedWrites != 0) {
    std::cerr << "FAIL: onReturnFromEndOfBook mutates currentPage outside RenderLock\n";
    ok = false;
  }

  activity.currentPage = 5;
  activity.openChapterSelection();
  if (!activity.resultHandler) {
    std::cerr << "FAIL: chapter selection callback was not captured\n";
    return 1;
  }
  ActivityResult result;
  result.data = PageResult{7};
  TrackedPage::unlockedWrites = 0;
  activity.resultHandler(result);
  if (TrackedPage::unlockedWrites != 0) {
    std::cerr << "FAIL: chapter callback mutates currentPage outside RenderLock\n";
    ok = false;
  }

  return ok ? 0 : 1;
}

int checkLocalTurnWaits() {
  XtcReaderActivity activity;
  activity.xtc->pageCount = 20;
  activity.currentPage = 5;
  TrackedPage::unlockedWrites = 0;

  {
    HeldLock held;
    held.waitReady();
    std::atomic<bool> done{false};
    bool result = false;
    std::thread caller([&] {
      result = activity.pageTurn(true);
      done.store(true);
    });
    const bool returned = waitBriefly(done);
    const uint32_t pageWhileHeld = activity.currentPage.load();
    const bool wroteWhileHeld = TrackedPage::unlockedWrites != 0;
    held.finish();
    caller.join();

    if (returned) return fail("local pageTurn returned while the render lock was held");
    if (pageWhileHeld != 5) return fail("local pageTurn mutated currentPage while the render lock was held");
    if (wroteWhileHeld) return fail("local pageTurn wrote currentPage without RenderLock ownership");
    if (!result || activity.currentPage.load() != 6) {
      return fail("local pageTurn did not apply after waiting for the render lock");
    }
  }

  XtcReaderActivity skipping;
  skipping.xtc->pageCount = 20;
  skipping.currentPage = 5;
  TrackedPage::unlockedWrites = 0;
  {
    HeldLock held;
    held.waitReady();
    std::atomic<bool> done{false};
    bool result = false;
    std::thread caller([&] {
      result = skipping.skipPages(1);
      done.store(true);
    });
    const bool returned = waitBriefly(done);
    const uint32_t pageWhileHeld = skipping.currentPage.load();
    held.finish();
    caller.join();

    if (returned) return fail("local skipPages returned while the render lock was held");
    if (pageWhileHeld != 5) return fail("local skipPages mutated currentPage while the render lock was held");
    if (!result || skipping.currentPage.load() != 6) {
      return fail("local skipPages did not apply after waiting for the render lock");
    }
  }
  return 0;
}

int checkLocalZoomWaits() {
  XtcReaderActivity activity;
  activity.xtc->pageCount = 20;
  activity.currentPage = 5;
  activity.syncPageViewport(5, 528, 792, 1);

  auto& input = activity.mappedInput;
  primeLongZoomButton(activity, MappedInputManager::Button::Confirm);
  if (!activity.handleZoomInput() || activity.zoom.mode != xtczoom::Mode::Zoom) {
    return fail("could not enter zoom for the local zoom wait check");
  }

  const int64_t centeredY = activity.zoom.viewport.offsetY;
  {
    HeldLock held;
    held.waitReady();

    input.releaseButton = MappedInputManager::Button::Right;
    input.releaseEdge = true;
    input.heldMs = 50;

    std::atomic<bool> done{false};
    bool consumed = false;
    std::thread caller([&] {
      consumed = activity.handleZoomInput();
      done.store(true);
    });
    const bool returned = waitBriefly(done);
    const int64_t offsetWhileHeld = activity.zoom.viewport.offsetY;
    held.finish();
    caller.join();
    input.releaseEdge = false;

    if (returned) return fail("local zoom pan returned while the render lock was held");
    if (offsetWhileHeld != centeredY) {
      return fail("local zoom pan mutated the viewport while the render lock was held");
    }
    if (!consumed || activity.zoom.viewport.offsetY == centeredY) {
      return fail("local zoom pan did not apply after waiting for the render lock");
    }
  }

  // Entering zoom is also a local zoom mutation and must wait for the lock.
  XtcReaderActivity entering;
  entering.xtc->pageCount = 20;
  entering.currentPage = 5;
  entering.syncPageViewport(5, 528, 792, 1);
  primeLongZoomButton(entering, MappedInputManager::Button::Confirm);
  {
    HeldLock held;
    held.waitReady();
    std::atomic<bool> done{false};
    bool consumed = false;
    std::thread caller([&] {
      consumed = entering.handleZoomInput();
      done.store(true);
    });
    const bool returned = waitBriefly(done);
    const xtczoom::Mode modeWhileHeld = entering.zoom.mode;
    held.finish();
    caller.join();

    if (returned) return fail("local zoom entry returned while the render lock was held");
    if (modeWhileHeld != xtczoom::Mode::Normal)
      return fail("local zoom entry mutated zoom state while the render lock was held");
    if (!consumed || entering.zoom.mode != xtczoom::Mode::Zoom) {
      return fail("local zoom entry did not apply after waiting for the render lock");
    }
  }
  return 0;
}

std::promise<void>* remoteTryAttempt = nullptr;
void signalRemoteTryAttempt() {
  if (remoteTryAttempt) remoteTryAttempt->set_value();
}

int checkRemoteRefuses() {
  XtcReaderActivity remote;
  remote.xtc->pageCount = 20;
  remote.currentPage = 5;
  {
    HeldLock held;
    held.waitReady();
    std::promise<void> attemptPromise;
    auto attempt = attemptPromise.get_future();
    std::promise<bool> resultPromise;
    auto result = resultPromise.get_future();
    remoteTryAttempt = &attemptPromise;
    RenderLock::beforeTry = signalRemoteTryAttempt;
    std::thread caller([&] {
      resultPromise.set_value(remote.remotePageTurn(true, false));
    });
    const bool observed = attempt.wait_for(std::chrono::seconds(2)) == std::future_status::ready;
    const bool returned = result.wait_for(std::chrono::seconds(2)) == std::future_status::ready;
    const uint32_t pageWhileHeld = remote.currentPage.load();
    held.finish();
    caller.join();
    RenderLock::beforeTry = nullptr;
    remoteTryAttempt = nullptr;

    if (!observed) return fail("remotePageTurn did not attempt the render lock");
    if (!returned) return fail("remotePageTurn blocked on the render lock");
    if (result.get() || pageWhileHeld != 5) {
      return fail("remotePageTurn mutated currentPage while the render lock was held");
    }
  }
  if (!remote.remotePageTurn(true, false) || remote.currentPage.load() != 6) {
    return fail("remote page turn did not apply once the render lock was available");
  }

  {
    HeldLock held;
    held.waitReady();
    std::promise<void> attemptPromise;
    auto attempt = attemptPromise.get_future();
    std::promise<bool> resultPromise;
    auto result = resultPromise.get_future();
    remoteTryAttempt = &attemptPromise;
    RenderLock::beforeTry = signalRemoteTryAttempt;
    std::thread caller([&] {
      resultPromise.set_value(remote.remotePageTurn(true, true));
    });
    const bool observed = attempt.wait_for(std::chrono::seconds(2)) == std::future_status::ready;
    const bool returned = result.wait_for(std::chrono::seconds(2)) == std::future_status::ready;
    const uint32_t pageWhileHeld = remote.currentPage.load();
    held.finish();
    caller.join();
    RenderLock::beforeTry = nullptr;
    remoteTryAttempt = nullptr;

    if (!observed) return fail("remote chapter skip did not attempt the render lock");
    if (!returned) return fail("remote chapter skip blocked on the render lock");
    if (result.get() || pageWhileHeld != 6) {
      return fail("remote chapter skip mutated currentPage while the render lock was held");
    }
  }
  if (!remote.remotePageTurn(true, true) || remote.currentPage.load() != 7) {
    return fail("remote chapter skip did not apply once the render lock was available");
  }
  return 0;
}

int checkTurnThenPanBeforeRender() {
  const struct {
    uint16_t oldWidth;
    uint16_t oldHeight;
    uint16_t newWidth;
    uint16_t newHeight;
    const char* name;
  } cases[] = {
      {528, 792, 528, 792, "same size"},
      {400, 600, 300, 500, "mixed size"},
  };

  for (const auto& testCase : cases) {
    XtcReaderActivity activity;
    activity.xtc->pageCount = 20;
    activity.xtc->pageWidth = testCase.newWidth;
    activity.xtc->pageHeight = testCase.newHeight;
    activity.currentPage = 5;
    activity.syncPageViewport(5, testCase.oldWidth, testCase.oldHeight, 1);

    auto& input = activity.mappedInput;
    primeLongZoomButton(activity, MappedInputManager::Button::Confirm);
    if (!activity.handleZoomInput() || activity.zoom.mode != xtczoom::Mode::Zoom) {
      std::cerr << "FAIL: " << testCase.name << " could not enter zoom\n";
      return 1;
    }

    if (!activity.pageTurn(true) || activity.currentPage.load() != 6) {
      std::cerr << "FAIL: " << testCase.name << " page turn did not apply\n";
      return 1;
    }

    // Pan immediately, before the render task has synced page 6's geometry.
    input.releaseButton = MappedInputManager::Button::Right;
    input.releaseEdge = true;
    input.heldMs = 50;
    if (!activity.handleZoomInput()) {
      std::cerr << "FAIL: " << testCase.name << " pan before render was not consumed\n";
      return 1;
    }
    input.releaseEdge = false;

    xtczoom::Viewport expected =
        xtczoom::topLeft(testCase.newWidth, testCase.newHeight, 528, 792);
    if (!xtczoom::pan(expected, xtczoom::PanDirection::Down)) {
      std::cerr << "FAIL: " << testCase.name << " expected pan did not move\n";
      return 1;
    }

    // The pan must have been accepted only after the new page's validated
    // geometry was established, never against the previous page's dimensions.
    if (activity.zoom.viewport.imageWidth != testCase.newWidth ||
        activity.zoom.viewport.imageHeight != testCase.newHeight ||
        activity.zoom.viewport.offsetX != expected.offsetX ||
        activity.zoom.viewport.offsetY != expected.offsetY) {
      std::cerr << "FAIL: " << testCase.name
                << " pan before the new page render used stale geometry or was dropped\n";
      return 1;
    }

    // The render that follows must consume the same consistent state rather
    // than re-centre it and erase the pan.
    activity.syncPageViewport(6, testCase.newWidth, testCase.newHeight, 1);
    if (activity.zoom.viewport.imageWidth != testCase.newWidth ||
        activity.zoom.viewport.imageHeight != testCase.newHeight ||
        activity.zoom.viewport.offsetX != expected.offsetX ||
        activity.zoom.viewport.offsetY != expected.offsetY) {
      std::cerr << "FAIL: " << testCase.name << " render erased the accepted pan\n";
      return 1;
    }
  }
  return 0;
}

int checkTopBarPanPreserved() {
  XtcReaderActivity activity;
  activity.currentPage = 9;
  SETTINGS.xtcStatusBarMode = CrossPointSettings::XTC_STATUS_BAR_TOP;
  activity.syncPageViewport(9, 528, 792, 1);
  const int64_t centeredY = activity.zoom.viewport.offsetY;

  auto& input = activity.mappedInput;
  primeLongZoomButton(activity, MappedInputManager::Button::Confirm);
  if (!activity.handleZoomInput() || activity.zoom.mode != xtczoom::Mode::Zoom) {
    SETTINGS.xtcStatusBarMode = CrossPointSettings::XTC_STATUS_BAR_HIDE;
    return fail("long Confirm did not enter zoom");
  }

  input.releaseButton = MappedInputManager::Button::Right;
  input.releaseEdge = true;
  input.heldMs = 50;
  if (!activity.handleZoomInput()) {
    SETTINGS.xtcStatusBarMode = CrossPointSettings::XTC_STATUS_BAR_HIDE;
    return fail("front pan was not consumed while zoomed");
  }
  input.releaseEdge = false;

  const int64_t pannedY = activity.zoom.viewport.offsetY;
  if (pannedY == centeredY) {
    SETTINGS.xtcStatusBarMode = CrossPointSettings::XTC_STATUS_BAR_HIDE;
    return fail("test setup did not pan the zoomed viewport");
  }

  activity.syncPageViewport(9, 528, 792, 1);

  const bool ok = activity.zoom.viewport.offsetY == pannedY && activity.zoom.viewport.originY == 36;
  SETTINGS.xtcStatusBarMode = CrossPointSettings::XTC_STATUS_BAR_HIDE;
  if (!ok) {
    return fail("top status-bar zoom entry lost the pan before the next render");
  }
  return 0;
}

int checkNormalModePageTurnSkipsGeometryRead() {
  XtcReaderActivity activity;
  activity.xtc->pageCount = 20;
  activity.currentPage = 5;
  activity.syncPageViewport(5, 528, 792, 1);
  activity.xtc->pageInfoCalls = 0;

  if (!activity.pageTurn(true)) {
    return fail("normal page turn did not apply");
  }

  if (activity.xtc->pageInfoCalls != 0) {
    return fail("synchronized normal-mode page turn read page geometry in the input path");
  }
  return 0;
}

int checkNoRecursiveLock() {
  RenderLock::recursiveAttempts = 0;

  XtcReaderActivity activity;
  activity.xtc->pageCount = 20;
  activity.currentPage = 5;
  activity.syncPageViewport(5, 528, 792, 1);

  if (!activity.pageTurn(true) || activity.currentPage.load() != 6) {
    return fail("test setup: pageTurn failed");
  }
  if (!activity.skipPages(1) || activity.currentPage.load() != 7) {
    return fail("test setup: skipPages failed");
  }

  auto& input = activity.mappedInput;
  primeLongZoomButton(activity, MappedInputManager::Button::Confirm);
  if (!activity.handleZoomInput() || activity.zoom.mode != xtczoom::Mode::Zoom) {
    return fail("test setup: could not enter zoom");
  }
  input.releaseButton = MappedInputManager::Button::Right;
  input.releaseEdge = true;
  input.heldMs = 50;
  if (!activity.handleZoomInput()) {
    return fail("test setup: zoom pan failed");
  }
  input.releaseEdge = false;

  activity.currentPage = 20;
  activity.onReturnFromEndOfBook();
  if (activity.currentPage.load() != 19) {
    return fail("test setup: end-of-book return failed");
  }

  activity.currentPage = 5;
  activity.openChapterSelection();
  if (!activity.resultHandler) {
    return fail("test setup: chapter callback was not captured");
  }
  ActivityResult result;
  result.data = PageResult{7};
  activity.resultHandler(result);

  activity.prepareForSleep();
  activity.onExit();

  if (RenderLock::recursiveAttempts != 0) {
    return fail("reader path acquired RenderLock recursively");
  }
  return 0;
}

int checkSleepExitNoLockRecursion() {
  // ActivityManager::prepareForSleep already holds RenderLock when it calls
  // the reader. The reader must persist its pending page without acquiring the
  // same lock again, or the main loop deadlocks.
  {
    ProgressFile::reset();
    XtcReaderActivity sleeping;
    sleeping.xtc->pageCount = 10;
    sleeping.currentPage = 5;
    if (!sleeping.pageTurn(true) || sleeping.currentPage.load() != 6) {
      return fail("test setup: sleep page turn did not reach page 6");
    }

    HeldLock held;
    held.waitReady();
    std::atomic<bool> done{false};
    std::thread caller([&] {
      sleeping.prepareForSleep();
      done.store(true);
    });
    const bool returned = waitBriefly(done);
    held.finish();
    caller.join();

    if (!returned) return fail("prepareForSleep acquired RenderLock recursively");
    if (ProgressFile::writeCount() < 1 || ProgressFile::lastWrittenPage() != 6) {
      return fail("prepareForSleep did not persist the page under the held lock");
    }
  }

  {
    ProgressFile::reset();
    XtcReaderActivity exiting;
    exiting.xtc->pageCount = 10;
    exiting.currentPage = 5;
    if (!exiting.pageTurn(true) || exiting.currentPage.load() != 6) {
      return fail("test setup: exit page turn did not reach page 6");
    }

    HeldLock held;
    held.waitReady();
    std::atomic<bool> done{false};
    std::thread caller([&] {
      exiting.onExit();
      done.store(true);
    });
    const bool returned = waitBriefly(done);
    held.finish();
    caller.join();

    if (!returned) return fail("onExit acquired RenderLock recursively");
    if (ProgressFile::writeCount() < 1 || ProgressFile::lastWrittenPage() != 6) {
      return fail("onExit did not persist the page under the held lock");
    }
  }
  return 0;
}

int checkProgressPersistence() {
  // A skip to the end must not replace a queued readable page.
  {
    ProgressFile::reset();
    XtcReaderActivity activity;
    activity.xtc->pageCount = 50;
    activity.currentPage = 39;
    if (!activity.pageTurn(true) || !activity.skipPages(10) || activity.currentPage.load() != 50) {
      return fail("test setup: skip did not reach the end screen");
    }
    activity.prepareForSleep();
    if (ProgressFile::writeCount() != 1 || ProgressFile::lastWrittenPage() != 40) {
      return fail("sleep after end-screen skip did not save the last queued readable page");
    }
  }
  {
    ProgressFile::reset();
    XtcReaderActivity activity;
    activity.xtc->pageCount = 50;
    activity.currentPage = 39;
    if (!activity.pageTurn(true)) {
      return fail("test setup: saved page turn did not reach page 40");
    }
    activity.renderBook();
    if (!activity.skipPages(10) || activity.currentPage.load() != 50) {
      return fail("test setup: saved page skip did not reach the end screen");
    }
    activity.onExit();
    if (ProgressFile::writeCount() != 1 || ProgressFile::lastWrittenPage() != 40) {
      return fail("exit after end-screen skip changed the saved readable page");
    }
  }

  // A real page turn is persisted when leaving before the next render.
  {
    ProgressFile::reset();
    XtcReaderActivity activity;
    activity.xtc->pageCount = 10;
    activity.currentPage = 5;
    if (!activity.pageTurn(true) || activity.currentPage.load() != 6) {
      return fail("test setup: page turn did not reach page 6");
    }
    if (activity.pendingProgressPage.load() != 6) {
      return fail("a real page turn did not mark the new page pending");
    }
    activity.onExit();
    if (ProgressFile::writeCount() < 1 || ProgressFile::lastWrittenPage() != 6) {
      return fail("exit lost the pending page turn");
    }
  }

  // The same pending turn is persisted before sleep.
  {
    ProgressFile::reset();
    XtcReaderActivity activity;
    activity.xtc->pageCount = 10;
    activity.currentPage = 5;
    if (!activity.pageTurn(true) || activity.currentPage.load() != 6) {
      return fail("test setup: sleep page turn did not reach page 6");
    }
    activity.prepareForSleep();
    if (ProgressFile::writeCount() < 1 || ProgressFile::lastWrittenPage() != 6) {
      return fail("sleep lost the pending page turn");
    }
  }

  // Reaching the end screen and leaving must still persist the last real page.
  {
    ProgressFile::reset();
    XtcReaderActivity activity;
    activity.xtc->pageCount = 10;
    activity.currentPage = 8;
    if (!activity.pageTurn(true)) {
      return fail("test setup: could not queue the last readable page");
    }
    if (!activity.pageTurn(true) || activity.currentPage.load() != 10) {
      return fail("test setup: forward turn did not reach the end screen");
    }
    activity.onExit();
    if (ProgressFile::writeCount() == 0) {
      return fail("leaving from the end screen lost the last page");
    }
    if (ProgressFile::lastWrittenPage() != 9) {
      return fail("end-screen exit persisted a page outside the book");
    }
  }

  // Returning from the end screen persists the restored last page.
  {
    ProgressFile::reset();
    XtcReaderActivity activity;
    activity.xtc->pageCount = 10;
    activity.currentPage = 10;
    activity.onReturnFromEndOfBook();
    if (activity.currentPage.load() != 9) {
      return fail("end-of-book return did not restore the last page");
    }
    activity.onExit();
    if (ProgressFile::writeCount() < 1 || ProgressFile::lastWrittenPage() != 9) {
      return fail("end-of-book return did not persist the restored page");
    }
  }

  // Zoom and pan are transient: they never write progress.
  {
    ProgressFile::reset();
    XtcReaderActivity activity;
    activity.xtc->pageCount = 10;
    activity.currentPage = 5;
    activity.syncPageViewport(5, 528, 792, 1);

    auto& input = activity.mappedInput;
    primeLongZoomButton(activity, MappedInputManager::Button::Confirm);
    if (!activity.handleZoomInput() || activity.zoom.mode != xtczoom::Mode::Zoom) {
      return fail("test setup: could not enter zoom for the progress check");
    }

    input.releaseButton = MappedInputManager::Button::Right;
    input.releaseEdge = true;
    input.heldMs = 50;
    if (!activity.handleZoomInput()) {
      return fail("test setup: zoom pan was not consumed");
    }
    input.releaseEdge = false;

    if (activity.pendingProgressPage.load() != UINT32_MAX || ProgressFile::writeCount() != 0) {
      return fail("zoom or pan wrote reading progress");
    }
    activity.onExit();
    if (ProgressFile::writeCount() != 0) {
      return fail("leaving while zoomed wrote progress without a page change");
    }
  }
  return 0;
}

int checkProgressWriteRetryOnRedraw() {
  ProgressFile::reset();
  XtcReaderActivity activity;
  activity.xtc->pageCount = 10;
  activity.currentPage = 5;
  if (!activity.pageTurn(true) || activity.currentPage.load() != 6) {
    return fail("test setup: page turn did not reach page 6");
  }
  if (activity.pendingProgressPage.load() != 6) {
    return fail("test setup: page turn did not mark page 6 pending");
  }

  // First render: the write fails. The pending marker must survive so a later
  // redraw retries the same page instead of dropping it.
  ProgressFile::results = {false};
  activity.renderBook();
  if (activity.pendingProgressPage.load() != 6) {
    return fail("a failed progress write cleared the pending marker before a redraw could retry");
  }
  if (ProgressFile::writeCount() != 1 || ProgressFile::lastWrittenPage() != 6) {
    return fail("the failed write was not attempted exactly once for page 6");
  }

  // Redraw: the write succeeds and only then clears the marker.
  ProgressFile::results = {true};
  activity.renderBook();
  if (activity.pendingProgressPage.load() != UINT32_MAX) {
    return fail("a successful redraw write did not clear the pending marker");
  }
  if (ProgressFile::writeCount() != 2 || ProgressFile::lastWrittenPage() != 6) {
    return fail("the redraw did not retry the same page after the failed write");
  }
  return 0;
}

int checkProgressWriteRetryOnSleep() {
  ProgressFile::reset();
  XtcReaderActivity activity;
  activity.xtc->pageCount = 10;
  activity.currentPage = 5;
  if (!activity.pageTurn(true) || activity.currentPage.load() != 6) {
    return fail("test setup: page turn did not reach page 6");
  }

  ProgressFile::results = {false};
  activity.prepareForSleep();
  if (activity.pendingProgressPage.load() != 6) {
    return fail("a failed sleep write cleared the pending marker before a later sleep could retry");
  }
  if (ProgressFile::writeCount() != 1 || ProgressFile::lastWrittenPage() != 6) {
    return fail("the failed sleep write was not attempted exactly once for page 6");
  }

  ProgressFile::results = {true};
  activity.prepareForSleep();
  if (activity.pendingProgressPage.load() != UINT32_MAX) {
    return fail("a successful sleep write did not clear the pending marker");
  }
  if (ProgressFile::writeCount() != 2 || ProgressFile::lastWrittenPage() != 6) {
    return fail("the second sleep did not retry the same page after the failed write");
  }
  return 0;
}

int checkProgressWritePageChange() {
  ProgressFile::reset();
  XtcReaderActivity activity;
  activity.xtc->pageCount = 10;
  activity.currentPage = 5;
  if (!activity.pageTurn(true) || activity.currentPage.load() != 6) {
    return fail("test setup: first page turn did not reach page 6");
  }

  ProgressFile::results = {false};
  activity.renderBook();
  if (activity.pendingProgressPage.load() != 6) {
    return fail("a failed write cleared the pending marker before the page change");
  }

  // The reader moves on before the retry; the marker follows the new page.
  if (!activity.pageTurn(true) || activity.currentPage.load() != 7) {
    return fail("test setup: second page turn did not reach page 7");
  }
  if (activity.pendingProgressPage.load() != 7) {
    return fail("a page change after a failed write did not mark the new page pending");
  }

  // The next render persists the new page, never the stale failed one.
  ProgressFile::results = {true};
  activity.renderBook();
  if (activity.pendingProgressPage.load() != UINT32_MAX) {
    return fail("a successful write after a page change did not clear the marker");
  }
  if (ProgressFile::writeCount() != 2) {
    return fail("unexpected number of writes after a page change");
  }
  if (ProgressFile::calls[0].page != 6 || ProgressFile::calls[1].page != 7) {
    return fail("a page change persisted the stale failed page instead of the new page");
  }
  return 0;
}

int checkProgressWriteRetryOnExit() {
  ProgressFile::reset();
  XtcReaderActivity activity;
  activity.xtc->pageCount = 10;
  activity.currentPage = 5;
  if (!activity.pageTurn(true) || activity.currentPage.load() != 6) {
    return fail("test setup: page turn did not reach page 6");
  }

  ProgressFile::results = {false};
  activity.renderBook();
  if (activity.pendingProgressPage.load() != 6) {
    return fail("a failed render write cleared the pending marker before exit could retry");
  }

  ProgressFile::results = {true};
  activity.onExit();
  if (ProgressFile::writeCount() != 2 || ProgressFile::lastWrittenPage() != 6) {
    return fail("exit did not retry the failed pending page write");
  }
  return 0;
}

int checkRotationProgressRetriesOnSleepAndExit() {
  for (const bool exit : {false, true}) {
    ProgressFile::reset();
    XtcReaderActivity activity;
    activity.xtc->pageCount = 10;
    activity.currentPage = 5;
    {
      RenderLock lock(activity);
      activity.setViewModeLocked(xtczoom::Mode::Rotation);
    }
    if (!activity.pageTurn(true) || activity.currentPage.load() != 6 ||
        activity.pendingProgressPage.load() != 6) {
      return fail("Rotation setup did not mark the page turn pending");
    }

    ProgressFile::results = {false};
    activity.renderBook();
    if (activity.pendingProgressPage.load() != 6 || ProgressFile::writeCount() != 1) {
      return fail("failed Rotation render write did not retain pending progress");
    }

    ProgressFile::results = {true};
    if (exit) {
      activity.onExit();
    } else {
      activity.prepareForSleep();
    }
    if (activity.pendingProgressPage.load() != UINT32_MAX || ProgressFile::writeCount() != 2 ||
        ProgressFile::lastWrittenPage() != 6) {
      return fail("Rotation sleep/exit did not retry and clear the pending page");
    }
  }
  return 0;
}

int checkEndOfBookMenuFrontOwnership() {
  const MappedInputManager::Button fronts[] = {MappedInputManager::Button::Left,
                                               MappedInputManager::Button::Right};
  for (const MappedInputManager::Button front : fronts) {
    XtcReaderActivity activity;
    prepareZoomActivity(activity);
    activity.xtc->pageCount = 7;
    activity.currentPage = 5;
    ownFrontPress(activity, front);

    auto& input = activity.mappedInput;
    input.releaseButton = MappedInputManager::Button::PageForward;
    input.heldMs = 0;
    input.releaseEdge = true;
    activity.loop();  // page 6
    input.releaseEdge = true;
    activity.loop();  // page 7: end of book
    input.releaseEdge = false;
    if (activity.currentPage.load() != 7) {
      return fail("test setup: side forward did not reach end of book");
    }

    // The real end-of-book menu is on screen and owns the reader input.
    activity.endOfBookOptions = std::make_unique<EndOfBookOptions>();
    activity.endOfBookOptionsReady.store(true, std::memory_order_release);

    const int selectorBefore = activity.endOfBookOptions->selector;
    const int redrawBefore = activity.endOfBookOptions->redrawCount;
    const int goHomeBefore = activity.goHomeCount;
    const int goToReaderBefore = activity.activityManager.goToReaderCalls;
    const int lastPageBefore = activity.endOfBookOptions->lastPageCount;

    const auto frontIndex = static_cast<size_t>(front);
    input.releaseEdgeByButton[frontIndex] = true;
    input.heldByButton[frontIndex] = false;
    input.heldMs = 50;
    activity.loop();
    input.releaseEdgeByButton[frontIndex] = false;

    if (activity.endOfBookOptions->selector != selectorBefore ||
        activity.endOfBookOptions->redrawCount != redrawBefore ||
        activity.goHomeCount != goHomeBefore || activity.activityManager.goToReaderCalls != goToReaderBefore ||
        activity.endOfBookOptions->lastPageCount != lastPageBefore) {
      std::cerr << "FAIL: owned front " << static_cast<int>(front)
                << " release reached the end-of-book menu before the ownership filter (selector="
                << activity.endOfBookOptions->selector << ")\n";
      return 1;
    }
  }
  return 0;
}

int checkFrontStaleOwnershipBlocksOtherFront() {
  const MappedInputManager::Button fronts[] = {MappedInputManager::Button::Left,
                                               MappedInputManager::Button::Right};
  const MappedInputManager::Button others[] = {MappedInputManager::Button::Right,
                                               MappedInputManager::Button::Left};
  const uint32_t expectedPages[] = {6, 4};

  for (size_t i = 0; i < 2; ++i) {
    XtcReaderActivity activity;
    prepareZoomActivity(activity);
    ownFrontPress(activity, fronts[i]);
    longBackExit(activity);
    if (activity.zoom.mode == xtczoom::Mode::Zoom) return fail("test setup: long Back did not exit zoom");

    auto& input = activity.mappedInput;
    const auto frontIndex = static_cast<size_t>(fronts[i]);
    // The release frame is consumed off-screen (sleep or a child activity);
    // the reader never samples it, so the ownership bit stays set while the
    // physical button is no longer held.
    input.releaseEdgeByButton[frontIndex] = true;
    input.heldByButton[frontIndex] = false;
    input.releaseEdgeByButton[frontIndex] = false;

    // The stale bit for fronts[i] must not suppress the *other* front button.
    normalFrontClick(activity, others[i]);
    if (activity.currentPage.load() != expectedPages[i]) {
      std::cerr << "FAIL: stale ownership of front " << static_cast<int>(fronts[i])
                << " suppressed front " << static_cast<int>(others[i])
                << " (page=" << activity.currentPage.load() << ")\n";
      return 1;
    }
  }
  return 0;
}

int checkFrontPressDuringExitFrame() {
  const MappedInputManager::Button exits[] = {MappedInputManager::Button::Back,
                                              MappedInputManager::Button::Confirm};
  const MappedInputManager::Button fronts[] = {MappedInputManager::Button::Left,
                                               MappedInputManager::Button::Right};

  for (const MappedInputManager::Button exit : exits) {
    for (const MappedInputManager::Button front : fronts) {
      XtcReaderActivity activity;
      prepareZoomActivity(activity);
      auto& input = activity.mappedInput;
      const auto frontIndex = static_cast<size_t>(front);
      const auto exitIndex = static_cast<size_t>(exit);

      // Prime the exit button as a local press, then advance the clock so the
      // next frame is a long threshold and a fresh front press together.
      input.heldByButton[exitIndex] = true;
      input.heldMsByButton[exitIndex] = 0;
      input.heldMs = 0;
      input.pressEdgeByButton[exitIndex] = true;
      activity.loop();
      input.pressEdgeByButton[exitIndex] = false;

      gMillis += ReaderUtils::SKIP_HOLD_MS;
      input.heldMsByButton[exitIndex] = ReaderUtils::SKIP_HOLD_MS;
      input.heldMs = ReaderUtils::SKIP_HOLD_MS;
      input.pressEdgeByButton[frontIndex] = true;
      input.heldByButton[frontIndex] = true;
      input.heldMsByButton[frontIndex] = 0;
      activity.loop();
      input.pressEdgeByButton[frontIndex] = false;
      input.heldByButton[exitIndex] = false;

      if (activity.zoom.mode == xtczoom::Mode::Zoom) {
        std::cerr << "FAIL: exit=" << static_cast<int>(exit) << " front=" << static_cast<int>(front)
                  << " did not exit zoom\n";
        return 1;
      }

      // The front press during the exit frame must be owned, so its later
      // release cannot leak into page navigation.
      input.releaseEdgeByButton[frontIndex] = true;
      input.heldByButton[frontIndex] = false;
      input.heldMs = 50;
      activity.loop();
      input.releaseEdgeByButton[frontIndex] = false;

      if (activity.currentPage.load() != 5) {
        std::cerr << "FAIL: exit=" << static_cast<int>(exit) << " front=" << static_cast<int>(front)
                  << " front release after the exit frame became a page turn (page="
                  << activity.currentPage.load() << ")\n";
        return 1;
      }
    }
  }
  return 0;
}

// --- Fresh (never-owned) front press/release at the end screen. ---
//
// The reviewer found that with zoom still active at the end screen,
// processFrontEdgesLocked treats a *fresh* front release as a zoom pan: it
// checks the Zoom mode, which stays set after the last page turn, and pans the
// hidden page image. That consumes the release before the end-suggestion menu
// or the plain end navigation can see it. The existing
// checkEndOfBookMenuFrontOwnership only covers an already-owned release; these
// checks cover a fresh press/release for both front buttons under both page
// trigger settings. The harness models EndOfBookOptions' input contract with a
// mock (compiling the real class would pull in the SDK row routing), so these
// assert the dispatch the real menu performs, not the widget's rendering.

void prepareZoomEndOfBook(XtcReaderActivity& activity) {
  prepareZoomActivity(activity);  // zoom active at page 5, pageCount 20
  activity.xtc->pageCount = 7;
  activity.currentPage = 7;  // page index equals the page count: end of book
  activity.syncPageViewport(7, 528, 792, 1);
}

// One fresh (never-owned) button click: a press frame then a short release
// frame, each driving the full reader loop.
void freshClick(XtcReaderActivity& activity, MappedInputManager::Button button) {
  auto& input = activity.mappedInput;
  const auto index = static_cast<size_t>(button);

  input.pressButton = button;
  input.pressEdge = true;
  input.heldByButton[index] = true;
  input.heldMsByButton[index] = 0;
  input.heldMs = 0;
  activity.loop();
  input.pressEdge = false;

  input.releaseButton = button;
  input.releaseEdge = true;
  input.heldByButton[index] = false;
  input.heldMsByButton[index] = 50;
  input.heldMs = 50;
  activity.loop();
  input.releaseEdge = false;
  input.heldMs = 0;
}

int checkFreshFrontEndScreenMenu() {
  const MappedInputManager::Button fronts[] = {MappedInputManager::Button::Left,
                                               MappedInputManager::Button::Right};
  const uint8_t settings[] = {CrossPointSettings::OFF, CrossPointSettings::CHAPTER_SKIP};

  for (const uint8_t setting : settings) {
    for (const MappedInputManager::Button front : fronts) {
      XtcReaderActivity activity;
      prepareZoomEndOfBook(activity);
      SETTINGS.longPressButtonBehavior = setting;
      activity.endOfBookOptions = std::make_unique<EndOfBookOptions>();
      activity.endOfBookOptionsReady.store(true, std::memory_order_release);

      const int64_t offsetX = activity.zoom.viewport.offsetX;
      const int64_t offsetY = activity.zoom.viewport.offsetY;
      const int redrawBefore = activity.endOfBookOptions->redrawCount;
      const int goHomeBefore = activity.goHomeCount;
      const int goToReaderBefore = activity.activityManager.goToReaderCalls;
      const int lastPageBefore = activity.endOfBookOptions->lastPageCount;

      freshClick(activity, front);

      if (activity.zoom.viewport.offsetX != offsetX || activity.zoom.viewport.offsetY != offsetY) {
        std::cerr << "FAIL: fresh front " << static_cast<int>(front) << " setting=" << static_cast<int>(setting)
                  << " panned the hidden image at the end-suggestion menu\n";
        return 1;
      }
      // Front Left/Right reach the menu as NavPrevious/NavNext; itemCount is
      // nameCount+1 = 2, so either direction moves selector 0 -> 1.
      if (activity.endOfBookOptions->selector != 1 ||
          activity.endOfBookOptions->redrawCount != redrawBefore + 1) {
        std::cerr << "FAIL: fresh front " << static_cast<int>(front) << " setting=" << static_cast<int>(setting)
                  << " did not move the end-suggestion menu selector (selector="
                  << activity.endOfBookOptions->selector
                  << ", redraw=" << activity.endOfBookOptions->redrawCount << ")\n";
        return 1;
      }
      if (activity.goHomeCount != goHomeBefore || activity.activityManager.goToReaderCalls != goToReaderBefore ||
          activity.endOfBookOptions->lastPageCount != lastPageBefore) {
        std::cerr << "FAIL: fresh front " << static_cast<int>(front) << " setting=" << static_cast<int>(setting)
                  << " triggered a non-selector end-menu action\n";
        return 1;
      }
    }
  }
  SETTINGS.longPressButtonBehavior = CrossPointSettings::CHAPTER_SKIP;
  return 0;
}

int checkFreshFrontEndScreenPlain() {
  const MappedInputManager::Button fronts[] = {MappedInputManager::Button::Left,
                                               MappedInputManager::Button::Right};
  const uint8_t settings[] = {CrossPointSettings::OFF, CrossPointSettings::CHAPTER_SKIP};

  for (const uint8_t setting : settings) {
    for (const MappedInputManager::Button front : fronts) {
      XtcReaderActivity activity;
      prepareZoomEndOfBook(activity);  // no endOfBookOptions: plain end screen
      SETTINGS.longPressButtonBehavior = setting;

      const int64_t offsetX = activity.zoom.viewport.offsetX;
      const int64_t offsetY = activity.zoom.viewport.offsetY;
      const int goHomeBefore = activity.goHomeCount;

      freshClick(activity, front);

      // Front Left is "previous" (return to the last page); front Right is
      // "next" (with no menu, go home).
      if (front == MappedInputManager::Button::Left) {
        if (activity.currentPage.load() != 6) {
          std::cerr << "FAIL: fresh front Left setting=" << static_cast<int>(setting)
                    << " did not return to the last page (page=" << activity.currentPage.load() << ")\n";
          return 1;
        }
      } else if (activity.goHomeCount != goHomeBefore + 1) {
        std::cerr << "FAIL: fresh front Right setting=" << static_cast<int>(setting)
                  << " did not go home at the plain end screen\n";
        return 1;
      }

      // A release that stays on the end screen must not pan the hidden page. In
      // OFF (press-trigger) mode the press already navigated away, so its
      // release is the release of a navigation press and pans off the end
      // screen; only the release-trigger mode pins the end-screen release here.
      if (setting == CrossPointSettings::CHAPTER_SKIP &&
          (activity.zoom.viewport.offsetX != offsetX || activity.zoom.viewport.offsetY != offsetY)) {
        std::cerr << "FAIL: fresh front " << static_cast<int>(front)
                  << " panned the hidden image at the plain end screen\n";
        return 1;
      }
    }
  }
  SETTINGS.longPressButtonBehavior = CrossPointSettings::CHAPTER_SKIP;
  return 0;
}

int checkSideButtonsAtEndScreen() {
  const uint8_t settings[] = {CrossPointSettings::OFF, CrossPointSettings::CHAPTER_SKIP};
  for (const uint8_t setting : settings) {
    {
      XtcReaderActivity activity;
      prepareZoomEndOfBook(activity);  // plain end screen, zoom still active
      SETTINGS.longPressButtonBehavior = setting;
      freshClick(activity, MappedInputManager::Button::PageBack);
      if (activity.currentPage.load() != 6) {
        std::cerr << "FAIL: side PageBack setting=" << static_cast<int>(setting)
                  << " did not return from the end screen (page=" << activity.currentPage.load() << ")\n";
        return 1;
      }
    }
    {
      XtcReaderActivity activity;
      prepareZoomEndOfBook(activity);
      SETTINGS.longPressButtonBehavior = setting;
      freshClick(activity, MappedInputManager::Button::PageForward);
      if (activity.goHomeCount != 1) {
        std::cerr << "FAIL: side PageForward setting=" << static_cast<int>(setting)
                  << " did not go home from the end screen\n";
        return 1;
      }
    }
  }
  SETTINGS.longPressButtonBehavior = CrossPointSettings::CHAPTER_SKIP;
  return 0;
}

int checkRotationFinalDownReleaseKeepsEndOwnership() {
  {
    XtcReaderActivity held;
    held.xtc->pageCount = 1;
    held.currentPage = 0;
    held.setViewModeLocked(xtczoom::Mode::Rotation);
    held.currentPage = 1;
    auto& input = held.mappedInput;
    const auto confirm = static_cast<size_t>(MappedInputManager::Button::Confirm);
    gMillis = 0;
    input.heldByButton[confirm] = true;
    input.pressEdgeByButton[confirm] = true;
    held.loop();
    input.pressEdgeByButton[confirm] = false;
    held.onReturnFromEndOfBook();
    gMillis = ReaderUtils::SKIP_HOLD_MS + 1;
    input.heldMs = ReaderUtils::SKIP_HOLD_MS + 1;
    held.loop();
    if (held.zoom.mode != xtczoom::Mode::Rotation) {
      return fail("Confirm held from the end screen exited Rotation after returning");
    }
    input.heldByButton[confirm] = false;
    input.releaseEdgeByButton[confirm] = true;
    held.loop();
    if (held.zoom.mode != xtczoom::Mode::Rotation ||
        held.zoom.rotation != xtczoom::Rotation::CounterClockwise) {
      return fail("Confirm release from the end screen changed Rotation after returning");
    }
    input.releaseEdgeByButton[confirm] = false;
    input.heldByButton[confirm] = true;
    input.pressEdgeByButton[confirm] = true;
    held.loop();
    input.pressEdgeByButton[confirm] = false;
    gMillis += ReaderUtils::SKIP_HOLD_MS + 1;
    input.heldMsByButton[confirm] = ReaderUtils::SKIP_HOLD_MS + 1;
    input.heldMs = ReaderUtils::SKIP_HOLD_MS + 1;
    held.loop();
    if (held.zoom.mode != xtczoom::Mode::Normal) {
      return fail("fresh Confirm hold on the page did not exit Rotation");
    }
    gMillis = 0;
  }
  SETTINGS.longPressButtonBehavior = CrossPointSettings::CHAPTER_SKIP;
  XtcReaderActivity activity;
  activity.xtc->pageCount = 1;
  activity.xtc->pageGeometry = {{528, 700, 1}};
  activity.currentPage = 0;
  {
    RenderLock lock(activity);
    activity.setViewModeLocked(xtczoom::Mode::Rotation);
    activity.syncPageViewport(0, 528, 700, 1);
    const int64_t bottom =
        static_cast<int64_t>(activity.zoom.viewport.scaledHeight) - activity.zoom.viewport.viewportHeight;
    while (activity.zoom.viewport.offsetY < bottom) {
      if (!rotationPanEventForTest(activity, true).consumed) {
        SETTINGS.longPressButtonBehavior = CrossPointSettings::CHAPTER_SKIP;
        return fail("test setup could not reach the final Rotation viewport");
      }
    }
  }

  auto& input = activity.mappedInput;
  const auto downIndex = static_cast<size_t>(MappedInputManager::Button::Right);
  input.pressEdgeByButton[downIndex] = true;
  input.heldByButton[downIndex] = true;
  activity.loop();
  input.pressEdgeByButton[downIndex] = false;

  input.releaseEdgeByButton[downIndex] = true;
  input.heldByButton[downIndex] = false;
  input.heldMsByButton[downIndex] = ReaderUtils::SKIP_HOLD_MS;
  input.heldMs = ReaderUtils::SKIP_HOLD_MS;
  activity.loop();
  input.releaseEdgeByButton[downIndex] = false;

  if (activity.currentPage.load() != activity.xtc->pageCount || activity.goHomeCount != 0) {
    SETTINGS.longPressButtonBehavior = CrossPointSettings::CHAPTER_SKIP;
    return fail("the final Rotation Down release did not stop at the end screen without going home");
  }

  // A new end-screen previous gesture must remain available after the owned
  // release which entered the end state has been consumed.
  freshClick(activity, MappedInputManager::Button::Left);
  const bool returnedToLastPage = activity.currentPage.load() == activity.xtc->pageCount - 1 &&
                                  activity.goHomeCount == 0;
  SETTINGS.longPressButtonBehavior = CrossPointSettings::CHAPTER_SKIP;
  if (!returnedToLastPage) {
    return fail("fresh end-screen navigation was not available after Rotation reached the end");
  }
  return 0;
}

// Runs at the RenderLock acquisition point, after handleZoomInput has already
// sampled end-screen eligibility. A remote forward turn wins the free lock in
// that window and moves the last content page to the end screen, so the local
// zoom event reaches the locked application with stale pre-lock eligibility.
XtcReaderActivity* remoteTurnBeforeLocalLock = nullptr;

void runRemoteTurnBeforeLocalLock() {
  XtcReaderActivity* activity = remoteTurnBeforeLocalLock;
  remoteTurnBeforeLocalLock = nullptr;
  if (activity) {
    activity->remotePageTurn(true, false);
  }
}

int checkEndEligibilityRevalidatedUnderLock() {
  XtcReaderActivity activity;
  activity.xtc->pageCount = 7;
  activity.currentPage = 6;  // last content page; not the end screen yet
  activity.zoom.mode = xtczoom::Mode::Zoom;
  activity.zoomPage = 6;
  xtczoom::setPage(activity.zoom, 528, 792, 528, 792);
  SETTINGS.longPressButtonBehavior = CrossPointSettings::CHAPTER_SKIP;

  auto& input = activity.mappedInput;
  const auto backIndex = static_cast<size_t>(MappedInputManager::Button::Back);

  primeLongZoomButton(activity, MappedInputManager::Button::Back);

  const int64_t offsetX = activity.zoom.viewport.offsetX;
  const int64_t offsetY = activity.zoom.viewport.offsetY;
  const int updatesBefore = activity.updateCount;

  remoteTurnBeforeLocalLock = &activity;
  RenderLock::beforeBlocking = runRemoteTurnBeforeLocalLock;
  const bool consumed = activity.handleZoomInput();
  RenderLock::beforeBlocking = nullptr;
  remoteTurnBeforeLocalLock = nullptr;

  if (activity.currentPage.load() != 7) {
    return fail("test setup: remote turn did not reach the end screen at the lock boundary");
  }
  if (consumed || activity.zoom.mode != xtczoom::Mode::Zoom) {
    return fail("long Back whose end-screen eligibility changed before the lock was owned by zoom instead of the end screen");
  }
  if (activity.updateCount != updatesBefore) {
    return fail("the interleaved long Back requested a zoom redraw instead of falling through to the end screen");
  }
  if (activity.zoom.viewport.offsetX != offsetX || activity.zoom.viewport.offsetY != offsetY) {
    return fail("the interleaved long Back changed the zoom viewport");
  }

  // The end screen owns the gesture: its Back release returns to the last page
  // rather than being consumed by zoom.
  activity.endOfBookOptions = std::make_unique<EndOfBookOptions>();
  activity.endOfBookOptionsReady.store(true, std::memory_order_release);

  input.heldByButton[backIndex] = false;
  input.releaseButton = MappedInputManager::Button::Back;
  input.releaseEdge = true;
  input.heldMs = ReaderUtils::SKIP_HOLD_MS;
  activity.loop();
  input.releaseEdge = false;

  if (activity.endOfBookOptions->lastPageCount != 1) {
    return fail("Back release after the interleaved long press did not reach the end menu");
  }
  if (activity.currentPage.load() != 6) {
    return fail("end-menu Back did not return to the last page");
  }
  SETTINGS.longPressButtonBehavior = CrossPointSettings::CHAPTER_SKIP;
  return 0;
}

// Legacy long actions drop the frame; zoom-owned releases use their own mask.
bool activityManagerFrame(XtcReaderActivity& activity) {
  if (activity.mappedInput.consumeSuppressedRelease()) return true;
  activity.loop();
  return false;
}

// On a gated activity the long Confirm gesture must remain ordinary reader
// input: no zoom, no long-press latch, no suppressed release, and the normal
// Confirm release still opens chapter selection.
int checkUnsupportedLongConfirmNotZoomed() {
  XtcReaderActivity activity;
  activity.xtc->pageCount = 100;
  activity.currentPage = 5;
  activity.syncPageViewport(5, 528, 792, 1);
  SETTINGS.longPressButtonBehavior = CrossPointSettings::CHAPTER_SKIP;

  gpio.xteinkDevice = false;
  auto& input = activity.mappedInput;
  const auto confirmIndex = static_cast<size_t>(MappedInputManager::Button::Confirm);

  gMillis = 1000;
  input.heldByButton[confirmIndex] = true;
  input.heldMs = 0;
  input.pressEdgeByButton[confirmIndex] = true;
  activity.loop();
  input.pressEdgeByButton[confirmIndex] = false;

  gMillis += ReaderUtils::SKIP_HOLD_MS;
  input.heldMs = ReaderUtils::SKIP_HOLD_MS;
  activity.loop();

  if (activity.zoom.mode == xtczoom::Mode::Zoom) {
    gpio.xteinkDevice = true;
    return fail("unsupported activity entered zoom from a long Confirm");
  }
  if (input.longFired[confirmIndex]) {
    gpio.xteinkDevice = true;
    return fail("unsupported activity consumed the long Confirm latch");
  }
  if (input.consumeSuppressedRelease()) {
    gpio.xteinkDevice = true;
    return fail("unsupported activity armed a suppressed release for long Confirm");
  }

  input.heldByButton[confirmIndex] = false;
  input.releaseEdgeByButton[confirmIndex] = true;
  gMillis += 50;
  if (activityManagerFrame(activity)) {
    gpio.xteinkDevice = true;
    return fail("manager dropped the unsupported Confirm release");
  }
  input.releaseEdgeByButton[confirmIndex] = false;

  if (activity.zoom.mode == xtczoom::Mode::Zoom) {
    gpio.xteinkDevice = true;
    return fail("unsupported activity entered zoom on the Confirm release");
  }
  if (!activity.resultHandler) {
    gpio.xteinkDevice = true;
    return fail("unsupported long Confirm did not reach normal chapter selection");
  }
  if (activity.readerMenuLaunches != 0 ||
      activity.renderer.orientation != GfxRenderer::Orientation::Portrait) {
    gpio.xteinkDevice = true;
    return fail("unsupported Confirm opened the new menu or changed reader orientation");
  }

  gpio.xteinkDevice = true;
  return 0;
}

// Unsupported builds have no zoom-owned end screen. A plain end screen (no
// populated end-of-book menu) must keep develop's chapter-selection behavior
// when chapters exist and Confirm is released. An active end menu keeps
// precedence over chapter selection.
int checkUnsupportedPlainEndChapterSelection() {
  const auto confirmIndex = static_cast<size_t>(MappedInputManager::Button::Confirm);

  {
    XtcReaderActivity activity;
    activity.xtc->pageCount = 10;
    activity.xtc->chapters = {1, 5};
    activity.currentPage = activity.xtc->getPageCount();
    if (!activity.isAtEndOfBook()) {
      return fail("test setup: expected a plain end screen");
    }
    if (activity.endOfBookOptions || activity.endOfBookOptionsReady.load()) {
      return fail("test setup: plain end screen must not have an active end menu");
    }

    auto& input = activity.mappedInput;
    input.heldByButton[confirmIndex] = true;
    input.pressEdgeByButton[confirmIndex] = true;
    activity.loop();
    input.pressEdgeByButton[confirmIndex] = false;

    input.heldByButton[confirmIndex] = false;
    input.releaseEdgeByButton[confirmIndex] = true;
    activity.loop();
    input.releaseEdgeByButton[confirmIndex] = false;

    if (!activity.resultHandler) {
      return fail("unsupported plain end screen Confirm release did not open chapter selection");
    }
    if (activity.activityManager.goToReaderCalls != 0) {
      return fail("unsupported plain end screen opened the end menu instead of chapter selection");
    }
  }

  {
    XtcReaderActivity activity;
    activity.xtc->pageCount = 10;
    activity.xtc->chapters = {1, 5};
    activity.currentPage = activity.xtc->getPageCount();
    activity.endOfBookOptions = std::make_unique<EndOfBookOptions>();
    activity.endOfBookOptionsReady.store(true, std::memory_order_release);

    auto& input = activity.mappedInput;
    input.releaseEdgeByButton[confirmIndex] = true;
    activity.loop();
    input.releaseEdgeByButton[confirmIndex] = false;

    if (activity.resultHandler) {
      return fail("active end menu lost precedence to chapter selection");
    }
    if (activity.activityManager.goToReaderCalls != 1) {
      return fail("active end menu did not handle the Confirm release");
    }
  }

  return 0;
}

int checkSharedHoldDoesNotArmZoom() {
  const unsigned long sharedHoldMs = ReaderUtils::SKIP_HOLD_MS + 50;

  {
    XtcReaderActivity activity;
    activity.xtc->pageCount = 100;
    activity.currentPage = 5;
    activity.syncPageViewport(5, 528, 792, 1);
    SETTINGS.longPressButtonBehavior = CrossPointSettings::CHAPTER_SKIP;

    auto& input = activity.mappedInput;
    const auto sideIndex = static_cast<size_t>(MappedInputManager::Button::PageForward);
    const auto confirmIndex = static_cast<size_t>(MappedInputManager::Button::Confirm);

    // The side page button has been down since before the shared hold
    // threshold. The SDK timer still belongs to that side press, so a Confirm
    // pressed only now inherits its age through getHeldTime().
    input.heldByButton[sideIndex] = true;
    input.heldMs = sharedHoldMs;
    input.heldByButton[confirmIndex] = true;
    input.pressEdgeByButton[confirmIndex] = true;
    activity.loop();
    input.pressEdgeByButton[confirmIndex] = false;

    if (activity.zoom.mode == xtczoom::Mode::Zoom) {
      return fail("a brief Confirm pressed while a side button was held for >700 ms entered zoom through the shared SDK hold timer");
    }

    // Release it while the side button is still down. getHeldTime() is still
    // the side button's age, so the short release must not be reclassified as
    // a long Confirm either.
    input.heldByButton[confirmIndex] = false;
    input.releaseEdgeByButton[confirmIndex] = true;
    if (activityManagerFrame(activity)) {
      return fail("a brief Confirm that stayed out of zoom left a suppressed release that would swallow the short Confirm");
    }
    input.releaseEdgeByButton[confirmIndex] = false;

    if (activity.zoom.mode == xtczoom::Mode::Zoom) {
      return fail("a brief Confirm released while a side button was held for >700 ms entered zoom through the shared SDK hold timer");
    }
    if (!activity.resultHandler) {
      return fail("the brief Confirm did not reach normal chapter selection");
    }
  }

  {
    XtcReaderActivity activity;
    activity.xtc->pageCount = 100;
    activity.currentPage = 5;
    activity.syncPageViewport(5, 528, 792, 1);
    SETTINGS.longPressButtonBehavior = CrossPointSettings::CHAPTER_SKIP;

    auto& input = activity.mappedInput;
    const auto sideIndex = static_cast<size_t>(MappedInputManager::Button::PageForward);
    const auto confirmIndex = static_cast<size_t>(MappedInputManager::Button::Confirm);

    // A screen transition can lose the Confirm press edge. The shared timer
    // still carries the side button's age, so first observation must start a
    // fresh local timer instead of firing a long Confirm immediately.
    input.heldByButton[sideIndex] = true;
    input.heldMs = sharedHoldMs;
    input.heldByButton[confirmIndex] = true;
    activity.loop();

    if (activity.zoom.mode == xtczoom::Mode::Zoom) {
      return fail("a missed initial Confirm press inherited the held side button's age and entered zoom");
    }

    input.heldByButton[confirmIndex] = false;
    input.releaseEdgeByButton[confirmIndex] = true;
    if (activityManagerFrame(activity)) {
      return fail("a missed initial Confirm press left a suppressed release");
    }
    input.releaseEdgeByButton[confirmIndex] = false;

    if (activity.zoom.mode == xtczoom::Mode::Zoom || !activity.resultHandler) {
      return fail("the missed initial Confirm press did not resolve to normal chapter selection");
    }
  }

  {
    XtcReaderActivity activity;
    prepareZoomActivity(activity);  // zoom active at page 5
    activity.syncPageViewport(5, 528, 792, 1);
    // Pre-position at the right edge so the brief Back (pan-left) has travel.
    xtczoom::pan(activity.zoom.viewport, xtczoom::PanDirection::Right);
    auto& input = activity.mappedInput;
    const auto sideIndex = static_cast<size_t>(MappedInputManager::Button::PageForward);
    const auto backIndex = static_cast<size_t>(MappedInputManager::Button::Back);
    const int64_t offsetX = activity.zoom.viewport.offsetX;

    // Same shared timer in zoom: a brief Back must not become the long exit.
    input.heldByButton[sideIndex] = true;
    input.heldMs = sharedHoldMs;
    input.heldByButton[backIndex] = true;
    input.pressEdgeByButton[backIndex] = true;
    activity.loop();
    input.pressEdgeByButton[backIndex] = false;

    if (activity.zoom.mode != xtczoom::Mode::Zoom) {
      return fail("a brief Back pressed while a side button was held for >700 ms exited zoom through the shared SDK hold timer");
    }

    input.heldByButton[backIndex] = false;
    input.releaseEdgeByButton[backIndex] = true;
    if (activityManagerFrame(activity)) {
      return fail("a brief Back that stayed in zoom left a suppressed release that would swallow the short Back");
    }
    input.releaseEdgeByButton[backIndex] = false;

    if (activity.zoom.mode != xtczoom::Mode::Zoom) {
      return fail("a brief Back released while a side button was held for >700 ms exited zoom through the shared SDK hold timer");
    }
    if (activity.zoom.viewport.offsetX == offsetX) {
      return fail("the brief Back release did not pan in zoom");
    }
  }

  SETTINGS.longPressButtonBehavior = CrossPointSettings::CHAPTER_SKIP;
  return 0;
}

int checkRemoteEndLongBackRelease() {
  const unsigned long holdMs = ReaderUtils::SKIP_HOLD_MS;
  XtcReaderActivity activity;
  activity.xtc->pageCount = 7;
  activity.currentPage = 6;  // last content page; not the end screen yet
  activity.zoom.mode = xtczoom::Mode::Zoom;
  activity.zoomPage = 6;
  xtczoom::setPage(activity.zoom, 528, 792, 528, 792);
  SETTINGS.longPressButtonBehavior = CrossPointSettings::CHAPTER_SKIP;

  auto& input = activity.mappedInput;
  const auto backIndex = static_cast<size_t>(MappedInputManager::Button::Back);

  // Back has been held past the threshold: this is the wasLongPressed() frame,
  // not the initial press. Prime a real press edge so the local per-button age
  // reaches the threshold without borrowing the shared group timer.
  primeLongZoomButton(activity, MappedInputManager::Button::Back, holdMs + 50);

  // The remote turn wins the render lock while the local long Back waits, so
  // the page reaches the end screen before the zoom event is applied.
  remoteTurnBeforeLocalLock = &activity;
  RenderLock::beforeBlocking = runRemoteTurnBeforeLocalLock;
  activity.loop();
  RenderLock::beforeBlocking = nullptr;
  remoteTurnBeforeLocalLock = nullptr;

  if (activity.currentPage.load() != 7) {
    return fail("test setup: remote turn did not reach the end screen while the local long press waited for the lock");
  }
  if (activity.zoom.mode != xtczoom::Mode::Zoom) {
    return fail("test setup: long Back was applied despite the end-screen revalidation");
  }

  activity.endOfBookOptions = std::make_unique<EndOfBookOptions>();
  activity.endOfBookOptionsReady.store(true, std::memory_order_release);

  // The physical release is the only edge that can return from the end menu.
  input.heldByButton[backIndex] = false;
  input.releaseEdgeByButton[backIndex] = true;
  input.heldMs = holdMs + 50;

  // The zoom action did not apply, so it must not leave a suppressed release
  // armed; otherwise wasReleased() would hide this Back release before the end
  // menu could turn it into Action::LastPage.
  if (activityManagerFrame(activity)) {
    return fail("the revalidated long Back armed a suppressed release and the activity frame was gated");
  }
  input.releaseEdgeByButton[backIndex] = false;

  if (activity.endOfBookOptions->lastPageCount != 1) {
    return fail("the Back release after the interleaved long press did not reach the end menu");
  }
  if (activity.currentPage.load() != 6) {
    return fail("the end-menu Back did not return to the last page");
  }
  SETTINGS.longPressButtonBehavior = CrossPointSettings::CHAPTER_SKIP;
  return 0;
}

int checkFrontAndSideSameFrame() {
  {
    XtcReaderActivity confirmOnly;
    prepareZoomActivity(confirmOnly);
    auto& buttons = confirmOnly.mappedInput;
    const auto confirm = static_cast<size_t>(MappedInputManager::Button::Confirm);
    const int64_t offsetX = confirmOnly.zoom.viewport.offsetX;
    buttons.releaseEdgeByButton[confirm] = true;
    buttons.heldMsByButton[confirm] = 50;
    if (activityManagerFrame(confirmOnly) || confirmOnly.currentPage.load() != 5 ||
        confirmOnly.zoom.viewport.offsetX == offsetX) {
      return fail("Confirm-only release did not pan without turning a page");
    }
  }
  {
    XtcReaderActivity simultaneous;
    prepareZoomActivity(simultaneous);
    auto& buttons = simultaneous.mappedInput;
    const auto confirm = static_cast<size_t>(MappedInputManager::Button::Confirm);
    const auto side = static_cast<size_t>(MappedInputManager::Button::PageForward);
    const int64_t offsetX = simultaneous.zoom.viewport.offsetX;
    buttons.releaseEdgeByButton[confirm] = true;
    buttons.releaseEdgeByButton[side] = true;
    buttons.heldMsByButton[confirm] = 50;
    buttons.heldMsByButton[side] = 50;
    if (activityManagerFrame(simultaneous)) {
      return fail("manager dropped the simultaneous Confirm and side frame");
    }
    if (simultaneous.zoom.viewport.offsetX == offsetX || simultaneous.currentPage.load() != 6) {
      return fail("simultaneous Confirm pan and side page turn were not both delivered");
    }
  }
  {
    XtcReaderActivity simultaneous;
    prepareZoomActivity(simultaneous);
    xtczoom::pan(simultaneous.zoom.viewport, xtczoom::PanDirection::Right);
    auto& buttons = simultaneous.mappedInput;
    const auto back = static_cast<size_t>(MappedInputManager::Button::Back);
    const auto side = static_cast<size_t>(MappedInputManager::Button::PageForward);
    const int64_t offsetX = simultaneous.zoom.viewport.offsetX;
    buttons.releaseEdgeByButton[back] = true;
    buttons.releaseEdgeByButton[side] = true;
    buttons.heldMsByButton[back] = 50;
    buttons.heldMsByButton[side] = 50;
    if (activityManagerFrame(simultaneous)) {
      return fail("manager dropped the simultaneous Back and side frame");
    }
    if (simultaneous.zoom.viewport.offsetX == offsetX || simultaneous.currentPage.load() != 6 ||
        simultaneous.goHomeCount != 0 || simultaneous.activityManager.fileBrowserCalls != 0) {
      return fail("simultaneous Back pan and side page turn leaked or were not both delivered");
    }
  }
  XtcReaderActivity activity;
  prepareZoomActivity(activity);  // zoom active at page 5, release-triggered turns
  auto& input = activity.mappedInput;
  const auto frontIndex = static_cast<size_t>(MappedInputManager::Button::Right);
  const auto sideIndex = static_cast<size_t>(MappedInputManager::Button::PageForward);
  const int64_t offsetY = activity.zoom.viewport.offsetY;

  // Both releases arrive in one pass: zoom owns the front release (vertical
  // pan) while the side release is the shared reader's page turn.
  input.releaseEdgeByButton[frontIndex] = true;
  input.heldByButton[frontIndex] = false;
  input.releaseEdgeByButton[sideIndex] = true;
  input.heldByButton[sideIndex] = false;
  input.heldMs = 50;

  activity.loop();
  input.releaseEdgeByButton[frontIndex] = false;
  input.releaseEdgeByButton[sideIndex] = false;

  if (activity.zoom.viewport.offsetY == offsetY) {
    return fail("the zoom-owned front release in the same frame as a side page turn did not pan");
  }
  if (activity.currentPage.load() != 6) {
    return fail("the side page turn in the same frame as a zoom-owned front release was lost or the front leaked into page navigation");
  }
  if (activity.zoom.mode != xtczoom::Mode::Zoom) {
    return fail("the side page turn in the same frame as a zoom front release ended zoom");
  }
  return 0;
}

// --- Handoff review findings. ---

// The zoom viewport matches normal page rendering: the full framebuffer. It is
// not shrunk by bezel insets, so a screen-sized page's 2x image splits into
// exact quarters. Only an enabled XTC status bar is excluded (monochrome).
int checkOrientedInsetViewport() {
  XtcReaderActivity activity;
  activity.currentPage = 9;
  activity.renderer.insetTop = 9;
  activity.renderer.insetRight = 3;
  activity.renderer.insetBottom = 3;
  activity.renderer.insetLeft = 3;

  const int screenWidth = activity.renderer.width;
  const int screenHeight = activity.renderer.height;
  const int insetTop = activity.renderer.insetTop;
  const int insetBottom = activity.renderer.insetBottom;
  const int statusBarHeight = 32;

  struct Case {
    uint8_t bitDepth;
    uint8_t mode;
    const char* name;
  };
  const Case cases[] = {
      {1, CrossPointSettings::XTC_STATUS_BAR_HIDE, "mono/no-bar"},
      {1, CrossPointSettings::XTC_STATUS_BAR_BOTTOM, "mono/bottom-bar"},
      {1, CrossPointSettings::XTC_STATUS_BAR_TOP, "mono/top-bar"},
      {2, CrossPointSettings::XTC_STATUS_BAR_HIDE, "gray/no-bar"},
      {2, CrossPointSettings::XTC_STATUS_BAR_BOTTOM, "gray/bottom-mode-ignored"},
  };

  for (const Case& testCase : cases) {
    SETTINGS.xtcStatusBarMode = testCase.mode;
    activity.viewportDirty.store(true, std::memory_order_release);
    activity.syncPageViewport(9, 528, 792, testCase.bitDepth);

    // Zoom matches normal page rendering: full screen, no bezel-inset shrink.
    // Only an enabled status-bar band is excluded.
    int visibleTop = 0;
    int visibleBottom = screenHeight;
    if (testCase.bitDepth == 1 && testCase.mode == CrossPointSettings::XTC_STATUS_BAR_BOTTOM) {
      visibleBottom = screenHeight - insetBottom - statusBarHeight - 4;
    } else if (testCase.bitDepth == 1 && testCase.mode == CrossPointSettings::XTC_STATUS_BAR_TOP) {
      visibleTop = insetTop + statusBarHeight + 4;
    }
    const int visibleLeft = 0;
    const int visibleRight = screenWidth;
    const int expectedWidth = visibleRight - visibleLeft;
    const int expectedHeight = visibleBottom - visibleTop;

    const xtczoom::Viewport& viewport = activity.zoom.viewport;
    if (viewport.originX != visibleLeft || viewport.originY != visibleTop ||
        viewport.viewportWidth != expectedWidth || viewport.viewportHeight != expectedHeight) {
      std::cerr << "FAIL: " << testCase.name << " viewport origin/size is (" << viewport.originX << ","
                << viewport.originY << ") " << viewport.viewportWidth << "x" << viewport.viewportHeight
                << "; expected (" << visibleLeft << "," << visibleTop << ") " << expectedWidth << "x"
                << expectedHeight << "\n";
      SETTINGS.xtcStatusBarMode = CrossPointSettings::XTC_STATUS_BAR_HIDE;
      return 1;
    }

    struct Corner {
      uint16_t sourceX;
      uint16_t sourceY;
      const char* name;
    };
    const Corner corners[] = {
        {0, 0, "top-left"},
        {527, 0, "top-right"},
        {0, 791, "bottom-left"},
        {527, 791, "bottom-right"},
    };

    for (const Corner& corner : corners) {
      xtczoom::Viewport panned = viewport;
      panned.offsetX = 0;
      panned.offsetY = 0;
      if (corner.sourceX != 0) {
        while (panned.offsetX < static_cast<int64_t>(panned.scaledWidth) - panned.viewportWidth) {
          if (!xtczoom::pan(panned, xtczoom::PanDirection::Right)) return fail("could not reach right edge");
        }
      }
      if (corner.sourceY != 0) {
        while (panned.offsetY < static_cast<int64_t>(panned.scaledHeight) - panned.viewportHeight) {
          if (!xtczoom::pan(panned, xtczoom::PanDirection::Down)) return fail("could not reach bottom edge");
        }
      }

      bool found = false;
      int screenX = -1;
      int screenY = -1;
      for (int destY = 0; destY < static_cast<int>(panned.viewportHeight) && !found; ++destY) {
        for (int destX = 0; destX < static_cast<int>(panned.viewportWidth); ++destX) {
          uint16_t sourceX = 0;
          uint16_t sourceY = 0;
          if (xtczoom::mapPixel(panned, destX, destY, sourceX, sourceY) && sourceX == corner.sourceX &&
              sourceY == corner.sourceY) {
            screenX = panned.originX + destX;
            screenY = panned.originY + destY;
            found = true;
            break;
          }
        }
      }

      if (!found || screenX < visibleLeft || screenX >= visibleRight || screenY < visibleTop ||
          screenY >= visibleBottom) {
        std::cerr << "FAIL: " << testCase.name << " source " << corner.name << " (" << corner.sourceX << ","
                  << corner.sourceY << ") is not reachable inside the viewable area"
                  << (found ? "" : " (not mapped)") << "; screen=(" << screenX << "," << screenY << ")\n";
        SETTINGS.xtcStatusBarMode = CrossPointSettings::XTC_STATUS_BAR_HIDE;
        return 1;
      }
    }
  }

  SETTINGS.xtcStatusBarMode = CrossPointSettings::XTC_STATUS_BAR_HIDE;
  return 0;
}

int checkRotationModeOrientationAndViewport() {
  ProgressFile::reset();
  XtcReaderActivity activity;
  activity.currentPage = 0;
  activity.xtc->pageCount = 2;
  activity.xtc->pageGeometry = {{100, 1210, 1}, {200, 50, 1}};
  TrackedPage::unlockedWrites.store(0);

  {
    RenderLock lock(activity);
    activity.setViewModeLocked(xtczoom::Mode::Rotation);
    activity.syncPageViewport(0, 100, 1210, 1);
  }
  if (activity.zoom.mode != xtczoom::Mode::Rotation ||
      activity.renderer.orientation != GfxRenderer::Orientation::LandscapeCounterClockwise ||
      activity.zoom.viewport.viewportWidth != 792 || activity.zoom.viewport.viewportHeight != 528 ||
      activity.zoom.viewport.scaleNumerator != 792 || activity.zoom.viewport.scaleDenominator != 100 ||
      activity.zoom.viewport.offsetY != 0) {
    return fail("Rotation entry did not set counter-clockwise landscape and fit the source width in logical coordinates");
  }
  if (activity.pendingProgressPage.load() != UINT32_MAX || ProgressFile::writeCount() != 0) {
    return fail("entering Rotation changed persisted page progress");
  }
  SETTINGS.xtcStatusBarMode = CrossPointSettings::XTC_STATUS_BAR_BOTTOM;
  {
    RenderLock lock(activity);
    activity.viewportDirty.store(true, std::memory_order_release);
    activity.syncPageViewport(0, 100, 1210, 1);
  }
  if (activity.zoom.viewport.viewportWidth != 792 || activity.zoom.viewport.viewportHeight != 492) {
    SETTINGS.xtcStatusBarMode = CrossPointSettings::XTC_STATUS_BAR_HIDE;
    return fail("Rotation did not recompute landscape viewport bounds for the monochrome status bar");
  }
  SETTINGS.xtcStatusBarMode = CrossPointSettings::XTC_STATUS_BAR_HIDE;
  {
    RenderLock lock(activity);
    activity.viewportDirty.store(true, std::memory_order_release);
    activity.syncPageViewport(0, 100, 1210, 1);
  }

  // The tall first page ends with a partial viewport strip. Advance to its
  // clamped bottom, then cross to a differently sized,
  // short second page; that page must start at its own centered top position.
  const int64_t firstPageBottom = static_cast<int64_t>(activity.zoom.viewport.scaledHeight) - 528;
  while (activity.zoom.viewport.offsetY < firstPageBottom) {
    RenderLock lock(activity);
    if (!rotationPanEventForTest(activity, true).consumed || activity.currentPage.load() != 0) {
      return fail("Rotation failed to pan within the current page before its bottom");
    }
  }
  if (activity.pendingProgressPage.load() != UINT32_MAX || ProgressFile::writeCount() != 0) {
    return fail("within-page Rotation panning recorded a page turn or progress write");
  }
  {
    RenderLock lock(activity);
    if (!rotationPanEventForTest(activity, true).consumed) return fail("Rotation bottom did not consume the next-page boundary");
  }
  if (activity.currentPage.load() != 1 || activity.pendingProgressPage.load() != 1 ||
      activity.zoom.viewport.imageWidth != 200 ||
      activity.zoom.viewport.imageHeight != 50 || activity.zoom.viewport.offsetY != -165 ||
      activity.zoom.viewport.scaledWidth != 792 || activity.zoom.viewport.scaledHeight != 198) {
    return fail("Rotation next-page entry reused old geometry or did not start at the short page's top");
  }

  // Up at the top of the short page returns to the prior page's own bottom,
  // not a bottom computed from the short destination dimensions.
  {
    RenderLock lock(activity);
    if (!rotationPanEventForTest(activity, false).consumed) return fail("Rotation top did not consume the previous-page boundary");
  }
  if (activity.currentPage.load() != 0 || activity.zoom.viewport.imageWidth != 100 ||
      activity.zoom.viewport.imageHeight != 1210 || activity.zoom.viewport.offsetY != firstPageBottom) {
    return fail("Rotation previous-page entry did not use the previous page's dimensions and bottom");
  }

  const int orientationChanges = activity.renderer.orientationChanges;
  {
    RenderLock lock(activity);
    activity.setViewModeLocked(xtczoom::Mode::Normal);
  }
  if (activity.zoom.mode != xtczoom::Mode::Normal ||
      activity.renderer.orientation != GfxRenderer::Orientation::Portrait ||
      activity.renderer.orientationChanges != orientationChanges + 1) {
    return fail("leaving Rotation did not restore portrait renderer orientation");
  }
  if (TrackedPage::unlockedWrites.load() != 0) {
    return fail("Rotation page navigation mutated currentPage outside RenderLock");
  }
  return 0;
}

int checkRotationPageBoundariesAndEndReturn() {
  XtcReaderActivity activity;
  activity.xtc->pageCount = 1;
  activity.xtc->pageGeometry = {{100, 1200, 1}};
  activity.currentPage = 0;
  TrackedPage::unlockedWrites.store(0);
  {
    RenderLock lock(activity);
    activity.setViewModeLocked(xtczoom::Mode::Rotation);
    activity.syncPageViewport(0, 100, 1200, 1);
  }

  const int64_t bottom = static_cast<int64_t>(activity.zoom.viewport.scaledHeight) - 528;
  while (activity.zoom.viewport.offsetY < bottom) {
    RenderLock lock(activity);
    if (!rotationPanEventForTest(activity, true).consumed) return fail("one-page Rotation did not consume a within-page pan");
  }
  {
    RenderLock lock(activity);
    if (!rotationPanEventForTest(activity, true).consumed) return fail("final-page bottom did not advance to the end screen");
  }
  if (activity.currentPage.load() != 1 || !activity.isAtEndOfBook()) {
    return fail("final-page bottom did not enter the existing end-of-book state");
  }

  activity.onReturnFromEndOfBook();
  if (activity.currentPage.load() != 0) return fail("end-screen return did not restore the final page");
  {
    RenderLock lock(activity);
    activity.ensurePageViewportLocked();
  }
  if (activity.zoom.viewport.offsetY != bottom) {
    return fail("returning from the end screen in Rotation did not enter the last page at its bottom");
  }

  // At the first page's top, Up is consumed as a no-op boundary, never as a
  // within-page wrap and never as a page decrement.
  {
    RenderLock lock(activity);
    activity.zoom.viewport.offsetY = 0;
    const RotationPanEventResultForTest result = rotationPanEventForTest(activity, false);
    if (!result.consumed || result.viewportChanged) {
      return fail("first-page Up boundary was not consumed as an unchanged edge");
    }
  }
  if (activity.currentPage.load() != 0 || activity.zoom.viewport.offsetY != 0) {
    return fail("first-page Up wrapped or changed page state");
  }
  if (TrackedPage::unlockedWrites.load() != 0) {
    return fail("Rotation end and page-boundary navigation mutated currentPage outside RenderLock");
  }
  return 0;
}

int checkRotationLongExitRestoresPortrait() {
  for (const MappedInputManager::Button button :
       {MappedInputManager::Button::Back, MappedInputManager::Button::Confirm}) {
    XtcReaderActivity activity;
    activity.xtc->pageCount = 2;
    activity.currentPage = 0;
    {
      RenderLock lock(activity);
      activity.setViewModeLocked(xtczoom::Mode::Rotation);
      activity.syncPageViewport(0, 528, 792, 1);
    }
    const auto landscape = activity.renderer.orientation;
    if (landscape == GfxRenderer::Orientation::Portrait) {
      return fail("Rotation setup did not establish landscape before the long-exit gesture");
    }

    primeLongZoomButton(activity, button);
    if (!activity.handleZoomInput()) {
      return fail("long Back or Confirm was not consumed while Rotation was active");
    }
    if (activity.zoom.mode != xtczoom::Mode::Normal ||
        activity.renderer.orientation != GfxRenderer::Orientation::Portrait) {
      return fail("long Back or Confirm did not exit Rotation to Normal portrait");
    }
    auto& input = activity.mappedInput;
    const auto index = static_cast<size_t>(button);
    input.heldByButton[index] = false;
    input.releaseEdgeByButton[index] = true;
    activity.loop();
    input.releaseEdgeByButton[index] = false;
    if (activity.goHomeCount != 0 || activity.resultHandler || activity.activityManager.fileBrowserCalls != 0) {
      return fail("long-exit release escaped to Back navigation or the reader menu");
    }
  }
  return 0;
}

int checkRotationShortButtonsToggleRendererDirection() {
  for (const MappedInputManager::Button button :
       {MappedInputManager::Button::Back, MappedInputManager::Button::Confirm}) {
    XtcReaderActivity activity;
    activity.xtc->pageCount = 2;
    activity.currentPage = 0;
    {
      RenderLock lock(activity);
      activity.setViewModeLocked(xtczoom::Mode::Rotation);
      activity.syncPageViewport(0, 528, 792, 1);
      if (xtczoom::panRotated(activity.zoom.viewport, true) != xtczoom::PanResult::Moved ||
          activity.zoom.viewport.offsetY == 0) {
        return fail("test setup did not pan Rotation away from the top");
      }
    }
    const int orientationChanges = activity.renderer.orientationChanges;
    const int redraws = activity.updateCount;
    const auto input = button;
    activity.mappedInput.releaseButton = input;
    activity.mappedInput.releaseEdge = true;
    activity.mappedInput.heldMs = 50;
    if (!activity.handleZoomInput()) {
      return fail("short Back or Confirm was not consumed while Rotation was active");
    }
    if (activity.zoom.mode != xtczoom::Mode::Rotation || activity.zoom.rotation != xtczoom::Rotation::Clockwise ||
        activity.renderer.orientation != GfxRenderer::Orientation::LandscapeClockwise ||
        activity.renderer.orientationChanges != orientationChanges + 1 || activity.updateCount != redraws + 1 ||
        activity.zoom.viewport.offsetY != 0) {
      return fail("short Back or Confirm did not toggle renderer direction and restart at the top");
    }
  }
  return 0;
}

int checkRotationRepeatedModeAndDirectionTransitions() {
  XtcReaderActivity activity;
  activity.xtc->pageCount = 2;
  activity.currentPage = 0;
  for (int cycle = 0; cycle < 3; ++cycle) {
    {
      RenderLock lock(activity);
      activity.setViewModeLocked(xtczoom::Mode::Rotation);
      activity.syncPageViewport(0, 528, 792, 1);
    }
    if (activity.zoom.mode != xtczoom::Mode::Rotation ||
        activity.renderer.orientation != GfxRenderer::Orientation::LandscapeCounterClockwise) {
      return fail("repeated Rotation entry did not restore counter-clockwise orientation");
    }
    for (const auto button : {MappedInputManager::Button::Back, MappedInputManager::Button::Confirm}) {
      activity.mappedInput.releaseButton = button;
      activity.mappedInput.releaseEdge = true;
      activity.mappedInput.heldMs = 50;
      if (!activity.handleZoomInput() || activity.zoom.rotation != xtczoom::Rotation::Clockwise ||
          activity.zoom.viewport.offsetY != 0) {
        return fail("Rotation direction transition did not toggle and restart at top");
      }
      activity.mappedInput.releaseEdge = false;
      activity.mappedInput.releaseButton = button;
      activity.mappedInput.releaseEdge = true;
      if (!activity.handleZoomInput() || activity.zoom.rotation != xtczoom::Rotation::CounterClockwise ||
          activity.zoom.viewport.offsetY != 0) {
        return fail("second Rotation direction transition did not restore counter-clockwise at top");
      }
      activity.mappedInput.releaseEdge = false;
    }
    {
      RenderLock lock(activity);
      activity.setViewModeLocked(xtczoom::Mode::Zoom);
    }
    if (activity.zoom.mode != xtczoom::Mode::Zoom ||
        activity.renderer.orientation != GfxRenderer::Orientation::Portrait) {
      return fail("Rotation-to-Zoom transition did not restore portrait orientation");
    }
    {
      RenderLock lock(activity);
      activity.setViewModeLocked(xtczoom::Mode::Normal);
      activity.setViewModeLocked(xtczoom::Mode::Rotation);
      activity.setViewModeLocked(xtczoom::Mode::Normal);
    }
    if (activity.zoom.mode != xtczoom::Mode::Normal ||
        activity.renderer.orientation != GfxRenderer::Orientation::Portrait) {
      return fail("repeated Rotation entry/exit did not end in portrait Normal");
    }
  }
  return 0;
}

std::promise<void>* rotationLocalBlockingAttempt = nullptr;

void signalRotationLocalBlockingAttempt() {
  if (rotationLocalBlockingAttempt) rotationLocalBlockingAttempt->set_value();
}

int checkRotationLocalRemoteLockAndIdentityOrdering() {
  XtcReaderActivity activity;
  activity.xtc->pageCount = 20;
  activity.xtc->pageGeometry = {{528, 1500, 1}, {264, 1100, 1}};
  activity.currentPage = 5;
  gMillis = 0;
  gEpoch = 100;
  {
    RenderLock lock(activity);
    activity.setViewModeLocked(xtczoom::Mode::Rotation);
    activity.syncPageViewport(5, 528, 1500, 1);
    const int64_t bottom =
        static_cast<int64_t>(activity.zoom.viewport.scaledHeight) - activity.zoom.viewport.viewportHeight;
    while (activity.zoom.viewport.offsetY < bottom) {
      if (!rotationPanEventForTest(activity, true).consumed) return fail("test setup could not reach Rotation page bottom");
    }
    activity.completeSessionRenderForTest();
  }
  gMillis = 10000;
  gEpoch = 110;

  auto& input = activity.mappedInput;
  const auto down = MappedInputManager::Button::Right;
  const auto downIndex = static_cast<size_t>(down);
  input.pressEdgeByButton[downIndex] = true;
  input.heldByButton[downIndex] = true;
  activity.loop();
  input.pressEdgeByButton[downIndex] = false;
  input.releaseEdgeByButton[downIndex] = true;
  input.heldByButton[downIndex] = false;

  HeldLock held;
  held.waitReady();
  std::promise<void> blockingAttemptPromise;
  std::future<void> blockingAttempt = blockingAttemptPromise.get_future();
  rotationLocalBlockingAttempt = &blockingAttemptPromise;
  RenderLock::beforeBlocking = signalRotationLocalBlockingAttempt;
  std::thread local([&] {
    activity.loop();
  });

  const bool localAttemptObserved =
      blockingAttempt.wait_for(std::chrono::seconds(2)) == std::future_status::ready;
  std::promise<bool> remoteResultPromise;
  std::future<bool> remoteResult = remoteResultPromise.get_future();
  std::thread remote([&] { remoteResultPromise.set_value(activity.remotePageTurn(false, false)); });
  const bool remoteReturnedWhileLocked =
      remoteResult.wait_for(std::chrono::seconds(2)) == std::future_status::ready;
  const uint32_t pageWhileLocked = activity.currentPage.load();

  // Always unblock and join both callers before reporting any failure. In
  // particular, a regressed blocking remote call must not strand this test.
  held.finish();
  local.join();
  remote.join();
  RenderLock::beforeBlocking = nullptr;
  rotationLocalBlockingAttempt = nullptr;
  const bool remoteAcceptedWhileLocked = remoteResult.get();
  input.releaseEdgeByButton[downIndex] = false;
  if (!localAttemptObserved) {
    return fail("Rotation local worker did not signal its blocking RenderLock attempt before timeout");
  }
  if (!remoteReturnedWhileLocked) {
    return fail("Rotation remote navigation did not return while RenderLock was held");
  }
  if (pageWhileLocked != 5 || remoteAcceptedWhileLocked) {
    std::cerr << "FAIL: Rotation remote/local lock ordering changed page while held (page="
              << pageWhileLocked << ", remoteAccepted=" << remoteAcceptedWhileLocked << ")\n";
    return 1;
  }
  if (activity.currentPage.load() != 6 || activity.pendingProgressPage.load() != 6) {
    return fail("Rotation local boundary navigation did not commit exactly one page identity");
  }
  const ScreenshotInfo screenshot = activity.getScreenshotInfo();
  if (screenshot.readerType != ScreenshotInfo::ReaderType::Xtc || screenshot.currentPage != 7 ||
      screenshot.totalPages != 20 || screenshot.progressPercent != 35 ||
      screenshot.endProgressPercent != 35) {
    std::cerr << "FAIL: Rotation screenshot metadata page=" << screenshot.currentPage
              << "/" << screenshot.totalPages << " progress=" << screenshot.progressPercent
              << " endProgress=" << screenshot.endProgressPercent << " (expected page 7/20, 35/35)\n";
    return 1;
  }

  gMillis = 15000;
  gEpoch = 115;
  {
    RenderLock lock(activity);
    activity.completeSessionRenderForTest();
  }
  if (activity.session().durationSeconds() != 15u ||
      activity.session().startProgressBp() != 0 || activity.session().endProgressBp() != 0) {
    std::cerr << "FAIL: Rotation boundary render committed "
              << activity.session().durationSeconds()
              << "s (expected render-anchored 15s), progress="
              << activity.session().startProgressBp() << "->"
              << activity.session().endProgressBp() << "\n";
    return 1;
  }
  return 0;
}

int checkUnsupportedOversizedPageNavigation() {
  XtcReaderActivity activity;
  activity.xtc->pageWidth = 1056;
  activity.xtc->pageHeight = 2400;
  if (!activity.pageTurn(true) || activity.currentPage.load() != 1) {
    return fail("Unsupported profile must turn the oversized page on the first forward press");
  }
  if (!activity.pageTurn(false) || activity.currentPage.load() != 0) {
    return fail("Unsupported profile must turn back on the first backward press");
  }
  return 0;
}

int checkUnsupportedOversizedUnscaledRendering() {
  XtcReaderActivity activity;
  activity.renderer.width = 4;
  activity.renderer.height = 3;
  const std::vector<uint8_t> mono(32, 0xBD);
  if (!activity.renderCurrentPassForTest(mono.data(), mono.size(), 8, 32, 1, xtcpage::RenderPass::Mono) ||
      activity.renderer.drawnPixels.size() != 3u) {
    return fail("Unsupported monochrome page must draw the visible source column without scaling");
  }
  for (const auto& pixel : activity.renderer.drawnPixels) {
    if (pixel.x != 1 || !pixel.black) return fail("Unsupported monochrome page drew an incorrect source column");
  }
  activity.renderer.drawnPixels.clear();
  std::vector<uint8_t> gray(64, 0);
  for (size_t rowByte = 0; rowByte < 4; ++rowByte) gray[4 + rowByte] = 0xFF;
  gray[24] = 0x80;
  if (!activity.renderCurrentPassForTest(gray.data(), gray.size(), 8, 32, 2, xtcpage::RenderPass::GrayscaleBase) ||
      activity.renderer.drawnPixels.size() != 1u || activity.renderer.drawnPixels[0].x != 1 ||
      activity.renderer.drawnPixels[0].y != 0 || !activity.renderer.drawnPixels[0].black) {
    return fail("Unsupported grayscale page must draw the visible source pixel without scaling");
  }
  return 0;
}

int checkUnsupportedOversizedRemoteTurn() {
  XtcReaderActivity activity;
  if (!activity.remotePageTurn(true, false) || activity.currentPage.load() != 1) {
    return fail("Remote page turn must not become an automatic viewport pan");
  }
  return 0;
}

int checkNormalReturnFromEndStartsAtBottom() {
  XtcReaderActivity activity;
  activity.xtc->pageCount = 1;
  activity.syncPageViewport(0, 1056, 2400, 1);
  if (!activity.remotePageTurn(true, false)) return fail("test setup could not reach end screen");
  activity.onReturnFromEndOfBook();
  activity.syncPageViewport(0, 1056, 2400, 1);
  if (activity.zoom.viewport.offsetY != 408) {
    return fail("Returning from the end must open an oversized last page at the bottom");
  }
  return 0;
}

int checkMixedSizeBackwardEntry() {
  XtcReaderActivity activity;
  activity.currentPage = 1;
  activity.syncPageViewport(1, 528, 792, 1);
  if (!activity.pageTurn(false) || activity.currentPage.load() != 0) {
    return fail("Backward turn from a normal-sized page did not reach the previous page");
  }
  activity.syncPageViewport(0, 1056, 2400, 1);
  if (activity.zoom.viewport.offsetY != 408) {
    return fail("Mixed-size backward turn did not enter the oversized page at its bottom");
  }
  return 0;
}

int checkNormalHalfViewportPaging() {
  XtcReaderActivity activity;
  activity.xtc->pageGeometry = {{1056, 2400, 1}, {1056, 2400, 1}};
  activity.syncPageViewport(0, 1056, 2400, 1);
  if (activity.pageTurn(true) || activity.zoom.viewport.offsetY != 396 ||
      activity.pageTurn(true) || activity.zoom.viewport.offsetY != 408) {
    return fail("Normal page must pan half a viewport and clamp to the bottom");
  }
  if (!activity.pageTurn(true) || activity.currentPage.load() != 1) {
    return fail("Normal page must turn only after another forward press at the bottom");
  }
  activity.syncPageViewport(1, 1056, 2400, 1);
  if (!activity.pageTurn(false) || activity.currentPage.load() != 0) {
    return fail("Normal backward turn at top must open the previous page");
  }
  activity.syncPageViewport(0, 1056, 2400, 1);
  if (activity.zoom.viewport.offsetY != 408 || activity.pageTurn(false) ||
      activity.zoom.viewport.offsetY != 396 || activity.pageTurn(false) || activity.zoom.viewport.offsetY != 0) {
    return fail("Normal backward entry must start at bottom and use the same half-screen anchors");
  }
  return 0;
}

int checkNormalHalfPagingStatusBar() {
  for (const uint8_t mode : {CrossPointSettings::XTC_STATUS_BAR_TOP, CrossPointSettings::XTC_STATUS_BAR_BOTTOM}) {
    XtcReaderActivity activity;
    SETTINGS.xtcStatusBarMode = mode;
    activity.syncPageViewport(0, 1056, 2400, 1);
    if (activity.zoom.viewport.viewportHeight != 756 || activity.pageTurn(true) ||
        activity.zoom.viewport.offsetY != 378 || activity.pageTurn(true) || activity.zoom.viewport.offsetY != 444) {
      SETTINGS.xtcStatusBarMode = CrossPointSettings::XTC_STATUS_BAR_HIDE;
      return fail("Normal panning must use half the status-bar-adjusted viewport");
    }
    SETTINGS.xtcStatusBarMode = CrossPointSettings::XTC_STATUS_BAR_HIDE;
  }
  return 0;
}

#if XTC_ZOOM_SUPPORTED
int checkRotationHalfViewportPaging() {
  XtcReaderActivity activity;
  activity.xtc->pageGeometry = {{792, 1056, 1}, {792, 1056, 1}};
  activity.setViewModeLocked(xtczoom::Mode::Rotation);
  if (!rotationPanEventForTest(activity, true).consumed || activity.zoom.viewport.offsetY != 264 ||
      !rotationPanEventForTest(activity, true).consumed || activity.zoom.viewport.offsetY != 528 ||
      activity.currentPage.load() != 0) {
    return fail("Rotation must pan half a viewport and reach the bottom before turning");
  }
  if (!rotationPanEventForTest(activity, true).consumed || activity.currentPage.load() != 1) {
    return fail("Rotation must turn only on the next press at the bottom");
  }
  if (!rotationPanEventForTest(activity, false).consumed || activity.currentPage.load() != 0 ||
      activity.zoom.viewport.offsetY != 528) {
    return fail("Rotation backward page entry must start at the previous page bottom");
  }
  if (!rotationPanEventForTest(activity, false).consumed || activity.zoom.viewport.offsetY != 264) {
    return fail("Rotation reverse movement must use the half-screen anchor");
  }
  return 0;
}
#endif

int checkSmallOverflowFit() {
  struct Case {
    uint16_t height;
    uint32_t scaledWidth;
    uint32_t scaledHeight;
  };
  const Case cases[] = {{1584, 528, 792}, {1586, 528, 792}, {1604, 522, 792}, {1606, 528, 803}};
  for (const auto& test : cases) {
    XtcReaderActivity activity;
    activity.currentPage = 1;
    activity.syncPageViewport(1, 1056, test.height, 1);
    const auto& viewport = activity.zoom.viewport;
    if (viewport.scaledWidth != test.scaledWidth || viewport.scaledHeight != test.scaledHeight ||
        viewport.offsetX != (static_cast<int64_t>(test.scaledWidth) - 528) / 2) {
      return fail("Normal fit did not honor the 10-pixel overflow threshold and centering");
    }
    if (test.height == 1586 || test.height == 1604) {
      uint16_t sourceX = 0;
      uint16_t sourceY = 0;
      if (!xtczoom::mapPixel(viewport, static_cast<int32_t>(-viewport.offsetX), 791, sourceX, sourceY) ||
          sourceY >= test.height) {
        return fail("Small-overflow fit did not show the bottom inside the centered page");
      }
      if (!activity.pageTurn(true) || activity.currentPage.load() != 2) {
        return fail("Small overflow must turn the page without a tiny forward pan");
      }
      XtcReaderActivity backwards;
      backwards.currentPage = 1;
      backwards.syncPageViewport(1, 1056, test.height, 1);
      if (!backwards.pageTurn(false) || backwards.currentPage.load() != 0) {
        return fail("Small overflow must turn the page without a tiny backward pan");
      }
    }
  }
  XtcReaderActivity tall;
  tall.syncPageViewport(0, 1056, 3170, 1);
  if (tall.pageTurn(true) || tall.zoom.viewport.offsetY != 396 ||
      tall.pageTurn(true) || tall.zoom.viewport.offsetY != 792 ||
      tall.pageTurn(true) || tall.zoom.viewport.offsetY != 793) {
    return fail("A longer page must retain its final small pan");
  }
  XtcReaderActivity status;
  SETTINGS.xtcStatusBarMode = CrossPointSettings::XTC_STATUS_BAR_TOP;
  status.syncPageViewport(0, 1056, 1532, 1);
  SETTINGS.xtcStatusBarMode = CrossPointSettings::XTC_STATUS_BAR_HIDE;
  if (status.zoom.viewport.originY != 36 || status.zoom.viewport.scaledHeight != 756 ||
      status.zoom.viewport.viewportHeight != 756) {
    return fail("Small-overflow fit must use the status-bar viewport height");
  }
  for (const uint8_t bitDepth : {uint8_t{1}, uint8_t{2}}) {
    XtcReaderActivity image;
    image.renderer.width = 10;
    image.renderer.height = 10;
    image.syncPageViewport(0, 20, 40, bitDepth);
    const std::vector<uint8_t> data(xtcpage::bufferBytes(20, 40, bitDepth), bitDepth == 1 ? 0 : 0xFF);
    const auto pass = bitDepth == 1 ? xtcpage::RenderPass::Mono : xtcpage::RenderPass::GrayscaleBase;
    if (!image.renderCurrentPassForTest(data.data(), data.size(), 20, 40, bitDepth, pass) ||
        image.renderer.drawnPixels.size() != 50u) {
      return fail("Small-overflow fit must render the entire mono or grayscale viewport");
    }
    for (const auto& pixel : image.renderer.drawnPixels) {
      if (pixel.x < 2 || pixel.x >= 7 || pixel.y >= 10) {
        return fail("Small-overflow fit did not center the image within the viewport");
      }
    }
  }
#if XTC_ZOOM_SUPPORTED
  XtcReaderActivity rotated;
  rotated.zoom.mode = xtczoom::Mode::Rotation;
  rotated.syncPageViewport(0, 1056, 1604, 1);
  if (rotated.zoom.viewport.scaledWidth != 528 || rotated.zoom.viewport.scaledHeight != 802) {
    return fail("Rotation must retain width fitting without the Normal-mode threshold");
  }
#endif
  return 0;
}

int checkNormalFitWidthSampling() {
  XtcReaderActivity activity;
  activity.renderer.width = 4;
  activity.renderer.height = 3;
  activity.syncPageViewport(0, 8, 32, 1);
  const std::vector<uint8_t> packed(32, 0xFD);
  if (!activity.renderCurrentPassForTest(packed.data(), packed.size(), 8, 32, 1, xtcpage::RenderPass::Mono) ||
      activity.renderer.drawnPixels.size() != 3u) {
    return fail("Fit-width must sample the right side of an oversized page");
  }
  for (const auto& pixel : activity.renderer.drawnPixels) {
    if (pixel.x != 3 || !pixel.black) return fail("Fit-width produced a wrong monochrome pixel");
  }

  activity.renderer.drawnPixels.clear();
  activity.syncPageViewport(1, 8, 32, 2);
  const std::vector<uint8_t> gray(64, 0xFF);
  if (!activity.renderCurrentPassForTest(gray.data(), gray.size(), 8, 32, 2, xtcpage::RenderPass::GrayscaleBase) ||
      activity.renderer.drawnPixels.size() != 12u) {
    return fail("Fit-width must cover the viewport for a two-bit page");
  }

  activity.renderer.drawnPixels.clear();
  activity.syncPageViewport(2, 4, 2, 1);
  const uint8_t narrow[] = {0x70, 0x70};
  if (!activity.renderCurrentPassForTest(narrow, sizeof(narrow), 4, 2, 1, xtcpage::RenderPass::Mono) ||
      activity.renderer.drawnPixels.size() != 2u || activity.renderer.drawnPixels[0].x != 0 ||
      activity.renderer.drawnPixels[0].y != 0) {
    return fail("Page that fits must keep its original placement");
  }
  activity.renderer.drawnPixels.clear();
  activity.syncPageViewport(3, 8, 2, 1);
  const uint8_t shortPage[] = {0, 0};
  if (!activity.renderCurrentPassForTest(shortPage, sizeof(shortPage), 8, 2, 1, xtcpage::RenderPass::Mono) ||
      activity.renderer.drawnPixels.size() != 4u || activity.renderer.drawnPixels[0].y != 1) {
    return fail("Wide but short page must be centered vertically after scaling");
  }
  return 0;
}

int checkNormalFitWidthStatusBar() {
  XtcReaderActivity activity;
  activity.renderer.width = 4;
  activity.renderer.height = 50;
  SETTINGS.xtcStatusBarMode = CrossPointSettings::XTC_STATUS_BAR_TOP;
  activity.syncPageViewport(0, 8, 80, 1);
  uint8_t packed[80] = {};
  const bool rendered = activity.renderCurrentPassForTest(packed, sizeof(packed), 8, 80, 1, xtcpage::RenderPass::Mono);
  const auto viewport = activity.zoom.viewport;
  SETTINGS.xtcStatusBarMode = CrossPointSettings::XTC_STATUS_BAR_HIDE;
  if (!rendered || viewport.originY != 36 || viewport.viewportHeight != 14 ||
      activity.renderer.drawnPixels.size() != 56u) {
    return fail("Fit-width must exclude the top status bar");
  }
  for (const auto& pixel : activity.renderer.drawnPixels) {
    if (pixel.y < 36 || pixel.y >= 50) return fail("Fit-width drew over the status bar");
  }
  activity.renderer.drawnPixels.clear();
  SETTINGS.xtcStatusBarMode = CrossPointSettings::XTC_STATUS_BAR_BOTTOM;
  activity.syncPageViewport(1, 8, 80, 1);
  const bool bottomRendered =
      activity.renderCurrentPassForTest(packed, sizeof(packed), 8, 80, 1, xtcpage::RenderPass::Mono);
  SETTINGS.xtcStatusBarMode = CrossPointSettings::XTC_STATUS_BAR_HIDE;
  if (!bottomRendered || activity.zoom.viewport.viewportHeight != 14 || activity.renderer.drawnPixels.size() != 56u) {
    return fail("Fit-width must exclude the bottom status bar");
  }
  for (const auto& pixel : activity.renderer.drawnPixels) {
    if (pixel.y >= 14) return fail("Fit-width drew over the bottom status bar");
  }
  return 0;
}

#if XTC_ZOOM_SUPPORTED
int checkZoomCoversFittedPages() {
  XtcReaderActivity activity;
  activity.xtc->pageWidth = 1056;
  activity.xtc->pageHeight = 1584;
  activity.syncPageViewport(0, 1056, 1584, 1);
  activity.setViewModeLocked(xtczoom::Mode::Zoom);
  auto& viewport = activity.zoom.viewport;
  if (viewport.scaledWidth != 1056 || viewport.scaledHeight != 1584 ||
      viewport.offsetX != 0 || viewport.offsetY != 0) {
    return fail("Zoom must double the fitted page, not the original oversized image");
  }
  if (!xtczoom::pan(viewport, xtczoom::PanDirection::Right) || viewport.offsetX != 264 ||
      !xtczoom::pan(viewport, xtczoom::PanDirection::Down) || viewport.offsetY != 396) {
    return fail("Fitted page must have a reachable middle view");
  }
  uint16_t x = 0;
  uint16_t y = 0;
  if (!xtczoom::mapPixel(viewport, 264, 396, x, y) || x != 528 || y != 792) {
    return fail("Zoom views must include the middle of the source page");
  }
  const size_t rowBytes = (1056 + 7) / 8;
  std::vector<uint8_t> mono(rowBytes * 1584, 0xFF);
  mono[792 * rowBytes + 528 / 8] &= 0x7F;
  if (!activity.renderCurrentPassForTest(mono.data(), mono.size(), 1056, 1584, 1, xtcpage::RenderPass::Mono) ||
      activity.renderer.drawnPixels.size() != 1u || activity.renderer.drawnPixels[0].x != 264 ||
      activity.renderer.drawnPixels[0].y != 396) {
    return fail("Zoom must render the source-center monochrome pixel in the middle view");
  }
  activity.renderer.drawnPixels.clear();
  const size_t columnBytes = (1584 + 7) / 8;
  const size_t planeBytes = 1056 * columnBytes;
  std::vector<uint8_t> gray(planeBytes * 2, 0);
  const size_t center = (1055 - 528) * columnBytes + 792 / 8;
  gray[center] = 0x80;
  gray[planeBytes + center] = 0x80;
  if (!activity.renderCurrentPassForTest(gray.data(), gray.size(), 1056, 1584, 2,
                                         xtcpage::RenderPass::GrayscaleBase) ||
      activity.renderer.drawnPixels.size() != 1u || activity.renderer.drawnPixels[0].x != 264 ||
      activity.renderer.drawnPixels[0].y != 396) {
    return fail("Zoom must render the source-center grayscale pixel in the middle view");
  }
  return 0;
}

int checkZoomTallPageCoverage() {
  XtcReaderActivity activity;
  activity.xtc->pageWidth = 1056;
  activity.xtc->pageHeight = 2400;
  activity.syncPageViewport(0, 1056, 2400, 1);
  activity.setViewModeLocked(xtczoom::Mode::Zoom);
  auto& viewport = activity.zoom.viewport;
  if (viewport.scaledWidth != 1056 || viewport.scaledHeight != 2400) {
    return fail("Zoom must use twice the fitted-width scale");
  }
  const int64_t offsets[] = {396, 792, 1188, 1584, 1608};
  for (const int64_t expected : offsets) {
    if (!xtczoom::pan(viewport, xtczoom::PanDirection::Down) || viewport.offsetY != expected ||
        viewport.offsetX != 0) {
      return fail("Tall Zoom page must visit each vertical window without gaps");
    }
  }
  if (!xtczoom::pan(viewport, xtczoom::PanDirection::Down) || viewport.offsetY != 0 || viewport.offsetX != 264) {
    return fail("Down at bottom must wrap to the other column");
  }
  if (!xtczoom::pan(viewport, xtczoom::PanDirection::Up) || viewport.offsetY != 1608 || viewport.offsetX != 0) {
    return fail("Up at top must wrap to the previous column's bottom");
  }
  for (const int64_t expected : {int64_t{1584}, int64_t{1188}, int64_t{792}, int64_t{396}, int64_t{0}}) {
    if (!xtczoom::pan(viewport, xtczoom::PanDirection::Up) || viewport.offsetY != expected) {
      return fail("Reverse vertical movement must return through the same windows");
    }
  }
  return 0;
}

int checkZoomFitThresholds() {
  struct Case {
    uint16_t height;
    uint32_t zoomedHeight;
  };
  for (const Case test : {Case{1584, 1584}, Case{1586, 1584}, Case{1604, 1584}, Case{1606, 1606}}) {
    XtcReaderActivity activity;
    activity.xtc->pageWidth = 1056;
    activity.xtc->pageHeight = test.height;
    activity.setViewModeLocked(xtczoom::Mode::Zoom);
    if (activity.zoom.viewport.scaledHeight != test.zoomedHeight || activity.zoom.viewport.scaledWidth > 1056) {
      return fail("Zoom must use twice the Normal-mode scale across the overflow threshold");
    }
  }
  XtcReaderActivity small;
  small.xtc->pageWidth = 200;
  small.xtc->pageHeight = 300;
  small.setViewModeLocked(xtczoom::Mode::Zoom);
  if (small.zoom.viewport.scaledWidth != 400 || small.zoom.viewport.scaledHeight != 600) {
    return fail("A smaller page must retain the existing 2x original scale");
  }
  return 0;
}

int checkNormalOversizedPageNavigation() {
  {
    XtcReaderActivity initial;
    initial.xtc->pageCount = 3;
    initial.xtc->pageGeometry = {{1056, 2400, 1}, {528, 792, 1}, {528, 792, 1}};
    if (initial.pageTurn(true) || initial.currentPage.load() != 0) {
      return fail("first forward press skipped the initial oversized page");
    }
    initial.syncPageViewport(0, 1056, 2400, 1);
    if (initial.pageTurn(true) || initial.currentPage.load() != 0 || initial.zoom.viewport.offsetY == 0) {
      return fail("first rendered oversized page did not pan");
    }
  }
  {
    XtcReaderActivity narrow;
    narrow.xtc->pageGeometry = {{528, 792, 1}, {528, 792, 1}};
    if (!narrow.pageTurn(true) || narrow.currentPage.load() != 1) {
      return fail("initial narrow page did not allow a forward turn");
    }
  }
  {
    XtcReaderActivity damaged;
    damaged.xtc->pageInfoFails = true;
    if (!damaged.pageTurn(true) || damaged.currentPage.load() != 1) {
      return fail("initial metadata failure trapped navigation");
    }
  }
  {
    XtcReaderActivity rapid;
    rapid.xtc->pageGeometry = {{528, 792, 1}, {1056, 2400, 1}, {528, 792, 1}};
    rapid.syncPageViewport(0, 528, 792, 1);
    if (!rapid.pageTurn(true) || rapid.currentPage.load() != 1) {
      return fail("test setup: rapid forward turn did not reach oversized page");
    }
    if (rapid.pageTurn(true) || rapid.currentPage.load() != 1) {
      return fail("second forward press skipped an unsynchronized oversized page");
    }
    rapid.syncPageViewport(1, 1056, 2400, 1);
    if (rapid.pageTurn(true) || rapid.currentPage.load() != 1 || rapid.zoom.viewport.offsetY == 0) {
      return fail("rendered oversized page did not pan on the next forward press");
    }
  }
  for (const bool forward : {false, true}) {
    XtcReaderActivity damaged;
    damaged.xtc->pageCount = 3;
    damaged.syncPageViewport(0, 528, 792, 1);
    if (!damaged.pageTurn(true)) return fail("test setup could not reach damaged page");
    damaged.xtc->pageInfoFails = true;
    damaged.renderBook();
    if (!damaged.pageTurn(forward) || damaged.currentPage.load() != (forward ? 2u : 0u)) {
      return fail("metadata failure prevented navigation away from a damaged page");
    }
  }

  XtcReaderActivity activity;
  activity.xtc->pageGeometry = {{1056, 2400, 1}, {1056, 2400, 1}};
  activity.syncPageViewport(0, 1056, 2400, 1);
  if (activity.pageTurn(true) || activity.currentPage.load() != 0 || activity.zoom.viewport.offsetY != 396) {
    return fail("First forward press must pan, not change the page");
  }
  if (activity.pageTurn(true) || activity.zoom.viewport.offsetY != 408 ||
      !activity.pageTurn(true) || activity.currentPage.load() != 1) {
    return fail("Forward press at bottom must open next page");
  }
  if (!activity.ensurePageViewportLocked() || activity.zoom.viewport.offsetY != 0) {
    return fail("Forward page entry must start at top");
  }
  if (!activity.pageTurn(false) || activity.currentPage.load() != 0) {
    return fail("Backward press at top must open previous page");
  }
  if (!activity.ensurePageViewportLocked() || activity.zoom.viewport.offsetY != 408) {
    return fail("Backward page entry must start at bottom");
  }
  if (activity.pageTurn(false) || activity.currentPage.load() != 0 || activity.zoom.viewport.offsetY != 396 ||
      activity.pageTurn(false) || activity.zoom.viewport.offsetY != 0) {
    return fail("Backward press must pan to top without changing the page");
  }
  return 0;
}

int checkNormalOversizedPageFitsWidth() {
  XtcReaderActivity activity;
  activity.renderer.width = 4;
  activity.renderer.height = 3;
  activity.syncPageViewport(0, 8, 32, 1);
  const uint8_t packed[32] = {};
  if (!activity.renderCurrentPassForTest(packed, sizeof(packed), 8, 32, 1, xtcpage::RenderPass::Mono)) {
    return fail("Normal oversized page rejected");
  }
  if (activity.zoom.viewport.scaledWidth != 4 || activity.zoom.viewport.scaledHeight != 16 ||
      activity.renderer.drawnPixels.size() != 12u) {
    return fail("Normal oversized page was not proportionally fitted to the viewport");
  }
  return 0;
}
#endif

int checkRotationRenderUsesViewportAndScreenOrigin() {
  XtcReaderActivity activity;
  activity.zoom.mode = xtczoom::Mode::Rotation;
  activity.zoom.viewport = xtczoom::fitWidth(3, 2, 6, 4);
  activity.zoom.viewport.originX = 5;
  activity.zoom.viewport.originY = 7;
  const uint8_t packed[] = {0xA0, 0x40};
  if (!activity.renderCurrentPassForTest(packed, sizeof(packed), 3, 2, 1, xtcpage::RenderPass::Mono)) {
    return fail("Rotation viewport pass rejected a valid packed page");
  }
  if (activity.renderer.drawnPixels.size() != 12u) {
    return fail("Rotation renderer bypassed fit-width viewport sampling");
  }
  for (const GfxRenderer::Pixel& pixel : activity.renderer.drawnPixels) {
    if (pixel.x < 5 || pixel.x >= 11 || pixel.y < 7 || pixel.y >= 11) {
      return fail("Rotation viewport pass did not route pixels through the renderer-space origin");
    }
    uint16_t sourceX = 0;
    uint16_t sourceY = 0;
    if (!xtczoom::mapPixel(activity.zoom.viewport, pixel.x - 5, pixel.y - 7, sourceX, sourceY) || !pixel.black) {
      return fail("Rotation emitted a non-source pixel or changed monochrome polarity");
    }
    uint8_t value = 0xFF;
    if (!xtcpage::packedPixelAt(packed, sizeof(packed), 3, 2, 1, sourceX, sourceY, value) || value != 0) {
      return fail("Rotation renderer emitted a coordinate that does not map to a black source pixel");
    }
  }
  return 0;
}

// A book with no progress.bin must persist its initial page once, even before a
// page turn. A later zoom-only redraw must not write again, and a failed write
// must stay pending so a later redraw retries it.
int checkInitialProgressPersisted() {
  {
    ProgressFile::reset();
    XtcReaderActivity activity;
    activity.xtc->pageCount = 10;
    activity.currentPage = 0;
    activity.loadProgress();

    activity.renderBook();
    if (ProgressFile::writeCount() != 1 || ProgressFile::lastWrittenPage() != 0) {
      std::cerr << "FAIL: a new book's first page was not persisted once (writes=" << ProgressFile::writeCount()
                << ", last=" << ProgressFile::lastWrittenPage() << ")\n";
      return 1;
    }

    // A zoom redraw of the same page must not add a progress write.
  activity.zoom.mode = xtczoom::Mode::Zoom;
    xtczoom::setPage(activity.zoom, 528, 792, 528, 792);
    activity.renderBook();
    if (ProgressFile::writeCount() != 1) {
      std::cerr << "FAIL: a zoom redraw rewrote initial progress (writes=" << ProgressFile::writeCount() << ")\n";
      return 1;
    }
  }

  {
    ProgressFile::reset();
    XtcReaderActivity activity;
    activity.xtc->pageCount = 10;
    activity.currentPage = 0;
    activity.loadProgress();

    ProgressFile::results = {false};
    activity.renderBook();
    if (ProgressFile::writeCount() != 1 || ProgressFile::lastWrittenPage() != 0 ||
        activity.pendingProgressPage.load() != 0) {
      std::cerr << "FAIL: a failed initial progress write was dropped instead of staying pending (writes="
                << ProgressFile::writeCount() << ", pending=" << activity.pendingProgressPage.load() << ")\n";
      return 1;
    }

    ProgressFile::results = {true};
    activity.renderBook();
    if (ProgressFile::writeCount() != 2 || ProgressFile::lastWrittenPage() != 0 ||
        activity.pendingProgressPage.load() != UINT32_MAX) {
      std::cerr << "FAIL: the redraw did not retry and clear the failed initial progress write (writes="
                << ProgressFile::writeCount() << ", pending=" << activity.pendingProgressPage.load() << ")\n";
      return 1;
    }

  activity.zoom.mode = xtczoom::Mode::Zoom;
    xtczoom::setPage(activity.zoom, 528, 792, 528, 792);
    activity.renderBook();
    if (ProgressFile::writeCount() != 2) {
      std::cerr << "FAIL: a zoom redraw after the retry wrote progress again (writes=" << ProgressFile::writeCount()
                << ")\n";
      return 1;
    }
  }
  return 0;
}

int checkChapterSelectionReturn(bool cancelled) {
  XtcReaderActivity activity;
  activity.xtc->pageCount = 20;
  activity.currentPage = 5;
  gProgressBp = 500;
  gMillis = 0;
  gEpoch = 100;
  {
    RenderLock lock;
    activity.completeSessionRenderForTest();
  }

  // Ten seconds of reading, then the chapter menu opens.
  gMillis = 10000;
  gEpoch = 110;
  activity.openChapterSelection();
  if (!activity.resultHandler) {
    return fail("chapter selection did not open for the dwell check");
  }

  // Forty seconds in the menu, then return to the same page (or cancel).
  gMillis = 50000;
  gEpoch = 150;
  ActivityResult result;
  result.isCancelled = cancelled;
  if (!cancelled) {
    result.data = PageResult{5};
  }
  activity.resultHandler(result);
  {
    RenderLock lock;
    activity.completeSessionRenderForTest();
  }

  // Ten more seconds of reading, then a real page turn.
  gMillis = 60000;
  gEpoch = 160;
  gProgressBp = 600;
  if (!activity.pageTurn(true) || activity.currentPage.load() != 6) {
    return fail("page turn after chapter selection did not reach page 6");
  }
  {
    RenderLock lock;
    activity.completeSessionRenderForTest();
  }

  // The ten seconds before the menu were uncommitted, so the return restarts
  // the dwell; only the ten seconds after it count. Menu time is excluded.
  if (activity.session().durationSeconds() != 10u) {
    std::cerr << "FAIL: " << (cancelled ? "cancelled" : "same-page")
              << " chapter selection counted uncommitted or menu time (duration="
              << activity.session().durationSeconds() << ")\n";
    return 1;
  }
  if (activity.session().startTime() != 150 || activity.session().startProgressBp() != 500 ||
      activity.session().endProgressBp() != 600) {
    return fail("chapter selection did not restart at the trusted menu-close epoch");
  }
  return 0;
}

int checkChapterSelectionSamePageDwell() {
  if (checkChapterSelectionReturn(false) != 0) return 1;
  if (checkChapterSelectionReturn(true) != 0) return 1;
  return 0;
}

// --- Final follow-up review regressions. ---

// A side page key held past the Back home/skip threshold leaves the SDK's shared
// hold timer on that key. A brief Back pressed afterwards must use its own local
// age: it cannot leave the book, and its release is a zoom pan. A later side
// click must still turn exactly one page.
int checkSideHoldBriefBack() {
  XtcReaderActivity activity;
  prepareZoomActivity(activity);
  activity.xtc->pageCount = 100;
  SETTINGS.longPressButtonBehavior = CrossPointSettings::CHAPTER_SKIP;

  auto& input = activity.mappedInput;
  const auto sideIndex = static_cast<size_t>(MappedInputManager::Button::PageForward);
  const auto backIndex = static_cast<size_t>(MappedInputManager::Button::Back);

  gMillis = 0;
  gEpoch = 100;
  input.heldByButton[sideIndex] = true;
  input.heldMs = 0;
  input.heldMsByButton[sideIndex] = 0;

  // The side key has been physically down past both thresholds. The shared SDK
  // timer still belongs to that side press.
  gMillis = 1100;
  gEpoch = 101;
  input.heldMs = 1100;
  input.heldMsByButton[sideIndex] = 1100;

  input.pressButton = MappedInputManager::Button::Back;
  input.pressEdge = true;
  input.heldByButton[backIndex] = true;
  input.heldMsByButton[backIndex] = 0;
  activity.loop();
  input.pressEdge = false;

  if (activity.zoom.mode != xtczoom::Mode::Zoom) {
    return fail("brief Back pressed while a side key was held exited zoom");
  }
  if (activity.goHomeCount != 0 || activity.activityManager.fileBrowserCalls != 0) {
    return fail("brief Back inherited the held side key's shared age and left the book");
  }

  // The brief Back release belongs to zoom and pans instead of exiting.
  // Pre-position at the right edge so the leftward pan has travel.
  activity.syncPageViewport(activity.currentPage.load(), 528, 792, 1);
  xtczoom::pan(activity.zoom.viewport, xtczoom::PanDirection::Right);
  gMillis = 1150;
  input.heldMs = 1150;
  input.releaseButton = MappedInputManager::Button::Back;
  input.releaseEdge = true;
  input.heldByButton[backIndex] = false;
  input.heldMsByButton[backIndex] = 50;
  const int64_t offsetX = activity.zoom.viewport.offsetX;
  activity.loop();
  input.releaseEdge = false;

  if (activity.zoom.mode != xtczoom::Mode::Zoom) {
    return fail("brief Back release while a side key was held exited zoom instead of panning");
  }
  if (activity.zoom.viewport.offsetX == offsetX) {
    return fail("brief Back release while a side key was held did not pan");
  }
  if (activity.goHomeCount != 0 || activity.activityManager.fileBrowserCalls != 0) {
    return fail("brief Back release while a side key was held left the book");
  }

  // End the long side gesture normally (chapter skip is its own behavior).
  input.releaseButton = MappedInputManager::Button::PageForward;
  input.releaseEdge = true;
  input.heldByButton[sideIndex] = false;
  input.heldMs = 1150;
  activity.loop();
  input.releaseEdge = false;
  // The real input manager clears the long-press latch after the physical
  // release; this fixture does not run its update() loop.
  input.longFired[sideIndex] = false;
  input.zoomReleaseButtons &= static_cast<uint16_t>(~(1u << sideIndex));

  // A fresh brief side click must still be an independent one-page turn while
  // zoom remains active.
  const uint32_t pageBefore = activity.currentPage.load();
  input.pressButton = MappedInputManager::Button::PageForward;
  input.pressEdge = true;
  input.heldByButton[sideIndex] = true;
  input.heldMs = 0;
  input.heldMsByButton[sideIndex] = 0;
  activity.loop();
  input.pressEdge = false;

  gMillis += 50;
  input.releaseButton = MappedInputManager::Button::PageForward;
  input.releaseEdge = true;
  input.heldByButton[sideIndex] = false;
  input.heldMs = 50;
  input.heldMsByButton[sideIndex] = 50;
  activity.loop();
  input.releaseEdge = false;

  if (activity.currentPage.load() != pageBefore + 1) {
    std::cerr << "FAIL: independent side click after a held side key changed "
              << (activity.currentPage.load() - pageBefore) << " pages instead of one\n";
    return 1;
  }
  if (activity.zoom.mode != xtczoom::Mode::Zoom) {
    return fail("independent side click ended zoom");
  }
  return 0;
}

// With zoom active, a front key is owned for panning. A brief side press while
// that front key is already past the chapter-skip threshold must turn one page,
// not inherit the front key's shared SDK age and skip ten.
int checkSideClickWhileBackHeld() {
  XtcReaderActivity activity;
  prepareZoomActivity(activity);
  activity.xtc->pageCount = 100;
  SETTINGS.longPressButtonBehavior = CrossPointSettings::CHAPTER_SKIP;
  auto& input = activity.mappedInput;
  const auto backIndex = static_cast<size_t>(MappedInputManager::Button::Back);
  const auto sideIndex = static_cast<size_t>(MappedInputManager::Button::PageForward);
  gMillis = 0;
  input.pressButton = MappedInputManager::Button::Back;
  input.pressEdge = true;
  input.heldByButton[backIndex] = true;
  activity.loop();
  input.pressEdge = false;
  gMillis = 100;
  input.pressButton = MappedInputManager::Button::PageForward;
  input.pressEdge = true;
  input.heldByButton[sideIndex] = true;
  input.heldMsByButton[sideIndex] = 0;
  activity.loop();
  input.pressEdge = false;
  gMillis = 150;
  input.releaseButton = MappedInputManager::Button::PageForward;
  input.releaseEdge = true;
  input.heldByButton[sideIndex] = false;
  input.heldMsByButton[sideIndex] = 50;
  activity.loop();
  input.releaseEdge = false;
  if (activity.currentPage.load() != 6) return fail("side click was lost while Back was held");
  if (activity.zoom.mode != xtczoom::Mode::Zoom || activity.goHomeCount || activity.activityManager.fileBrowserCalls)
    return fail("held Back leaked into normal navigation");
  return 0;
}

int checkBriefSidePressAfterHeldFront() {
  XtcReaderActivity activity;
  prepareZoomActivity(activity);
  activity.xtc->pageCount = 100;
  SETTINGS.longPressButtonBehavior = CrossPointSettings::CHAPTER_SKIP;

  auto& input = activity.mappedInput;
  const auto frontIndex = static_cast<size_t>(MappedInputManager::Button::Left);
  const auto sideIndex = static_cast<size_t>(MappedInputManager::Button::PageForward);

  gMillis = 0;
  gEpoch = 100;
  ownFrontPress(activity, MappedInputManager::Button::Left);
  if (activity.zoom.mode != xtczoom::Mode::Zoom || (activity.frontPressOwnedMask & activity.kFrontLeftOwned) == 0) {
    return fail("test setup: front press did not leave zoom owning the front");
  }

  // The front has now been held past the chapter-skip threshold.
  gMillis = 750;
  gEpoch = 100;
  input.heldMs = 750;
  input.heldMsByButton[frontIndex] = 750;

  // A brief side press arrives while the front remains down.
  input.pressButton = MappedInputManager::Button::PageForward;
  input.pressEdge = true;
  input.heldByButton[sideIndex] = true;
  input.heldMsByButton[sideIndex] = 0;
  activity.loop();
  input.pressEdge = false;

  gMillis += 50;
  input.releaseButton = MappedInputManager::Button::PageForward;
  input.releaseEdge = true;
  input.heldByButton[sideIndex] = false;
  input.heldMs = 800;
  input.heldMsByButton[sideIndex] = 50;
  activity.loop();
  input.releaseEdge = false;

  if (activity.zoom.mode != xtczoom::Mode::Zoom) {
    return fail("brief side press while a front key was held ended zoom");
  }
  if (activity.currentPage.load() != 6) {
    std::cerr << "FAIL: brief side press while a front key was held used the shared age and changed the page to "
              << activity.currentPage.load() << " instead of one page\n";
    return 1;
  }

  // Releasing the held front ends its owned pan without turning a page.
  input.releaseButton = MappedInputManager::Button::Left;
  input.releaseEdge = true;
  input.heldByButton[frontIndex] = false;
  input.heldMs = 800;
  activity.loop();
  input.releaseEdge = false;

  if (activity.currentPage.load() != 6) {
    return fail("front release after a brief side turn leaked into page navigation");
  }
  return 0;
}

// A side long press arms a suppressed release. Its release frame also carries
// a Confirm press edge. The owned side release must stay hidden, while Confirm
// is observed with its own age and must not enter zoom; the short Confirm still
// belongs to chapters.
int checkMissedConfirmAfterSuppressedFrame() {
  XtcReaderActivity activity;
  activity.xtc->pageCount = 100;
  activity.currentPage = 5;
  activity.syncPageViewport(5, 528, 792, 1);
  SETTINGS.longPressButtonBehavior = CrossPointSettings::CHAPTER_SKIP;

  auto& input = activity.mappedInput;
  const auto sideIndex = static_cast<size_t>(MappedInputManager::Button::PageForward);
  const auto confirmIndex = static_cast<size_t>(MappedInputManager::Button::Confirm);

  // Arm the same one-shot the real wasLongPressed() arms for the side key.
  gMillis = 0;
  input.heldByButton[sideIndex] = true;
  input.heldMs = ReaderUtils::SKIP_HOLD_MS;
  input.heldMsByButton[sideIndex] = ReaderUtils::SKIP_HOLD_MS;
  if (!input.wasLongPressedByButtonAge(MappedInputManager::Button::PageForward, ReaderUtils::SKIP_HOLD_MS)) {
    return fail("test setup: side long press did not arm a suppressed release");
  }

  // The same input sample releases the side key and presses Confirm. The shared
  // SDK timer does not restart because a button was already down.
  gMillis = ReaderUtils::SKIP_HOLD_MS + 50;
  input.heldByButton[sideIndex] = false;
  input.releaseEdgeByButton[sideIndex] = true;
  input.heldByButton[confirmIndex] = true;
  input.pressEdgeByButton[confirmIndex] = true;
  input.heldMsByButton[confirmIndex] = 0;
  input.heldMs = ReaderUtils::SKIP_HOLD_MS + 50;

  // Zoom ownership hides the side release without arming the legacy frame drop.
  if (activityManagerFrame(activity)) {
    return fail("manager dropped the owned-release frame");
  }
  if (activity.currentPage.load() != 5) {
    return fail("owned side release changed the page");
  }
  if (activity.zoom.mode == xtczoom::Mode::Zoom) {
    return fail("Confirm press in the owned-release frame entered zoom");
  }
  input.releaseEdgeByButton[sideIndex] = false;
  input.pressEdgeByButton[confirmIndex] = false;
  gMillis = ReaderUtils::SKIP_HOLD_MS + 100;
  input.heldMs = ReaderUtils::SKIP_HOLD_MS + 100;

  activity.loop();
  if (activity.zoom.mode == xtczoom::Mode::Zoom) {
    return fail("missed Confirm press inherited the held side key's shared age and entered zoom");
  }
  if (input.consumeSuppressedRelease()) {
    return fail("missed Confirm press armed a suppressed release from the side key's shared age");
  }

  // The physically brief Confirm release must still open chapter selection.
  gMillis += 50;
  input.heldByButton[confirmIndex] = false;
  input.releaseEdgeByButton[confirmIndex] = true;
  input.heldMs = ReaderUtils::SKIP_HOLD_MS + 150;
  if (activityManagerFrame(activity)) {
    return fail("brief missed Confirm release was suppressed instead of reaching chapter selection");
  }
  input.releaseEdgeByButton[confirmIndex] = false;

  if (activity.zoom.mode == xtczoom::Mode::Zoom) {
    return fail("brief missed Confirm release entered zoom");
  }
  if (!activity.resultHandler) {
    return fail("brief Confirm whose press edge was missed did not open chapter selection");
  }
  return 0;
}

// A front press owned by zoom survives the long exit. Its release is cleaned up
// in the reader; an independent side release in that same frame must still page.
int checkSideEdgeWithCleanupSurvives() {
  {
    XtcReaderActivity activity;
    prepareZoomActivity(activity);
    ownFrontPress(activity, MappedInputManager::Button::Left);
    primeLongZoomButton(activity, MappedInputManager::Button::Confirm);
    if (!activity.handleZoomInput() || activity.zoom.mode != xtczoom::Mode::Normal) {
      return fail("test setup: Confirm did not exit Zoom");
    }
    auto& input = activity.mappedInput;
    const auto confirm = static_cast<size_t>(MappedInputManager::Button::Confirm);
    const auto back = static_cast<size_t>(MappedInputManager::Button::Back);
    const auto front = static_cast<size_t>(MappedInputManager::Button::Left);
    input.heldByButton[confirm] = false;
    input.releaseEdgeByButton[confirm] = true;
    activityManagerFrame(activity);
    input.releaseEdgeByButton[confirm] = false;
    input.zoomReleaseButtons &= static_cast<uint16_t>(~(1u << confirm));
    input.pressEdgeByButton[back] = true;
    input.heldByButton[back] = true;
    input.heldMs = 0;
    activityManagerFrame(activity);
    input.pressEdgeByButton[back] = false;
    input.heldByButton[back] = false;
    input.heldByButton[front] = false;
    input.releaseEdgeByButton[back] = true;
    input.releaseEdgeByButton[front] = true;
    input.heldMs = 50;
    if (activityManagerFrame(activity)) return fail("manager dropped the simultaneous release frame");
    if (activity.goHomeCount + activity.activityManager.fileBrowserCalls != 1) {
      return fail("fresh Back release was lost during owned front cleanup");
    }
  }
  XtcReaderActivity activity;
  prepareZoomActivity(activity);
  activity.xtc->pageCount = 20;
  SETTINGS.longPressButtonBehavior = CrossPointSettings::CHAPTER_SKIP;

  ownFrontPress(activity, MappedInputManager::Button::Left);
  longBackExit(activity);
  if (activity.zoom.mode == xtczoom::Mode::Zoom) {
    return fail("test setup: long Back did not exit zoom");
  }

  auto& input = activity.mappedInput;
  const auto frontIndex = static_cast<size_t>(MappedInputManager::Button::Left);
  const auto sideIndex = static_cast<size_t>(MappedInputManager::Button::PageForward);

  input.releaseEdgeByButton[frontIndex] = true;
  input.heldByButton[frontIndex] = false;
  input.releaseEdgeByButton[sideIndex] = true;
  input.heldByButton[sideIndex] = false;
  input.heldMs = 50;
  activity.loop();
  input.releaseEdgeByButton[frontIndex] = false;
  input.releaseEdgeByButton[sideIndex] = false;

  if (activity.currentPage.load() != 6) {
    std::cerr << "FAIL: owned-front cleanup consumed the simultaneous side page turn (page="
              << activity.currentPage.load() << ")\n";
    return 1;
  }
  return 0;
}

// A long Back exits zoom and arms the owned Back release. The side release in
// that same frame is independent input and must still page.
int checkSideEdgeWithSuppressedRelease() {
  XtcReaderActivity activity;
  prepareZoomActivity(activity);
  activity.xtc->pageCount = 20;
  SETTINGS.longPressButtonBehavior = CrossPointSettings::CHAPTER_SKIP;

  longBackExit(activity);
  if (activity.zoom.mode == xtczoom::Mode::Zoom) {
    return fail("test setup: long Back did not exit zoom");
  }

  auto& input = activity.mappedInput;
  const auto backIndex = static_cast<size_t>(MappedInputManager::Button::Back);
  const auto sideIndex = static_cast<size_t>(MappedInputManager::Button::PageForward);

  input.releaseEdgeByButton[backIndex] = true;
  input.releaseEdgeByButton[sideIndex] = true;
  input.heldByButton[sideIndex] = false;
  input.heldMs = 50;
  activityManagerFrame(activity);
  input.releaseEdgeByButton[backIndex] = false;
  input.releaseEdgeByButton[sideIndex] = false;

  if (activity.currentPage.load() != 6) {
    std::cerr << "FAIL: side page turn simultaneous with a suppressed zoom-owned release was lost (page="
              << activity.currentPage.load() << ")\n";
    return 1;
  }
  return 0;
}

// A same-page chapter-selection return restarts the uncommitted dwell at the
// menu close. A completed turn before the menu keeps its already committed
// session totals, while the interval from the last render to the menu and the
// menu itself are not counted. With no earlier committed turn, the new interval
// starts at the trusted menu-close epoch.
int checkChapterSelectionTrustedEnd() {
  // A) A completed turn before the menu contributes 10s. Five uncommitted
  // seconds before the menu and the 55s menu are discarded by the return; the
  // 10s after it extends the compact session to 20s (100-120).
  {
    XtcReaderActivity activity;
    activity.xtc->pageCount = 20;
    activity.currentPage = 5;
    gProgressBp = 500;
    gMillis = 0;
    gEpoch = 100;
    {
      RenderLock lock;
      activity.completeSessionRenderForTest();
    }

    // Commit page 5's dwell with a completed forward render to page 6.
    gMillis = 10000;
    gEpoch = 110;
    gProgressBp = 600;
    if (!activity.pageTurn(true) || activity.currentPage.load() != 6) {
      return fail("test setup: committed forward turn did not reach page 6");
    }
    {
      RenderLock lock;
      activity.completeSessionRenderForTest();
    }

    // Five uncommitted seconds pass on page 6 before the menu opens.
    gMillis = 15000;
    gEpoch = 115;
    activity.openChapterSelection();
    if (!activity.resultHandler) {
      return fail("chapter selection did not open for the committed-dwell check");
    }

    gMillis = 70000;
    gEpoch = 170;
    ActivityResult result;
    result.data = PageResult{6};
    activity.resultHandler(result);
    {
      RenderLock lock;
      activity.completeSessionRenderForTest();
    }

    // Ten seconds of reading after the return, then a real forward turn.
    gMillis = 80000;
    gEpoch = 180;
    gProgressBp = 700;
    if (!activity.pageTurn(true) || activity.currentPage.load() != 7) {
      return fail("test setup: forward turn after the committed-dwell menu did not reach page 7");
    }
    {
      RenderLock lock;
      activity.completeSessionRenderForTest();
    }

    if (activity.session().durationSeconds() != 20u) {
      std::cerr << "FAIL: committed dwell plus the post-menu interval is "
                << activity.session().durationSeconds() << "s instead of 20s\n";
      return 1;
    }
    if (activity.session().startTime() != 100) {
      std::cerr << "FAIL: committed chapter-return session lost its trusted start 100 (start="
                << activity.session().startTime() << ")\n";
      return 1;
    }
    if (activity.session().endTime() != 120) {
      std::cerr << "FAIL: committed chapter-return session did not keep the compact start_time+duration end 120 (end="
                << activity.session().endTime() << ")\n";
      return 1;
    }
  }

  // B) No earlier committed turn: ten uncommitted seconds before the menu are
  // discarded, and the next interval starts at the trusted menu-close epoch.
  {
    XtcReaderActivity activity;
    activity.xtc->pageCount = 20;
    activity.currentPage = 5;
    gProgressBp = 500;
    gMillis = 0;
    gEpoch = 100;
    {
      RenderLock lock;
      activity.completeSessionRenderForTest();
    }

    // Ten uncommitted seconds before the menu.
    gMillis = 10000;
    gEpoch = 110;
    activity.openChapterSelection();
    if (!activity.resultHandler) {
      return fail("chapter selection did not open for the uncommitted-dwell check");
    }

    // The menu runs from 110 to 150; the reader returns to the same page.
    gMillis = 50000;
    gEpoch = 150;
    ActivityResult result;
    result.data = PageResult{5};
    activity.resultHandler(result);
    {
      RenderLock lock;
      activity.completeSessionRenderForTest();
    }

    // Ten seconds after the return, then a real forward turn at 160.
    gMillis = 60000;
    gEpoch = 160;
    gProgressBp = 600;
    if (!activity.pageTurn(true) || activity.currentPage.load() != 6) {
      return fail("test setup: forward turn after the uncommitted-dwell menu did not reach page 6");
    }
    {
      RenderLock lock;
      activity.completeSessionRenderForTest();
    }

    if (activity.session().durationSeconds() != 10u) {
      std::cerr << "FAIL: uncommitted chapter-return session counted "
                << activity.session().durationSeconds() << "s instead of the 10s after the menu\n";
      return 1;
    }
    if (activity.session().startTime() != 150) {
      std::cerr << "FAIL: uncommitted chapter-return session started at "
                << activity.session().startTime() << " instead of the trusted menu-close epoch 150\n";
      return 1;
    }
    if (activity.session().endTime() != 160) {
      std::cerr << "FAIL: uncommitted chapter-return session ended at "
                << activity.session().endTime() << " instead of the trusted reading end 160\n";
      return 1;
    }
  }
  return 0;
}

// A local forward turn is pending when chapter selection jumps to another page
// before that turn renders. The jump supersedes the turn; it must be cancelled
// so its pre-render interval and the menu dwell are not counted.
int checkChapterJumpCancelsPendingTurn() {
  XtcReaderActivity activity;
  activity.xtc->pageCount = 100;
  activity.currentPage = 5;
  gProgressBp = 500;
  gMillis = 0;
  gEpoch = 100;
  {
    RenderLock lock;
    activity.completeSessionRenderForTest();
  }

  // Record a forward turn but do not render it.
  gMillis = 10000;
  gEpoch = 110;
  if (!activity.pageTurn(true) || activity.currentPage.load() != 6) {
    return fail("test setup: pending forward turn did not reach page 6");
  }

  activity.openChapterSelection();
  if (!activity.resultHandler) {
    return fail("test setup: chapter selection did not open");
  }

  // Chapter selection jumps to page 20 after 40 seconds in the menu.
  gMillis = 50000;
  gEpoch = 150;
  ActivityResult result;
  result.data = PageResult{20};
  activity.resultHandler(result);
  if (activity.currentPage.load() != 20) {
    return fail("test setup: chapter jump did not reach page 20");
  }

  // Render the chapter target. The cancelled turn must not contribute the
  // pending pre-render interval or menu dwell.
  gMillis = 50000;
  gEpoch = 150;
  {
    RenderLock lock;
    activity.completeSessionRenderForTest();
  }

  // Ten seconds of reading on the chapter target, then a real forward turn.
  gMillis = 60000;
  gEpoch = 160;
  gProgressBp = 600;
  if (!activity.pageTurn(true) || activity.currentPage.load() != 21) {
    return fail("test setup: forward turn after the chapter jump did not reach page 21");
  }
  {
    RenderLock lock;
    activity.completeSessionRenderForTest();
  }

  if (activity.session().durationSeconds() != 10u) {
    std::cerr << "FAIL: chapter jump before render counted the cancelled turn or menu dwell (duration="
              << activity.session().durationSeconds() << "s)\n";
    return 1;
  }
  if (activity.session().startTime() != 150) {
    std::cerr << "FAIL: chapter jump before render did not re-anchor the trusted session start (start="
              << activity.session().startTime() << ")\n";
    return 1;
  }
  return 0;
}

int checkUnownedFrontReleaseNoLock() {
  const MappedInputManager::Button fronts[] = {MappedInputManager::Button::Left,
                                               MappedInputManager::Button::Right};
  const uint32_t expectedPages[] = {4, 6};

  for (size_t i = 0; i < 2; ++i) {
    XtcReaderActivity activity;
    activity.xtc->pageCount = 20;
    activity.currentPage = 5;  // zoom inactive, no front ownership
    SETTINGS.longPressButtonBehavior = CrossPointSettings::CHAPTER_SKIP;

    auto& input = activity.mappedInput;
    const auto frontIndex = static_cast<size_t>(fronts[i]);
    input.releaseEdgeByButton[frontIndex] = true;
    input.heldByButton[frontIndex] = false;

    {
      HeldLock held;
      held.waitReady();
      RenderLock::blockingAttempts.store(0);

      std::atomic<bool> done{false};
      bool consumed = true;
      std::thread caller([&] {
        consumed = activity.handleZoomInput();
        done.store(true);
      });
      const bool returned = waitBriefly(done);
      const int blockingAttemptsWhileHeld = RenderLock::blockingAttempts.load();
      held.finish();
      caller.join();

      if (!returned) {
        std::cerr << "FAIL: unowned front " << static_cast<int>(fronts[i])
                  << " release waited for the render lock in normal mode\n";
        return 1;
      }
      if (blockingAttemptsWhileHeld != 0) {
        std::cerr << "FAIL: unowned front " << static_cast<int>(fronts[i])
                  << " release attempted a blocking RenderLock\n";
        return 1;
      }
      if (consumed) {
        std::cerr << "FAIL: unowned front " << static_cast<int>(fronts[i])
                  << " release was consumed by inactive zoom\n";
        return 1;
      }
      if (activity.currentPage.load() != 5) {
        std::cerr << "FAIL: unowned front " << static_cast<int>(fronts[i])
                  << " release changed the page before shared input ran\n";
        return 1;
      }
    }

    // The same edge must still be available to the shared reader.
    activity.loop();
    input.releaseEdgeByButton[frontIndex] = false;

    if (activity.currentPage.load() != expectedPages[i]) {
      std::cerr << "FAIL: unowned front " << static_cast<int>(fronts[i])
                << " release was lost to normal page navigation (page=" << activity.currentPage.load() << ")\n";
      return 1;
    }
  }

  SETTINGS.longPressButtonBehavior = CrossPointSettings::CHAPTER_SKIP;
  return 0;
}

// Unsupported local turns serialize with rendering; the shared loop notes the turn.
int checkUnsupportedLocalNavBaseline() {
  if (XTC_ZOOM_SUPPORTED) {
    return fail("unsupported local-nav check ran against a zoom build");
  }

  {
    XtcReaderActivity activity;
    activity.xtc->pageCount = 20;
    activity.currentPage = 4;
    activity.useLivePageProgress = true;
    gMillis = 0;
    gEpoch = 100;
    activity.completeSessionRenderForTest();
    if (!activity.pageTurn(true)) return fail("test setup: could not turn to page 5");
    activity.notePageTurn(true, true);
    gMillis = 10000;
    gEpoch = 110;

    std::promise<void> renderReadyPromise;
    auto renderReady = renderReadyPromise.get_future();
    std::promise<void> renderReleasePromise;
    auto renderRelease = renderReleasePromise.get_future();
    std::thread render([&] {
      RenderLock lock(activity);
      renderReadyPromise.set_value();
      renderRelease.wait();
      activity.completeSessionRenderForTest();
    });
    if (renderReady.wait_for(std::chrono::seconds(2)) != std::future_status::ready) {
      renderReleasePromise.set_value();
      render.join();
      return fail("render worker did not start");
    }
    std::promise<void> attemptPromise;
    auto attempt = attemptPromise.get_future();
    rotationLocalBlockingAttempt = &attemptPromise;
    RenderLock::beforeBlocking = signalRotationLocalBlockingAttempt;
    std::thread next([&] { activity.pageTurn(true); });
    const bool observed = attempt.wait_for(std::chrono::seconds(2)) == std::future_status::ready;
    const uint32_t pageDuringRender = activity.currentPage.load();
    renderReleasePromise.set_value();
    render.join();
    next.join();
    RenderLock::beforeBlocking = nullptr;
    rotationLocalBlockingAttempt = nullptr;
    if (!observed || pageDuringRender != 5 || activity.session().endProgressBp() != 3000) {
      return fail("non-zoom render credited progress for a page that was not rendered");
    }
  }

  for (const bool forward : {false, true}) {
    XtcReaderActivity activity;
    activity.xtc->pageCount = 20;
    activity.currentPage = 5;

    HeldLock held;
    held.waitReady();
    std::atomic<bool> done{false};
    std::promise<void> attemptPromise;
    auto attempt = attemptPromise.get_future();
    rotationLocalBlockingAttempt = &attemptPromise;
    RenderLock::beforeBlocking = signalRotationLocalBlockingAttempt;
    bool result = false;
    std::thread caller([&] {
      result = activity.pageTurn(forward);
      done.store(true);
    });
    const bool observed = attempt.wait_for(std::chrono::seconds(2)) == std::future_status::ready;
    const bool returned = done.load();
    const uint32_t pageWhileHeld = activity.currentPage.load();
    held.finish();
    caller.join();
    RenderLock::beforeBlocking = nullptr;
    rotationLocalBlockingAttempt = nullptr;

    if (!observed || returned) {
      return fail("non-zoom pageTurn did not wait for the render lock");
    }
    if (!result || pageWhileHeld != 5 || activity.currentPage.load() != (forward ? 6u : 4u)) {
      return fail("non-zoom pageTurn changed page before the render lock was released");
    }
  }

  {
    XtcReaderActivity activity;
    activity.xtc->pageCount = 20;
    activity.currentPage = 5;

    HeldLock held;
    held.waitReady();
    std::atomic<bool> done{false};
    std::promise<void> attemptPromise;
    auto attempt = attemptPromise.get_future();
    rotationLocalBlockingAttempt = &attemptPromise;
    RenderLock::beforeBlocking = signalRotationLocalBlockingAttempt;
    bool result = false;
    std::thread caller([&] {
      result = activity.skipPages(1);
      done.store(true);
    });
    const bool observed = attempt.wait_for(std::chrono::seconds(2)) == std::future_status::ready;
    const bool returned = done.load();
    const uint32_t pageWhileHeld = activity.currentPage.load();
    held.finish();
    caller.join();
    RenderLock::beforeBlocking = nullptr;
    rotationLocalBlockingAttempt = nullptr;

    if (!observed || returned) {
      return fail("non-zoom skipPages did not wait for the render lock");
    }
    if (!result || pageWhileHeld != 5 || activity.currentPage.load() != 6) {
      return fail("non-zoom skipPages changed page before the render lock was released");
    }
  }

  {
    XtcReaderActivity activity;
    activity.xtc->pageCount = 20;
    activity.currentPage = 5;
    activity.sessionTurnRecorded = false;
    if (!activity.pageTurn(true)) {
      return fail("test setup: local pageTurn did not apply");
    }
    if (activity.sessionTurnRecorded) {
      return fail("baseline pageTurn recorded a session turn itself");
    }

    activity.currentPage = 5;
    activity.sessionTurnRecorded = false;
    if (!activity.skipPages(1)) {
      return fail("test setup: local skipPages did not apply");
    }
    if (activity.sessionTurnRecorded) {
      return fail("baseline skipPages recorded a session turn itself");
    }
  }

  {
    XtcReaderActivity activity;
    activity.xtc->pageCount = 20;
    activity.currentPage = 5;
    gProgressBp = 0;
    gMillis = 0;
    gEpoch = 100;
    activity.completeSessionRenderForTest();

    auto& input = activity.mappedInput;
    gMillis = 3000;
    gEpoch = 103;
    input.releaseButton = MappedInputManager::Button::PageForward;
    input.releaseEdge = true;
    input.heldMs = 0;
    activity.loop();
    input.releaseEdge = false;
    if (activity.currentPage.load() != 6) {
      return fail("test setup: shared loop did not reach page 6");
    }

    activity.completeSessionRenderForTest();
    if (activity.session().durationSeconds() != 3u) {
      return fail("baseline shared loop did not note exactly one successful turn");
    }
  }

  return 0;
}

// Unsupported remote navigation must not block or change pages during a render.
int checkUnsupportedRemoteDevelopFallback() {
  if (XTC_ZOOM_SUPPORTED) {
    return fail("unsupported remote check ran against a zoom build");
  }

  XtcReaderActivity activity;
  activity.xtc->pageCount = 20;
  activity.currentPage = 5;

  RenderLock::tryAttempts.store(0);
  RenderLock::blockingAttempts.store(0);

  if (!activity.remotePageTurn(true, false) || activity.currentPage.load() != 6) {
    return fail("baseline remote page turn did not use the develop fallback");
  }
  if (RenderLock::tryAttempts.load() != 1) {
    return fail("remote page turn did not attempt the render lock");
  }
  if (RenderLock::blockingAttempts.load() != 0) {
    return fail("baseline remote page turn waited for the render lock");
  }

  if (!activity.remotePageTurn(true, true) || activity.currentPage.load() != 7) {
    return fail("baseline remote chapter skip did not use the develop fallback");
  }
  if (RenderLock::tryAttempts.load() != 2) {
    return fail("remote chapter skip did not attempt the render lock");
  }
  if (RenderLock::blockingAttempts.load() != 0) {
    return fail("baseline remote chapter skip waited for the render lock");
  }

  for (const bool chapter : {false, true}) {
    HeldLock held;
    held.waitReady();
    std::promise<void> attemptPromise;
    auto attempt = attemptPromise.get_future();
    std::promise<bool> resultPromise;
    auto result = resultPromise.get_future();
    remoteTryAttempt = &attemptPromise;
    RenderLock::beforeTry = signalRemoteTryAttempt;
    std::thread caller([&] { resultPromise.set_value(activity.remotePageTurn(true, chapter)); });
    const bool observed = attempt.wait_for(std::chrono::seconds(2)) == std::future_status::ready;
    const bool returned = result.wait_for(std::chrono::seconds(2)) == std::future_status::ready;
    const uint32_t pageWhileHeld = activity.currentPage.load();
    held.finish();
    caller.join();
    RenderLock::beforeTry = nullptr;
    remoteTryAttempt = nullptr;
    if (!observed) return fail("remote turn did not attempt the render lock");
    if (!returned) return fail("remote turn blocked while the render lock was held");
    if (result.get() || pageWhileHeld != 7) {
      return fail("remote turn changed page while another thread held the render lock");
    }
  }

  return 0;
}

// Unsupported-build baseline: XTC does not report a session page identity, so
// every completed render starts a fresh dwell anchor exactly like EPUB.
int checkUnsupportedSamePageRenderAnchor() {
  if (XTC_ZOOM_SUPPORTED) {
    return fail("unsupported same-page anchor check ran against a zoom build");
  }

  XtcReaderActivity activity;
  activity.xtc->pageCount = 20;
  activity.currentPage = 5;
  gProgressBp = 0;

  gMillis = 0;
  gEpoch = 100;
  activity.completeSessionRenderForTest();

  auto& input = activity.mappedInput;
  gMillis = 1000;
  gEpoch = 101;
  input.releaseButton = MappedInputManager::Button::PageForward;
  input.releaseEdge = true;
  input.heldMs = 0;
  activity.loop();
  input.releaseEdge = false;
  if (activity.currentPage.load() != 6) {
    return fail("test setup: local turn did not reach page 6");
  }
  activity.completeSessionRenderForTest();

  // A same-page redraw must reset the baseline anchor. The zoom build's page
  // identity would keep the page-6 anchor from t=1000 instead.
  gMillis = 5000;
  gEpoch = 105;
  activity.completeSessionRenderForTest();

  gMillis = 10000;
  gEpoch = 110;
  input.releaseButton = MappedInputManager::Button::PageForward;
  input.releaseEdge = true;
  activity.loop();
  input.releaseEdge = false;
  if (activity.currentPage.load() != 7) {
    return fail("test setup: second local turn did not reach page 7");
  }
  activity.completeSessionRenderForTest();

  if (activity.session().durationSeconds() != 5u) {
    std::cerr << "FAIL: baseline same-page redraw kept the zoom page identity anchor (duration="
              << activity.session().durationSeconds() << ")\n";
    return 1;
  }
  return 0;
}

// Unsupported-build baseline: chapter selection is a plain page change. It
// must not restart the session dwell or cancel a pending local turn.
int checkUnsupportedChapterBaselineSession() {
  if (XTC_ZOOM_SUPPORTED) {
    return fail("unsupported chapter baseline check ran against a zoom build");
  }

  auto preparePendingTurn = [](XtcReaderActivity& activity) -> bool {
    activity.xtc->pageCount = 20;
    activity.currentPage = 5;
    gProgressBp = 0;
    gMillis = 0;
    gEpoch = 100;
    activity.completeSessionRenderForTest();

    auto& input = activity.mappedInput;
    gMillis = 1000;
    gEpoch = 101;
    input.releaseButton = MappedInputManager::Button::PageForward;
    input.releaseEdge = true;
    input.heldMs = 0;
    activity.loop();
    input.releaseEdge = false;
    return activity.currentPage.load() == 6;
  };

  {
    // Returning to the same page must not discard the pending page-6 dwell.
    XtcReaderActivity activity;
    if (!preparePendingTurn(activity)) {
      return fail("test setup: same-page chapter case did not reach page 6");
    }

    gMillis = 5000;
    gEpoch = 105;
    activity.openChapterSelection();
    if (!activity.resultHandler) {
      return fail("test setup: same-page chapter selection was not captured");
    }
    ActivityResult result;
    result.isCancelled = false;
    result.data = PageResult{6};
    activity.resultHandler(result);
    activity.completeSessionRenderForTest();

    if (activity.session().durationSeconds() != 5u) {
      std::cerr << "FAIL: same-page chapter return restarted baseline dwell (duration="
                << activity.session().durationSeconds() << ")\n";
      return 1;
    }
  }

  {
    // A chapter jump must not cancel the pending local turn note.
    XtcReaderActivity activity;
    if (!preparePendingTurn(activity)) {
      return fail("test setup: chapter jump case did not reach page 6");
    }

    gMillis = 5000;
    gEpoch = 105;
    activity.openChapterSelection();
    if (!activity.resultHandler) {
      return fail("test setup: chapter jump was not captured");
    }
    ActivityResult result;
    result.isCancelled = false;
    result.data = PageResult{7};
    activity.resultHandler(result);
    activity.completeSessionRenderForTest();

    if (activity.session().durationSeconds() != 5u) {
      std::cerr << "FAIL: chapter jump cancelled the baseline pending turn (duration="
                << activity.session().durationSeconds() << ")\n";
      return 1;
    }
  }

  return 0;
}

// Unsupported-build baseline: every completed render persists progress, while
// sleep and exit write nothing on their own.
int checkUnsupportedProgressBaseline() {
  if (XTC_ZOOM_SUPPORTED) {
    return fail("unsupported progress check ran against a zoom build");
  }

  {
    ProgressFile::reset();
    XtcReaderActivity activity;
    activity.xtc->pageCount = 20;
    activity.currentPage = 5;
    activity.renderBook();
    activity.renderBook();
    if (ProgressFile::writeCount() != 2) {
      std::cerr << "FAIL: baseline repeated render wrote progress " << ProgressFile::writeCount()
                << " times instead of once per render\n";
      return 1;
    }
    if (ProgressFile::lastWrittenPage() != 5) {
      return fail("baseline repeated render persisted the wrong page");
    }

    activity.currentPage = 6;
    activity.renderBook();
    if (ProgressFile::writeCount() != 3 || ProgressFile::lastWrittenPage() != 6) {
      return fail("baseline render did not persist the changed page");
    }
  }

  {
    ProgressFile::reset();
    XtcReaderActivity activity;
    activity.xtc->pageCount = 20;
    activity.currentPage = 5;
    if (!activity.pageTurn(true)) {
      return fail("test setup: local turn did not apply before sleep");
    }
    if (ProgressFile::writeCount() != 0) {
      return fail("baseline page turn wrote progress before the render");
    }
    activity.prepareForSleep();
    if (ProgressFile::writeCount() != 0) {
      return fail("baseline sleep forced a progress write");
    }
  }

  {
    ProgressFile::reset();
    XtcReaderActivity activity;
    activity.xtc->pageCount = 20;
    activity.currentPage = 5;
    if (!activity.pageTurn(true)) {
      return fail("test setup: local turn did not apply before exit");
    }
    activity.onExit();
    if (ProgressFile::writeCount() != 0) {
      return fail("baseline exit forced a progress write");
    }
  }

  {
    ProgressFile::reset();
    XtcReaderActivity activity;
    activity.xtc->pageCount = 20;
    activity.currentPage = 5;
    activity.loadProgress();  // No progress file: the baseline has no pending marker.
    activity.prepareForSleep();
    activity.onExit();
    if (ProgressFile::writeCount() != 0) {
      return fail("baseline missing-progress marker forced a sleep/exit write");
    }
  }

  {
    ProgressFile::reset();
    XtcReaderActivity activity;
    activity.xtc->pageCount = 20;
    activity.currentPage = 5;
    activity.renderBook();
    const int afterRender = ProgressFile::writeCount();
    activity.prepareForSleep();
    activity.onExit();
    if (ProgressFile::writeCount() != afterRender) {
      return fail("baseline sleep/exit wrote progress after a completed render");
    }
  }

  return 0;
}

int main(int argc, char** argv) {
  if (argc != 2) {
    std::cerr << "usage: test <check>\n";
    return 2;
  }
  const std::string check = argv[1];
  if (check == "combined_dwell_race") return checkCombinedDwellRace();
  if (check == "remote_back_before_render") return checkRemoteBackBeforeRender();
  if (check == "epub_note_lock_ordering") return checkEpubNoteLockOrdering();
  if (check == "front_hold_after_zoom_exit") return checkFrontHeldThroughZoomExit();
#if XTC_ZOOM_SUPPORTED
  if (check == "reader_menu_entry_results") return checkReaderMenuEntryAndResults();
  if (check == "reader_menu_chapter_dwell") return checkReaderMenuChapterDwellExclusion();
#endif
  if (check == "long_confirm_preference_entry") return checkLongConfirmPreferenceEntry();
  if (check == "front_same_frame_exit_release") return checkFrontSameFrameExitRelease();
  if (check == "front_multi_hold_ownership") return checkFrontMultiHoldOwnership();
  if (check == "front_release_offscreen") return checkFrontReleaseOffscreen();
  if (check == "front_simultaneous_edges") return checkFrontSimultaneousEdges();
  if (check == "front_held_across_end") return checkFrontHeldAcrossEndOfBook();
  if (check == "held_front_skip") return checkHeldFrontSkip();
  if (check == "front_long_ownership") return checkFrontLongOwnership();
  if (check == "overlapping_exit_gestures") return checkOverlappingExitGestures();
  if (check == "side_release_after_zoom_exit") return checkSideReleaseAfterZoomExit();
  if (check == "remote_back_local_forward_identity") return checkRemoteBackLocalForwardSameIdentity();
  if (check == "touch_back_gesture") return checkTouchBackGesture();
  if (check == "end_return_recenter") return checkEndReturnRecentersSamePage();
  if (check == "status_bar_edge") return checkMonoStatusBarEdgeReachable();
  if (check == "page_change_lock") return checkPageChangeLocks();
  if (check == "local_turn_waits") return checkLocalTurnWaits();
  if (check == "local_zoom_waits") return checkLocalZoomWaits();
  if (check == "remote_refuses") return checkRemoteRefuses();
  if (check == "turn_then_pan") return checkTurnThenPanBeforeRender();
  if (check == "top_bar_pan_preserved") return checkTopBarPanPreserved();
  if (check == "normal_turn_geometry") return checkNormalModePageTurnSkipsGeometryRead();
  if (check == "no_recursive_lock") return checkNoRecursiveLock();
  if (check == "sleep_exit_no_recursion") return checkSleepExitNoLockRecursion();
  if (check == "progress_persistence") return checkProgressPersistence();
  if (check == "progress_write_retry_redraw") return checkProgressWriteRetryOnRedraw();
  if (check == "progress_write_retry_sleep") return checkProgressWriteRetryOnSleep();
  if (check == "progress_write_page_change") return checkProgressWritePageChange();
  if (check == "progress_write_retry_exit") return checkProgressWriteRetryOnExit();
  if (check == "rotation_progress_retries_sleep_exit") return checkRotationProgressRetriesOnSleepAndExit();
  if (check == "end_of_book_menu_front_ownership") return checkEndOfBookMenuFrontOwnership();
  if (check == "front_stale_ownership_other_front") return checkFrontStaleOwnershipBlocksOtherFront();
  if (check == "front_press_during_exit_frame") return checkFrontPressDuringExitFrame();
  if (check == "fresh_front_end_menu") return checkFreshFrontEndScreenMenu();
  if (check == "fresh_front_end_plain") return checkFreshFrontEndScreenPlain();
  if (check == "side_buttons_end_screen") return checkSideButtonsAtEndScreen();
  if (check == "end_eligibility_revalidation") return checkEndEligibilityRevalidatedUnderLock();
  if (check == "unsupported_long_confirm_not_zoomed") return checkUnsupportedLongConfirmNotZoomed();
  if (check == "unsupported_plain_end_chapter_selection") return checkUnsupportedPlainEndChapterSelection();
  if (check == "shared_hold_not_zoom") return checkSharedHoldDoesNotArmZoom();
  if (check == "remote_end_long_back_release") return checkRemoteEndLongBackRelease();
  if (check == "front_side_same_frame") return checkFrontAndSideSameFrame();
  if (check == "unowned_front_release_no_lock") return checkUnownedFrontReleaseNoLock();
  if (check == "oriented_inset_viewport") return checkOrientedInsetViewport();
  if (check == "rotation_mode_orientation_viewport") return checkRotationModeOrientationAndViewport();
  if (check == "rotation_page_boundaries_end_return") return checkRotationPageBoundariesAndEndReturn();
  if (check == "rotation_long_exit_portrait") return checkRotationLongExitRestoresPortrait();
  if (check == "rotation_short_direction_toggle") return checkRotationShortButtonsToggleRendererDirection();
  if (check == "rotation_repeated_mode_direction_transitions") return checkRotationRepeatedModeAndDirectionTransitions();
  if (check == "rotation_local_remote_lock_identity") return checkRotationLocalRemoteLockAndIdentityOrdering();
#if !XTC_ZOOM_SUPPORTED
  if (check == "unsupported_oversized_navigation") return checkUnsupportedOversizedPageNavigation();
  if (check == "unsupported_unscaled_rendering") return checkUnsupportedOversizedUnscaledRendering();
  if (check == "unsupported_oversized_remote") return checkUnsupportedOversizedRemoteTurn();
#endif
  if (check == "normal_half_paging") return checkNormalHalfViewportPaging();
  if (check == "normal_half_status") return checkNormalHalfPagingStatusBar();
  if (check == "normal_small_overflow") return checkSmallOverflowFit();
  if (check == "normal_fit_width_sampling") return checkNormalFitWidthSampling();
  if (check == "normal_fit_width_status_bar") return checkNormalFitWidthStatusBar();
  if (check == "normal_return_end_bottom") return checkNormalReturnFromEndStartsAtBottom();
  if (check == "normal_mixed_backward") return checkMixedSizeBackwardEntry();
#if XTC_ZOOM_SUPPORTED
  if (check == "rotation_half_paging") return checkRotationHalfViewportPaging();
  if (check == "zoom_fitted_coverage") return checkZoomCoversFittedPages();
  if (check == "zoom_tall_coverage") return checkZoomTallPageCoverage();
  if (check == "zoom_fit_thresholds") return checkZoomFitThresholds();
  if (check == "normal_oversized_navigation") return checkNormalOversizedPageNavigation();
  if (check == "normal_oversized_fit_width") return checkNormalOversizedPageFitsWidth();
#endif
  if (check == "rotation_render_viewport_origin") return checkRotationRenderUsesViewportAndScreenOrigin();
  if (check == "rotation_end_transition_release_ownership") return checkRotationFinalDownReleaseKeepsEndOwnership();
  if (check == "initial_progress_persisted") return checkInitialProgressPersisted();
  if (check == "chapter_selection_same_page_dwell") return checkChapterSelectionSamePageDwell();
  if (check == "side_hold_brief_back") return checkSideHoldBriefBack();
  if (check == "brief_side_after_held_front") return checkBriefSidePressAfterHeldFront();
  if (check == "side_click_while_back_held") return checkSideClickWhileBackHeld();
  if (check == "missed_confirm_suppressed_frame") return checkMissedConfirmAfterSuppressedFrame();
  if (check == "side_edge_cleanup_survives") return checkSideEdgeWithCleanupSurvives();
  if (check == "side_edge_suppressed_release") return checkSideEdgeWithSuppressedRelease();
  if (check == "chapter_selection_trusted_end") return checkChapterSelectionTrustedEnd();
  if (check == "chapter_jump_cancels_pending_turn") return checkChapterJumpCancelsPendingTurn();
  if (check == "unsupported_local_nav_baseline") return checkUnsupportedLocalNavBaseline();
  if (check == "unsupported_remote_develop_fallback") return checkUnsupportedRemoteDevelopFallback();
  if (check == "unsupported_same_page_render_anchor") return checkUnsupportedSamePageRenderAnchor();
  if (check == "unsupported_chapter_baseline_session") return checkUnsupportedChapterBaselineSession();
  if (check == "unsupported_progress_baseline") return checkUnsupportedProgressBaseline();
  std::cerr << "unknown check: " << check << "\n";
  return 2;
}
"""


def build_source() -> str:
    selected = [(name, definition) for name, definition in METHODS if name not in BLACKLIST]
    def supported_guard(name: str, source: str) -> str:
        if name == "openReaderMenu":
            return "#if XTC_ZOOM_SUPPORTED\n" + source + "\n#endif"
        return source

    declarations = "\n".join(
        supported_guard(name, declaration(definition, "XtcReaderActivity")) for name, definition in selected
    )
    definitions = "\n\n".join(supported_guard(name, definition) for name, definition in selected)
    def accounting_guard(name: str, source: str) -> str:
        if name == "recordPageTurnLocked":
            return "#if XTC_ZOOM_SUPPORTED\n" + source + "\n#endif"
        return source

    ra_declarations = "\n".join(
        accounting_guard(name, declaration(RA_METHODS[name], "ReaderActivity")) for name in sorted(REQUIRED_RA_METHODS)
    )
    ra_definitions = "\n\n".join(accounting_guard(name, RA_METHODS[name]) for name in sorted(REQUIRED_RA_METHODS))

    source = HARNESS
    source = source.replace("@DETECT_TURN@", DETECT_TURN)
    source = source.replace("@BACK_NAV@", BACK_NAV)
    source = source.replace("@RA_REMOTE_PAGE_TURN@", RA_REMOTE_PAGE_TURN)
    source = source.replace("@SESSION_IDENTITY_OVERRIDE@", SESSION_IDENTITY_OVERRIDE)
    source = source.replace("@RA_DECLS@", ra_declarations)
    source = source.replace("@RA_METHODS@", ra_definitions)
    source = source.replace("@DECLS@", declarations)
    source = source.replace("@METHODS@", definitions)
    source = source.replace("@RENDER_CURRENT_PASS@", RENDER_CURRENT_PASS)
    return source


CHECKS = {
    "remote_back_local_forward_identity",
    "side_release_after_zoom_exit",
    "overlapping_exit_gestures",
    "combined_dwell_race",
    "remote_back_before_render",
    "epub_note_lock_ordering",
    "front_hold_after_zoom_exit",
    "reader_menu_entry_results",
    "reader_menu_chapter_dwell",
    "long_confirm_preference_entry",
    "front_same_frame_exit_release",
    "front_multi_hold_ownership",
    "front_release_offscreen",
    "front_simultaneous_edges",
    "front_held_across_end",
    "held_front_skip",
    "front_long_ownership",
    "touch_back_gesture",
    "end_return_recenter",
    "status_bar_edge",
    "page_change_lock",
    "local_turn_waits",
    "local_zoom_waits",
    "remote_refuses",
    "turn_then_pan",
    "top_bar_pan_preserved",
    "normal_turn_geometry",
    "no_recursive_lock",
    "sleep_exit_no_recursion",
    "progress_persistence",
    "progress_write_retry_redraw",
    "progress_write_retry_sleep",
    "progress_write_page_change",
    "progress_write_retry_exit",
    "rotation_progress_retries_sleep_exit",
    "end_of_book_menu_front_ownership",
    "front_stale_ownership_other_front",
    "front_press_during_exit_frame",
    "fresh_front_end_menu",
    "fresh_front_end_plain",
    "side_buttons_end_screen",
    "end_eligibility_revalidation",
    "unsupported_long_confirm_not_zoomed",
    "unsupported_plain_end_chapter_selection",
    "shared_hold_not_zoom",
    "remote_end_long_back_release",
    "front_side_same_frame",
    "unowned_front_release_no_lock",
    "oriented_inset_viewport",
    "rotation_mode_orientation_viewport",
    "rotation_page_boundaries_end_return",
    "rotation_long_exit_portrait",
    "rotation_short_direction_toggle",
    "rotation_repeated_mode_direction_transitions",
    "rotation_local_remote_lock_identity",
    "rotation_render_viewport_origin",
    "normal_oversized_fit_width",
    "normal_oversized_navigation",
    "zoom_fitted_coverage",
    "zoom_tall_coverage",
    "zoom_fit_thresholds",
    "unsupported_oversized_navigation",
    "unsupported_unscaled_rendering",
    "unsupported_oversized_remote",
    "normal_fit_width_sampling",
    "normal_small_overflow",
    "normal_half_paging",
    "normal_half_status",
    "rotation_half_paging",
    "normal_fit_width_status_bar",
    "normal_return_end_bottom",
    "normal_mixed_backward",
    "rotation_end_transition_release_ownership",
    "initial_progress_persisted",
    "chapter_selection_same_page_dwell",
    "side_hold_brief_back",
    "side_click_while_back_held",
    "brief_side_after_held_front",
    "missed_confirm_suppressed_frame",
    "side_edge_cleanup_survives",
    "side_edge_suppressed_release",
    "chapter_selection_trusted_end",
    "chapter_jump_cancels_pending_turn",
    "unsupported_local_nav_baseline",
    "unsupported_remote_develop_fallback",
    "unsupported_same_page_render_anchor",
    "unsupported_chapter_baseline_session",
    "unsupported_progress_baseline",
}

# These checks pin the develop baseline in an unsupported X4 Pro build. The
# generated harness must therefore be compiled without an X3/X4 device flag.
UNSUPPORTED_CHECKS = {
    "unsupported_oversized_navigation",
    "unsupported_unscaled_rendering",
    "unsupported_oversized_remote",
    "unsupported_local_nav_baseline",
    "unsupported_remote_develop_fallback",
    "unsupported_same_page_render_anchor",
    "unsupported_chapter_baseline_session",
    "unsupported_progress_baseline",
}


def main() -> int:
    if len(sys.argv) == 3 and sys.argv[1] == "--emit-source":
        Path(sys.argv[2]).write_text(build_source())
        return 0

    check = sys.argv[1] if len(sys.argv) > 1 else ""
    if check not in CHECKS:
        print("expected one regression check name", file=sys.stderr)
        return 2

    with tempfile.TemporaryDirectory(prefix="xtc-zoom-regressions-") as directory:
        path = Path(directory)
        source_path = path / "regressions.cpp"
        binary_path = path / "regressions"
        source_path.write_text(build_source())
        device_flags = ["-DFREEINK_DEVICE_X4PRO=1"] if check in UNSUPPORTED_CHECKS else ["-DFREEINK_DEVICE_X3=1"]
        subprocess.run(
            [
                "c++",
                "-std=c++20",
                *device_flags,
                "-Wall",
                "-Wextra",
                "-pthread",
                f"-I{ROOT / 'src/activities/reader'}",
                f"-I{ROOT / 'src'}",
                str(source_path),
                str(READER_SESSION_CPP),
                "-o",
                str(binary_path),
            ],
            check=True,
        )
        return subprocess.run([str(binary_path), check]).returncode


if __name__ == "__main__":
    sys.exit(main())
