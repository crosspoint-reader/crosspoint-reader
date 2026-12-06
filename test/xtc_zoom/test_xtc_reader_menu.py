"""Exercise real XtcReaderMenuActivity methods with narrow UiListActivity stubs.

The C++ bodies are extracted from the production .cpp; action/toggle policy is
not duplicated in this test.
"""

from pathlib import Path
import os
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
MENU_CPP = ROOT / "src/activities/reader/XtcReaderMenuActivity.cpp"


def extract_method(source: str, name: str) -> str:
    signature = f"XtcReaderMenuActivity::{name}("
    match = source.find(signature)
    assert match >= 0, f"production method {signature} not found"
    start = source.rfind("\n", 0, match) + 1
    opening = source.find("{", start)
    assert opening >= 0, f"production method {name} has no body"
    depth = 1
    end = opening + 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[start:end].replace("XtcReaderMenuActivity::", "XtcReaderMenuActivity::", 1)


def build_source() -> str:
    production = MENU_CPP.read_text()
    methods = "\n\n".join(
        extract_method(production, name)
        for name in (
            "XtcReaderMenuActivity",
            "buildRows",
            "closeCancelled",
            "activateIndex",
            "handleButtons",
            "buildScreen",
            "drawFooter",
        )
    )
    return r"""
#include <atomic>
#include <array>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdint>
#include <initializer_list>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>

struct MenuResult {
  int action = -1;
  uint8_t orientation = 0;
  uint8_t pageTurnOption = 0;
};
enum class StrId { STR_SELECT_CHAPTER, STR_XTC_ZOOM, STR_XTC_ROTATION, STR_XTC_LONG_CONFIRM_ACTION };
constexpr int STR_XTC_SETTING_SAVE_FAILED = 1;
const char* tr(int) { return "Could not save setting"; }
struct I18n {
  const char* get(StrId id) const {
    if (id == StrId::STR_XTC_ROTATION) return "Rotation";
    if (id == StrId::STR_XTC_LONG_CONFIRM_ACTION) return "Long-Confirm action";
    if (id == StrId::STR_SELECT_CHAPTER) return "Chapters";
    return "Zoom";
  }
} I18N;
class UiListActivity;
struct RenderLock {
  explicit RenderLock(UiListActivity&);
  ~RenderLock();
  RenderLock(const RenderLock&) = delete;
  RenderLock& operator=(const RenderLock&) = delete;
  static bool heldByCurrentThread() { return held; }
  static void signalEvent() {
    std::lock_guard<std::mutex> guard(eventMutex);
    ++events;
    eventChanged.notify_all();
  }
  static std::mutex renderMutex;
  static std::mutex eventMutex;
  static std::condition_variable eventChanged;
  static int events;
  static thread_local bool held;
  std::unique_lock<std::mutex> lock;
};
std::mutex RenderLock::renderMutex;
std::mutex RenderLock::eventMutex;
std::condition_variable RenderLock::eventChanged;
int RenderLock::events = 0;
thread_local bool RenderLock::held = false;

struct TrackedPreference {
  uint8_t value = 0;
  std::atomic<int> writes{0};
  std::atomic<int> unlockedWrites{0};
  mutable std::mutex mutex;
  operator uint8_t() const {
    std::lock_guard<std::mutex> guard(mutex);
    return value;
  }
  TrackedPreference& operator=(uint8_t next) {
    {
      std::lock_guard<std::mutex> guard(mutex);
      value = next;
      ++writes;
      if (!RenderLock::heldByCurrentThread()) ++unlockedWrites;
    }
    RenderLock::signalEvent();
    return *this;
  }
  void resetCounts() {
    std::lock_guard<std::mutex> guard(mutex);
    writes = 0;
    unlockedWrites = 0;
  }
};
struct RowItem {
  const char* label = nullptr;
  struct TrackedText {
    const char* value = nullptr;
    std::atomic<int> writes{0};
    std::atomic<int> unlockedWrites{0};
    mutable std::mutex mutex;
    TrackedText& operator=(const char* next) {
      {
        std::lock_guard<std::mutex> guard(mutex);
        value = next;
        ++writes;
        if (!RenderLock::heldByCurrentThread()) ++unlockedWrites;
      }
      RenderLock::signalEvent();
      return *this;
    }
    const char* get() const {
      std::lock_guard<std::mutex> guard(mutex);
      return value;
    }
    void resetCounts() {
      std::lock_guard<std::mutex> guard(mutex);
      writes = 0;
      unlockedWrites = 0;
    }
  } value;
  int16_t actionValue = -1;
};
namespace freeink::ui {
using ListItem = RowItem;
struct Insets { int16_t top, right, bottom, left; };
struct ListProps {
  ListItem* items = nullptr;
  uint16_t count = 0;
  int action = 0;
  int inputMask = 0;
};
constexpr int InputTouch = 1;
}  // namespace freeink::ui
struct ActivityResult {
  bool isCancelled = false;
  std::variant<MenuResult> data;
};
struct Settings {
  TrackedPreference xtcLongConfirmAction;
  std::atomic<int> saveCalls{0};
  bool saveResult = true;
  std::atomic<bool> saveUnderRenderLock{false};
  bool saveToFile() {
    ++saveCalls;
    if (RenderLock::heldByCurrentThread()) saveUnderRenderLock = true;
    RenderLock::signalEvent();
    return saveResult;
  }
} SETTINGS;
struct MappedInputManager {
  enum class Button { Back, Confirm };
  Button released = Button::Back;
  bool releaseEdge = false;
  bool wasReleased(Button button) const { return releaseEdge && released == button; }
};
struct GfxRenderer {
  int getScreenWidth() const { return 800; }
  int getScreenHeight() const { return 480; }
};
struct GuiStub {
  int popups = 0;
  void drawPopup(GfxRenderer&, const char*) { ++popups; }
} GUI;
struct Rect { int x = 0, y = 0, width = 800, height = 480; };
struct Metrics { int topPadding = 0, headerHeight = 32, verticalSpacing = 0; };
struct UITheme {
  static UITheme& getInstance() { static UITheme theme; return theme; }
  const Metrics& getMetrics() const { return metrics; }
  Rect getScreenSafeArea(const GfxRenderer&, bool, bool) const { return {}; }
  Metrics metrics;
};
struct PaintGate {
  std::mutex mutex;
  std::condition_variable changed;
  bool pending = false;
  bool release = false;
};
struct UiScreen {
  explicit UiScreen(PaintGate* gate = nullptr) : gate(gate) {}
  PaintGate* gate;
  void setContentMarginFromScreen(freeink::ui::Insets) {}
  void spacer(int16_t) {}
  void list(const freeink::ui::ListProps&) {
    if (!gate) return;
    std::unique_lock<std::mutex> lock(gate->mutex);
    gate->pending = true;
    gate->changed.notify_all();
    gate->changed.wait(lock, [this] { return gate->release; });
  }
};
namespace fui = freeink::ui;
struct Nav { int selected = 0; };
struct App { int clearTapFlashCalls = 0; void clearTapFlash() { ++clearTapFlashCalls; } };
class UiListActivity {
 public:
  MappedInputManager& mappedInput;
  Nav nav;
  App app;
  bool active = true;
  int finishCalls = 0;
  int requestUpdateCalls = 0;
  GfxRenderer& renderer;
  explicit UiListActivity(const char*, GfxRenderer& renderer, MappedInputManager& input)
      : mappedInput(input), renderer(renderer) {}
  void setResult(ActivityResult next) { result = std::move(next); }
  void finish() { active = false; ++finishCalls; }
  void requestUpdate() { ++requestUpdateCalls; }
  void syncListViewport(UiScreen&, freeink::ui::ListProps&) {}
  void drawFooter() {}
  ActivityResult result;
};
RenderLock::RenderLock(UiListActivity&) {
  signalEvent();
  lock = std::unique_lock<std::mutex>(renderMutex);
  held = true;
}
RenderLock::~RenderLock() {
  held = false;
}

class XtcReaderMenuActivity : public UiListActivity {
 public:
  enum class Action : int { Chapters, Zoom, Rotation };
  enum class Row : uint8_t { Chapters, Zoom, Rotation, LongConfirmAction };
  static constexpr int kNoAction = -1;
  static constexpr int ACTION_ROW = 1;

  std::array<Row, 4> rows{};
  std::array<RowItem, 4> rowItems{};
  int rowCount = 0;
  bool showSaveError = false;

  int listCount() const { return rowCount; }

  XtcReaderMenuActivity(GfxRenderer&, MappedInputManager&, bool hasChapters);
  void buildRows(bool hasChapters);
  void closeCancelled();
  void activateIndex(int index);
  bool handleButtons();
  void buildScreen(UiScreen&);
  void drawFooter();
};

@METHODS@

int main(int argc, char** argv) {
  const std::string selected = argc > 1 ? argv[1] : "all";
  if (selected != "all" && selected != "fresh_first_pass" && selected != "menu_rows" &&
      selected != "toggle_render_lock") {
    return 2;
  }

  if (selected == "all" || selected == "fresh_first_pass") {
  {
    GfxRenderer renderer;
    MappedInputManager input;
    input.released = MappedInputManager::Button::Confirm;
    input.releaseEdge = true;
    XtcReaderMenuActivity menu(renderer, input, true);
    assert(menu.listCount() == 4);
    assert(menu.rows[0] == XtcReaderMenuActivity::Row::Chapters);
    assert(menu.rows[1] == XtcReaderMenuActivity::Row::Zoom);
    assert(menu.rows[2] == XtcReaderMenuActivity::Row::Rotation);
    assert(menu.rows[3] == XtcReaderMenuActivity::Row::LongConfirmAction);
    assert(std::string_view(menu.rowItems[3].value.get()) == "Zoom");

    // The manager doesn't run a child's loop until after the next input update.
    // A new synthesized click on that first pass must not be mistaken for the
    // parent's already-consumed opening release.
    menu.mappedInput.releaseEdge = false;
    menu.mappedInput.released = MappedInputManager::Button::Confirm;
    menu.mappedInput.releaseEdge = true;
    menu.nav.selected = 0;
    assert(menu.handleButtons());
    assert(!menu.active && menu.finishCalls == 1);
    assert(std::get<MenuResult>(menu.result.data).action ==
           static_cast<int>(XtcReaderMenuActivity::Action::Chapters));
    menu.mappedInput.releaseEdge = false;
    assert(!menu.handleButtons());
    assert(menu.finishCalls == 1);
  }
  }

  if (selected == "all" || selected == "menu_rows") {
  {
    GfxRenderer renderer;
    MappedInputManager input;
    XtcReaderMenuActivity menu(renderer, input, false);
    assert(menu.listCount() == 3);
    assert(menu.rows[0] == XtcReaderMenuActivity::Row::Zoom);
    assert(menu.rows[1] == XtcReaderMenuActivity::Row::Rotation);
    assert(menu.rows[2] == XtcReaderMenuActivity::Row::LongConfirmAction);
    menu.activateIndex(1);
    assert(!menu.active);
    assert(std::get<MenuResult>(menu.result.data).action ==
           static_cast<int>(XtcReaderMenuActivity::Action::Rotation));
  }

  {
    GfxRenderer renderer;
    MappedInputManager input;
    XtcReaderMenuActivity menu(renderer, input, true);
    menu.activateIndex(1);
    assert(!menu.active && menu.finishCalls == 1);
    assert(std::get<MenuResult>(menu.result.data).action ==
           static_cast<int>(XtcReaderMenuActivity::Action::Zoom));
  }
  }

  if (selected == "all" || selected == "toggle_render_lock") {
  {
    GfxRenderer renderer;
    MappedInputManager input;
    XtcReaderMenuActivity menu(renderer, input, true);
    SETTINGS.xtcLongConfirmAction = 0;
    SETTINGS.saveCalls = 0;
    SETTINGS.saveResult = false;  // Failed writes still leave this preference row in place.
    menu.nav.selected = 3;
    menu.mappedInput.released = MappedInputManager::Button::Confirm;
    menu.mappedInput.releaseEdge = true;
    assert(menu.handleButtons());
    assert(menu.active && menu.finishCalls == 0);
    assert(SETTINGS.xtcLongConfirmAction == 1 && SETTINGS.saveCalls == 1);
    assert(menu.requestUpdateCalls == 1);
    GUI.popups = 0;
    menu.drawFooter();
    assert(GUI.popups == 1);
    assert(std::get<MenuResult>(menu.result.data).action == XtcReaderMenuActivity::kNoAction);

    SETTINGS.saveResult = true;
    menu.mappedInput.releaseEdge = false;
    menu.mappedInput.releaseEdge = true;
    assert(menu.handleButtons());
    assert(menu.active && menu.finishCalls == 0);
    assert(SETTINGS.xtcLongConfirmAction == 0 && SETTINGS.saveCalls == 2);
    GUI.popups = 0;
    menu.drawFooter();
    assert(GUI.popups == 0);
    assert(std::get<MenuResult>(menu.result.data).action == XtcReaderMenuActivity::kNoAction);
  }

  {
    GfxRenderer renderer;
    MappedInputManager input;
    XtcReaderMenuActivity menu(renderer, input, true);
    SETTINGS.saveUnderRenderLock = false;
    {
      RenderLock lock(menu);
      SETTINGS.saveToFile();
    }
    SETTINGS.saveToFile();
    assert(SETTINGS.saveUnderRenderLock);
  }

  for (const uint8_t expectedPreference : {1, 0}) {
    GfxRenderer renderer;
    MappedInputManager input;
    XtcReaderMenuActivity menu(renderer, input, true);
    SETTINGS.xtcLongConfirmAction = static_cast<uint8_t>(1 - expectedPreference);
    SETTINGS.xtcLongConfirmAction.resetCounts();
    SETTINGS.saveCalls = 0;
    SETTINGS.saveUnderRenderLock = false;
    menu.nav.selected = 3;

    PaintGate gate;
    std::thread paint([&] {
      RenderLock lock(menu);
      UiScreen screen(&gate);
      menu.buildScreen(screen);
    });
    bool paintReady;
    {
      std::unique_lock<std::mutex> lock(gate.mutex);
      paintReady = gate.changed.wait_for(lock, std::chrono::seconds(2), [&] { return gate.pending; });
      if (!paintReady) gate.release = true;
    }
    if (!paintReady) {
      gate.changed.notify_all();
      paint.join();
      std::fprintf(stderr, "FAIL: paint gate was not reached\n");
      return 1;
    }
    menu.rowItems[3].value.resetCounts();

    std::atomic<bool> activationDone{false};
    const int startEvent = [&] {
      std::lock_guard<std::mutex> lock(RenderLock::eventMutex);
      return RenderLock::events;
    }();
    std::thread activation([&] {
      menu.activateIndex(3);
      menu.activateIndex(3);
      activationDone.store(true);
    });
    bool activationObserved;
    {
      std::unique_lock<std::mutex> lock(RenderLock::eventMutex);
      activationObserved = RenderLock::eventChanged.wait_for(
          lock, std::chrono::seconds(2), [startEvent] { return RenderLock::events > startEvent; });
    }

    const bool mutatedDuringPaint =
        SETTINGS.xtcLongConfirmAction.unlockedWrites != 0 ||
        menu.rowItems[3].value.unlockedWrites != 0 || SETTINGS.saveCalls != 0 || activationDone.load();
    {
      std::lock_guard<std::mutex> lock(gate.mutex);
      gate.release = true;
    }
    gate.changed.notify_all();
    paint.join();
    activation.join();

    if (!activationObserved) {
      std::fprintf(stderr, "FAIL: activation signal was not observed\n");
      return 1;
    }
    assert(!mutatedDuringPaint);
    assert(activationDone.load());
    assert(SETTINGS.xtcLongConfirmAction == 1 - expectedPreference);
    assert(SETTINGS.xtcLongConfirmAction.writes == 2);
    assert(SETTINGS.xtcLongConfirmAction.unlockedWrites == 0);
    assert(menu.rowItems[3].value.writes == 0);
    assert(menu.rowItems[3].value.unlockedWrites == 0);
    assert(SETTINGS.saveCalls == 2 && !SETTINGS.saveUnderRenderLock);
    assert(menu.active && menu.finishCalls == 0);

    SETTINGS.xtcLongConfirmAction.resetCounts();
    menu.rowItems[3].value.resetCounts();
    {
      RenderLock lock(menu);
      UiScreen screen;
      menu.buildScreen(screen);
    }
    assert(menu.rowItems[3].value.writes == 1);
    assert(menu.rowItems[3].value.unlockedWrites == 0);
    assert(std::string_view(menu.rowItems[3].value.get()) ==
           (expectedPreference == 0 ? "Rotation" : "Zoom"));
  }
  }

  if (selected == "all" || selected == "menu_rows") {
  {
    GfxRenderer renderer;
    MappedInputManager input;
    XtcReaderMenuActivity menu(renderer, input, false);
    menu.mappedInput.released = MappedInputManager::Button::Back;
    menu.mappedInput.releaseEdge = true;
    assert(menu.handleButtons());
    assert(!menu.active && menu.finishCalls == 1 && menu.result.isCancelled);
    assert(std::get<MenuResult>(menu.result.data).action == XtcReaderMenuActivity::kNoAction);
  }
  }
  return 0;
}
""".replace("@METHODS@", methods)


with tempfile.TemporaryDirectory(prefix="xtc-reader-menu-") as directory:
    source = Path(directory) / "test.cpp"
    executable = Path(directory) / "test"
    source.write_text(build_source())
    subprocess.run(
        [os.environ.get("CXX", "c++"), "-std=c++20", "-Wall", "-Wextra", str(source), "-o", str(executable)],
        check=True,
    )
    subprocess.run([str(executable), *(sys.argv[1:])], check=True, timeout=15)
