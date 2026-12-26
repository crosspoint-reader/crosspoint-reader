"""Compile the production Back handling of the firmware picker with input/activity stubs."""

from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
update = (ROOT / "src/activities/settings/SdFirmwareUpdateActivity.cpp").read_text()
browser = (ROOT / "src/activities/home/FileBrowserActivity.cpp").read_text()


def function(source, signature):
    """Return a top-level function: from its signature to the first closing brace in column 0."""
    return signature + source.split(signature, 1)[1].split("\n}\n", 1)[0] + "\n}\n"


go_home_ms = "constexpr unsigned long GO_HOME_MS" + browser.split(
    "constexpr unsigned long GO_HOME_MS", 1
)[1].split(";", 1)[0] + ";"

harness = r"""
#include <cassert>
#include <string>
#include <utility>
#include <variant>
#define LOG_DBG(...)
#define LOG_ERR(...)
struct FilePathResult { std::string path; };
struct ActivityResult { bool isCancelled = false; std::variant<std::monostate, FilePathResult> data; };
struct MappedInputManager {
  enum class Button { Back, Confirm };
  bool pressed[2] = {}, released[2] = {}, tapped = false;
  unsigned long heldMs = 80;
  bool wasPressed(Button b) const { return pressed[int(b)]; }
  bool wasReleased(Button b) const { return released[int(b)]; }
  bool wasLongPressed(Button, unsigned long) const { return false; }
  bool wasScreenTapped(int&, int&) const { return tapped; }
  unsigned long getHeldTime() const { return heldMs; }
};
using Button = MappedInputManager::Button;
struct RenderLock { template <class T> explicit RenderLock(T&) {} };

struct SdFirmwareUpdateActivity {
  enum class State { PICKING, VALIDATING, CONFIRMING, UPDATING, SUCCESS, FAILED };
  State state = State::PICKING;
  bool recoveryMode = false, valid = false;
  size_t writtenBytes = 0;
  unsigned lastRenderedPercent = 0;
  std::string firmwarePath;
  MappedInputManager mappedInput;
  int finishes = 0, pickers = 0, prompts = 0, flashes = 0;
  void finish() { ++finishes; }
  void launchPicker() { ++pickers; }
  void promptConfirmation() { ++prompts; }
  void performUpdate() { ++flashes; }
  bool validateFirmware() { return valid; }
  void requestUpdate() {}
  void requestUpdateAndWait() {}
  void onPickerResult(const ActivityResult& result);
  void onConfirmationResult(const ActivityResult& result);
  void loop();
};

""" + go_home_ms + r"""
struct FileBrowserActivity {
  enum class Mode { Books, PickFirmware };
  Mode mode = Mode::PickFirmware;
  std::string basepath = "/";
  MappedInputManager mappedInput;
  ActivityResult result;
  struct { void clearTapFlash() {} } app;
  struct { int selected = 0, top = 0; void follow(int) {} } nav;
  int finishes = 0, homes = 0;
  void finish() { ++finishes; }
  void onGoHome() { ++homes; }
  void setResult(ActivityResult&& r) { result = std::move(r); }
  void showEntryActions() {}
  void activateSelected() {}
  void loadFiles() {}
  size_t findEntry(const std::string&) { return 0; }
  int listCount() const { return 1; }
  void requestUpdate() {}
  bool handleButtons();
};
""" + "".join([
    function(update, "void SdFirmwareUpdateActivity::onPickerResult("),
    function(update, "void SdFirmwareUpdateActivity::onConfirmationResult("),
    function(update, "void SdFirmwareUpdateActivity::loop("),
    function(browser, "bool FileBrowserActivity::handleButtons("),
]) + r"""
int main() {
  using State = SdFirmwareUpdateActivity::State;
  using Mode = FileBrowserActivity::Mode;
  ActivityResult cancelled;
  cancelled.isCancelled = true;

  for (const bool recovery : {true, false}) {
    // Leaving the picker closes the updater; it must not open the picker again.
    SdFirmwareUpdateActivity picker;
    picker.recoveryMode = recovery;
    picker.onPickerResult(cancelled);
    assert(picker.finishes == 1 && picker.pickers == 0);

    // A declined update returns to the picker in recovery, and to Settings otherwise.
    SdFirmwareUpdateActivity declined;
    declined.recoveryMode = recovery;
    declined.onConfirmationResult(cancelled);
    assert(declined.pickers == (recovery ? 1 : 0) && declined.finishes == (recovery ? 0 : 1));
    assert(declined.flashes == 0);

    // The failed screen ignores the press, which the next screen would see released.
    for (const auto button : {Button::Back, Button::Confirm}) {
      SdFirmwareUpdateActivity failed;
      failed.recoveryMode = recovery;
      ActivityResult chosen;
      chosen.data = FilePathResult{"/bad.bin"};
      failed.onPickerResult(chosen);
      assert(failed.state == State::FAILED && failed.prompts == 0);
      failed.mappedInput.pressed[int(button)] = true;
      failed.loop();
      assert(failed.state == State::FAILED && failed.pickers == 0 && failed.finishes == 0);
      failed.mappedInput.pressed[int(button)] = false;
      failed.mappedInput.released[int(button)] = true;
      failed.loop();
      assert(failed.pickers == (recovery ? 1 : 0) && failed.finishes == (recovery ? 0 : 1));
    }
    SdFirmwareUpdateActivity tapped;
    tapped.recoveryMode = recovery;
    tapped.state = State::FAILED;
    tapped.mappedInput.tapped = true;
    tapped.loop();
    assert(tapped.pickers == (recovery ? 1 : 0) && tapped.finishes == (recovery ? 0 : 1));
  }

  // However long it is held, Back in the picker goes up one folder, then cancels.
  for (const unsigned long held : {80UL, GO_HOME_MS, 5 * GO_HOME_MS}) {
    FileBrowserActivity picker;
    picker.basepath = "/folder";
    picker.mappedInput.heldMs = held;
    picker.mappedInput.released[int(Button::Back)] = true;
    assert(picker.handleButtons());
    assert(picker.basepath == "/" && picker.finishes == 0);
    assert(picker.handleButtons());
    assert(picker.finishes == 1 && picker.result.isCancelled && picker.homes == 0);
  }
  // The normal file browser still leaves only on a short Back.
  FileBrowserActivity books;
  books.mode = Mode::Books;
  books.mappedInput.released[int(Button::Back)] = true;
  books.mappedInput.heldMs = GO_HOME_MS;
  books.handleButtons();
  assert(books.homes == 0 && books.finishes == 0);
  books.mappedInput.heldMs = 80;
  books.handleButtons();
  assert(books.homes == 1 && books.finishes == 0);
}
"""

with tempfile.TemporaryDirectory(prefix="firmware-picker-back-") as directory:
    path = Path(directory)
    (path / "test.cpp").write_text(harness)
    subprocess.run(["c++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
                    str(path / "test.cpp"), "-o", str(path / "test")], check=True)
    subprocess.run([str(path / "test")], check=True)
print("Firmware picker Back tests passed")
