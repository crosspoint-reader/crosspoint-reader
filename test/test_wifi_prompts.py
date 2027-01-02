"""Run with python3 test/test_wifi_prompts.py (requires a host C++ compiler)."""

from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
# Compile the production prompt states and popup buttons without the radio or a display.
wifi = (ROOT / "src/activities/network/WifiSelectionActivity.cpp").read_text()
popup = (ROOT / "src/components/OptionPopup.h").read_text()


def between(source, start, end):
    return start + source.split(start, 1)[1].split(end, 1)[0]


loop_states = between(
    wifi,
    "  if (state == WifiSelectionState::SAVE_PROMPT || state == WifiSelectionState::FORGET_PROMPT) {\n    prompt.handleInput",
    "  // Handle network list state",
)
connecting = between(
    wifi,
    "  if (state == WifiSelectionState::CONNECTING || state == WifiSelectionState::AUTO_CONNECTING) {",
    "  // Reached once the hidden-network SSID",
)
show_prompts = between(
    wifi, "void WifiSelectionActivity::showSavePrompt()", "void WifiSelectionActivity::renderNetworkList("
)
popup_buttons = between(popup, "  bool handleButtons(", "  bool processRender(")
popup_edges = between(popup, "    return handleButtons(", "  bool handleButtons(")
popup_confirm = between(popup, "  void confirmSelection()", "  void activate(")

