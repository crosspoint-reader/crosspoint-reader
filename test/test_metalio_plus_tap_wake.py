"""Run with python3 test/test_metalio_plus_tap_wake.py and a host C++ compiler."""

from pathlib import Path
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[1]
hal = (ROOT / "lib/hal/HalPowerManager.cpp").read_text()
app = (ROOT / "src/main.cpp").read_text()
trigger = "enum class SleepTrigger" + app.split("enum class SleepTrigger", 1)[1].split(";", 1)[0] + ";"
entry = app.split('LOG_DBG("MAIN", "Entering deep sleep");', 1)[1].split("\n}", 1)[0]
entry = entry[entry.index("\n") :]
input_dispatch = "  const bool awaitingClickWindow" + app.split("  const bool awaitingClickWindow", 1)[1].split(
    "  // A completed long hold", 1
)[0]
sleep = "void HalPowerManager::startDeepSleep(" + hal.split(
    "void HalPowerManager::startDeepSleep(", 1
)[1].split("\n}\n", 1)[0] + "\n}\n"
standby = "bool sleepUntilMetalioPowerTap()" + hal.split(
    "bool sleepUntilMetalioPowerTap()", 1
)[1].split("\n}\n", 1)[0] + "\n}\n"

harness = r"""
#include <cassert>
#include <cstdint>
#include <initializer_list>

#define FREEINK_DEVICE_METALIO_EINK4_PLUS 1
#define SOC_PM_SUPPORT_EXT1_WAKEUP 1
#define LOG_DBG(...) ((void)0)
#define LOG_ERR(...) ((void)0)

enum class End { PowerOff, Restart, DeepSleep, NoSleep };
struct HalGPIO {
  enum { BTN_POWER, BTN_DOWN };
  bool powerDown = false;
  unsigned long heldMs = 0;
  bool isPressed(int button) const { return button == BTN_POWER && powerDown; }
  unsigned long getPowerButtonHeldTime() const { return heldMs; }
  void prepareForDeepSleep() {}
  [[noreturn]] void restartFromTapWake() const { throw End::Restart; }
} gpio;
struct HalPowerManager {
  void sleepOnExpanderKey() const { throw End::DeepSleep; }
  void startDeepSleep(HalGPIO&, bool, bool tapToWake = false) const;
} powerManager;
struct CrossPointSettings {
  enum SHORT_PWRBTN { IGNORE, SLEEP } shortPwrBtn = SLEEP;
} SETTINGS;
struct PowerButtonInput { static constexpr unsigned LONG_PRESS_MS = 400; };
struct PowerButtonClickInput { static constexpr unsigned MAX_CLICK_HOLD_MS = 300; };
struct {
  bool powerSleepRequested() const { return gpio.heldMs > 10; }
  bool wasShortPowerReleased() const { return !gpio.powerDown && gpio.heldMs <= PowerButtonInput::LONG_PRESS_MS; }
} mappedInputManager;

constexpr int ESP_OK = 0, ESP_ERR_SLEEP_REJECT = 1, ESP_EXT1_WAKEUP_ANY_LOW = 0;
constexpr int HIGH = 1, LOW = 0, INPUT_PULLUP = 1, OUTPUT = 2;
using gpio_num_t = int;
constexpr int XTEINK_C3_GPIO13 = 13;
void gpio_hold_dis(int) {}
void gpio_hold_en(int) {}
void pinMode(int, int) {}
void digitalWrite(int, int) {}
bool edgeBeforeSleep = false, powerAlreadyDown = false;
int inputReads = 0;
int digitalRead(int) { return edgeBeforeSleep ? LOW : HIGH; }
void delay(unsigned long) {}
unsigned long millis() { return 1000; }
struct { void setOn(bool) {} } Frontlight;
namespace BoardConfig {
struct { struct { int8_t latch0 = -1, latch1 = -1; } power; } ACTIVE;
bool isMetalioEInk4Plus() { return true; }
}

int wakeCount = 0, disarmCount = 0;
bool refuseSleep = false;
int esp_sleep_enable_ext1_wakeup_io(uint64_t, int) { return ESP_OK; }
int esp_sleep_disable_ext1_wakeup_io(uint64_t) { ++disarmCount; return ESP_OK; }
int esp_light_sleep_start() { ++wakeCount; return refuseSleep ? ESP_ERR_SLEEP_REJECT : ESP_OK; }

namespace freeink {
struct PowerManager {
  static void powerDownRailsForSleep() {}
  static void armPowerButtonWakeup() {}
  static void deepSleep() { throw End::DeepSleep; }
  static void deepSleepUntilPowerButton() { throw End::DeepSleep; }
};
namespace metalioplus {
constexpr int EXPANDER_INT_GPIO = 2, PIN_POWER_KEY = 15, PIN_VOLUME_UP = 8;
constexpr int PIN_MOTOR = 3, PIN_AMP_ENABLE = 4;
bool setOutputs(uint16_t, uint16_t) { return true; }
bool readInputs(uint16_t& state) {
  ++inputReads;
  state = 0xffff;
  if (!refuseSleep && wakeCount == 1) state &= ~(1u << PIN_VOLUME_UP);
  if ((!refuseSleep && wakeCount == 2) || powerAlreadyDown || (edgeBeforeSleep && inputReads >= 2)) {
    state &= ~(1u << PIN_POWER_KEY);
  }
  return true;
}
void powerOff() { throw End::PowerOff; }
}
}
"""

