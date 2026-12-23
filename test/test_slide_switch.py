"""Check the slide switch actions, including Disabled.

Compiles the production handleSlideSwitch() against small host stubs and checks
that the setting's labels follow the enum order.

Run: python3 test/test_slide_switch.py (requires a C++20 compiler).
"""

from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
main_source = (ROOT / "src/main.cpp").read_text()
settings_header = (ROOT / "src/CrossPointSettings.h").read_text()
settings_list = (ROOT / "src/SettingsList.cpp").read_text()

handler = re.search(r"^void handleSlideSwitch\(\) \{\n.*?^\}\n", main_source, re.M | re.S)[0]
actions = re.search(r"enum SLIDE_SWITCH_ACTION : uint8_t \{.*?\};", settings_header, re.S)[0]
touch_modes = re.search(r"enum TOUCH_READER_CONTROLS\b.*?\};", settings_header, re.S)[0]

# The menu, the web page and the load-time clamp all take the label's position as the saved value.
LABELS = {
    "SLIDE_SWITCH_FRONTLIGHT": "STR_FRONTLIGHT",
    "SLIDE_SWITCH_NIGHT_MODE": "STR_NIGHT_MODE",
    "SLIDE_SWITCH_TOUCH_CONTROLS": "STR_TOUCH_READER_CONTROLS",
    "SLIDE_SWITCH_DISABLED": "STR_DISABLED",
}
row = re.search(r"choice\(StrId::STR_SLIDE_SWITCH,.*?LABELS<(.*?)>", settings_list, re.S)[1]
values = {name: int(value) for name, value in re.findall(r"(SLIDE_SWITCH_\w+) = (\d+)", actions)}
assert re.findall(r"StrId::(\w+)", row) == [LABELS[name] for name in sorted(values, key=values.get)]
# Saved settings store these numbers.
assert [values[name] for name in LABELS] == [0, 1, 2, 3]

harness = (
    r"""
#undef NDEBUG
#include <cassert>
#include <cstdint>
#include <initializer_list>

#define LOG_INF(...)

struct CrossPointSettings {
"""
    + actions
    + touch_modes
    + r"""
  uint8_t slideSwitchAction = SLIDE_SWITCH_DISABLED;
  uint8_t frontlightOn = 0;
  uint8_t screenInverted = 0;
  uint8_t touchReaderControls = TOUCH_READER_ON;
  int saves = 0;
  void saveToFile() { saves++; }
} SETTINGS;

struct {
  bool on = false;
  bool hasToggleSwitch() const { return true; }
  bool isToggleSwitchOn() const { return on; }
} gpio;

struct {
  bool on = false;
  int writes = 0;
  bool present() const { return true; }
  bool isOn() const { return on; }
  void setOn(bool value) {
    on = value;
    writes++;
  }
} Frontlight;

struct {
  int updates = 0;
  void requestUpdate() { updates++; }
} activityManager;

"""
    + handler
    + r"""
using S = CrossPointSettings;

void setAll(bool on) {
  Frontlight.on = on;
  SETTINGS.frontlightOn = on;
  SETTINGS.screenInverted = on;
  SETTINGS.touchReaderControls = on ? S::TOUCH_READER_ON : S::TOUCH_READER_OFF;
}

bool light() {
  assert(Frontlight.on == (SETTINGS.frontlightOn != 0));
  return Frontlight.on;
}
bool night() { return SETTINGS.screenInverted; }
bool touch() { return SETTINGS.touchReaderControls != S::TOUCH_READER_OFF; }

void clearCounts() { SETTINGS.saves = Frontlight.writes = activityManager.updates = 0; }
bool nothingHappened() { return !SETTINGS.saves && !Frontlight.writes && !activityManager.updates; }

int main() {
  // Disabled at boot and on each move: no state change, save or repaint.
  for (const bool state : {false, true}) {
    setAll(state);
    for (const bool position : {true, false, true}) {
      gpio.on = position;
      handleSlideSwitch();
      assert(nothingHappened());
      assert(light() == state && night() == state && touch() == state);
    }
  }

  // Leaving Disabled applies a position that changed while it was selected, once,
  // and only to the chosen function.
  for (const uint8_t action : {S::SLIDE_SWITCH_FRONTLIGHT, S::SLIDE_SWITCH_NIGHT_MODE, S::SLIDE_SWITCH_TOUCH_CONTROLS}) {
    for (const bool position : {true, false}) {
      SETTINGS.slideSwitchAction = S::SLIDE_SWITCH_DISABLED;
      gpio.on = !position;
      handleSlideSwitch();
      setAll(!position);
      clearCounts();
      gpio.on = position;
      handleSlideSwitch();
      assert(nothingHappened());

      SETTINGS.slideSwitchAction = action;
      handleSlideSwitch();
      handleSlideSwitch();
      assert(SETTINGS.saves == 1 && activityManager.updates == 1);
      assert(light() == (action == S::SLIDE_SWITCH_FRONTLIGHT ? position : !position));
      assert(night() == (action == S::SLIDE_SWITCH_NIGHT_MODE ? position : !position));
      assert(touch() == (action == S::SLIDE_SWITCH_TOUCH_CONTROLS ? position : !position));
      clearCounts();
    }
  }
}
"""
)

with tempfile.TemporaryDirectory() as directory:
    source = Path(directory) / "slide_switch.cpp"
    binary = Path(directory) / "slide_switch"
    source.write_text(harness)
    subprocess.run(["c++", "-std=c++20", "-Wall", "-Werror", str(source), "-o", str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
print("Slide switch regression checks passed")