harness = r"""
#include <cassert>
#include <functional>
#include <string>
#include <vector>
#define tr(id) #id
struct MappedInputManager {
  enum class Button { None, Back, Confirm, NavPrevious, NavNext };
  Button pressed = Button::None;
  Button released = Button::None;
  Button held = Button::None;
  bool wasPressed(Button button) const { return pressed == button; }
  bool isPressed(Button button) const { return held == button; }
  bool wasReleased(Button button) const { return released == button; }
};
using Button = MappedInputManager::Button;
struct OptionPopup {
  bool active = false;
  struct Index {
    int value = 0;
    int load() const { return value; }
    operator int() const { return value; }
    Index& operator=(int next) { value = next; return *this; }
  } selectedIndex;
  int pendingScroll = 0;
  bool followSelection = false;
  std::string title, message, headline;
  std::vector<std::string> ownedStrings;
  std::function<void(int)> onSelectCallback;
  void showMessage(const char* titleStr, const char* messageStr, const char* const* options, int count, int current,
                   std::function<void(int)> onSelect, const char* headlineStr) {
    title = titleStr;
    message = messageStr;
    headline = headlineStr;
    ownedStrings.assign(options, options + count);
    selectedIndex = current;
    onSelectCallback = std::move(onSelect);
    active = true;
  }
  bool isActive() const { return active; }
  bool handleInput(const MappedInputManager& input, const std::function<void()>& requestUpdate) {
""" + popup_edges + popup_buttons + popup_confirm + r"""
};
enum class WifiSelectionState { NETWORK_LIST, CONNECTING, AUTO_CONNECTING, CONNECTED, SAVE_PROMPT, CONNECTION_FAILED, FORGET_PROMPT };
struct Store {
  int added = 0;
  int removed = 0;
  void addCredential(const std::string&, const std::string&) { ++added; }
  void removeCredential(const std::string&) { ++removed; }
} WIFI_STORE;
struct Radio {
  void disconnect() {}
} WiFi;
struct WifiSelectionActivity;
struct RenderLock {
  explicit RenderLock(WifiSelectionActivity&) {}
  ~RenderLock() {}
};
struct WifiSelectionActivity {
  MappedInputManager mappedInput;
  OptionPopup prompt;
  WifiSelectionState state = WifiSelectionState::NETWORK_LIST;
  std::string selectedSSID = "Home";
  std::string enteredPassword = "secret";
  bool autoConnecting = false;
  bool usedSavedPassword = false;
  int completed = 0;
  int scans = 0;
  int listFrames = 0;
  bool joinSucceeds = true;
  void requestUpdate() {}
  void showNetworkListFromAutoConnect() { state = WifiSelectionState::NETWORK_LIST; }
  void checkConnectionStatus() {
    if (joinSucceeds) {
      showSavePrompt();
    } else {
      state = WifiSelectionState::CONNECTION_FAILED;
    }
  }
  void onComplete(bool connected) { assert(connected); ++completed; }
  void startWifiScan() { ++scans; state = WifiSelectionState::NETWORK_LIST; }
  void showSavePrompt();
  void showForgetPrompt();
  void loop();
  void press(Button button) {
    mappedInput = {button, Button::None, button};
    loop();
  }
  void release(Button button) {
    mappedInput = {Button::None, button, Button::None};
    loop();
  }
};
""" + show_prompts + "\nvoid WifiSelectionActivity::loop() {\n" + connecting + loop_states + "  ++listFrames;\n}\n" + r"""
int main() {
  {  // The default answer saves the password, on the release and only once.
    WifiSelectionActivity wifi;
    wifi.showSavePrompt();
    assert(wifi.prompt.headline == "STR_NETWORK_PREFIXHome" && wifi.prompt.ownedStrings[0] == "STR_YES");
    wifi.press(Button::Confirm);
    assert(wifi.completed == 0 && WIFI_STORE.added == 0);
    wifi.release(Button::Confirm);
    assert(wifi.completed == 1 && WIFI_STORE.added == 1);
  }
  {  // "No" and Back both continue without saving.
    WifiSelectionActivity no;
    no.showSavePrompt();
    no.press(Button::NavNext);
    no.release(Button::Confirm);
    WifiSelectionActivity back;
    back.showSavePrompt();
    back.release(Button::Back);
    assert(no.completed == 1 && back.completed == 1 && WIFI_STORE.added == 1);
  }
  for (const Button button : {Button::Confirm, Button::Back}) {
    // The button that leaves the failure screen must not also answer the prompt.
    WifiSelectionActivity wifi;
    wifi.state = WifiSelectionState::CONNECTION_FAILED;
    wifi.usedSavedPassword = true;
    wifi.press(button);
    assert(wifi.state == WifiSelectionState::CONNECTION_FAILED);
    wifi.release(button);
    assert(wifi.state == WifiSelectionState::FORGET_PROMPT && wifi.prompt.isActive() && wifi.scans == 0);
    // The default keeps the network.
    wifi.press(Button::Confirm);
    wifi.release(Button::Confirm);
    assert(wifi.scans == 1 && WIFI_STORE.removed == 0);
  }
  for (const Button button : {Button::Confirm, Button::Back}) {
    // A button held when the join ends must not act on the screen it opens.
    for (const bool joinSucceeds : {true, false}) {
      const int added = WIFI_STORE.added;
      WifiSelectionActivity wifi;
      wifi.state = WifiSelectionState::CONNECTING;
      wifi.joinSucceeds = joinSucceeds;
      wifi.press(button);
      wifi.release(button);
      wifi.mappedInput = {};
      wifi.loop();
      assert(wifi.state == (joinSucceeds ? WifiSelectionState::SAVE_PROMPT : WifiSelectionState::CONNECTION_FAILED));
      assert(wifi.prompt.isActive() == joinSucceeds && wifi.completed == 0 && WIFI_STORE.added == added);
    }
  }
  {  // The list sees no leftover edge after a failure with a typed password.
    WifiSelectionActivity wifi;
    wifi.state = WifiSelectionState::CONNECTION_FAILED;
    wifi.press(Button::Confirm);
    const int before = wifi.listFrames;
    wifi.release(Button::Confirm);
    assert(wifi.state == WifiSelectionState::NETWORK_LIST && !wifi.prompt.isActive() && wifi.listFrames == before);
  }
  {
    WifiSelectionActivity wifi;
    wifi.showForgetPrompt();
    wifi.press(Button::NavNext);
    wifi.release(Button::Confirm);
    assert(wifi.scans == 1 && WIFI_STORE.removed == 1);
  }
}
"""

with tempfile.TemporaryDirectory() as directory:
    source_path = Path(directory) / "wifi_prompts.cpp"
    binary = Path(directory) / "wifi_prompts"
    source_path.write_text(harness)
    subprocess.run(["c++", "-std=c++20", "-Wall", "-Wextra", str(source_path), "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