tests = r"""
void enterDeepSleep(SleepTrigger trigger) {
  constexpr bool wakeOnHeldButton = false;
  ENTRY
}
void dispatch(bool powerDoubleClickEnabled) {
  constexpr unsigned long allowSleepAt = 0;
  DISPATCH
}
End attempt(SleepTrigger trigger) {
  try { enterDeepSleep(trigger); } catch (End end) { return end; }
  return End::NoSleep;
}
End press(bool down, unsigned long heldMs) {
  gpio.powerDown = down;
  gpio.heldMs = heldMs;
  try { dispatch(false); } catch (End end) { return end; }
  return End::NoSleep;
}

int main() {
  assert(press(true, 60) == End::NoSleep);
  assert(press(false, 60) == End::Restart && wakeCount == 2 && disarmCount == 1);
  assert(press(true, 401) == End::PowerOff && wakeCount == 2);
  assert(attempt(SleepTrigger::IdleTimeout) == End::PowerOff && wakeCount == 2);
  SETTINGS.shortPwrBtn = CrossPointSettings::IGNORE;
  assert(attempt(SleepTrigger::PowerClick) == End::PowerOff && wakeCount == 2);
  SETTINGS.shortPwrBtn = CrossPointSettings::SLEEP;
  wakeCount = 0;
  powerAlreadyDown = true;
  assert(attempt(SleepTrigger::PowerClick) == End::Restart && wakeCount == 0 && disarmCount == 2);
  powerAlreadyDown = false;
  edgeBeforeSleep = true;
  inputReads = 0;
  assert(attempt(SleepTrigger::PowerClick) == End::Restart && wakeCount == 0 && disarmCount == 3);
  edgeBeforeSleep = false;
  refuseSleep = true;
  assert(attempt(SleepTrigger::PowerClick) == End::PowerOff && wakeCount == 3 && disarmCount == 4);

}
"""

with tempfile.TemporaryDirectory() as directory:
    source = Path(directory) / "tap_wake.cpp"
    output = Path(directory) / "tap_wake"
    fixture = tests.replace("ENTRY", entry).replace("DISPATCH", input_dispatch)
    source.write_text(harness + standby + sleep + trigger + fixture)
    subprocess.run(["c++", "-std=c++20", str(source), "-o", str(output)], check=True)
    subprocess.run([str(output)], check=True)
