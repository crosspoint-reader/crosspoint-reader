#include <BatteryMonitor.h>
#include <HalGPIO.h>
#include <Logging.h>
#include <PowerManager.h>
#include <Preferences.h>
#include <SPI.h>
#include <XteinkDetect.h>
#include <esp_sleep.h>

#if FREEINK_DEVICE_LILYGO
#include <BoardT5S3.h>
#endif

// Global HalGPIO instance
HalGPIO gpio;

namespace {
constexpr char HW_NAMESPACE[] = "cphw";
constexpr char NVS_KEY_DEV_OVERRIDE[] = "dev_ovr";  // 0=auto, 1=x4, 2=x3
constexpr char NVS_KEY_DEV_CACHED[] = "dev_det";    // 0=unknown, 1=x4, 2=x3

enum class NvsDeviceValue : uint8_t { Unknown = 0, X4 = 1, X3 = 2 };

NvsDeviceValue readNvsDeviceValue(const char* key, NvsDeviceValue defaultValue) {
  Preferences prefs;
  if (!prefs.begin(HW_NAMESPACE, true)) {
    return defaultValue;
  }
  const uint8_t raw = prefs.getUChar(key, static_cast<uint8_t>(defaultValue));
  prefs.end();
  if (raw > static_cast<uint8_t>(NvsDeviceValue::X3)) {
    return defaultValue;
  }
  return static_cast<NvsDeviceValue>(raw);
}

void writeNvsDeviceValue(const char* key, NvsDeviceValue value) {
  Preferences prefs;
  if (!prefs.begin(HW_NAMESPACE, false)) {
    return;
  }
  prefs.putUChar(key, static_cast<uint8_t>(value));
  prefs.end();
}

HalGPIO::DeviceType nvsToDeviceType(NvsDeviceValue value) {
  return value == NvsDeviceValue::X3 ? HalGPIO::DeviceType::X3 : HalGPIO::DeviceType::X4;
}

HalGPIO::DeviceType detectDeviceTypeWithFingerprint() {
  // Explicit override for recovery/support:
  // 0 = auto, 1 = force X4, 2 = force X3
  const NvsDeviceValue overrideValue = readNvsDeviceValue(NVS_KEY_DEV_OVERRIDE, NvsDeviceValue::Unknown);
  if (overrideValue == NvsDeviceValue::X3 || overrideValue == NvsDeviceValue::X4) {
    LOG_INF("HW", "Device override active: %s", overrideValue == NvsDeviceValue::X3 ? "X3" : "X4");
    return nvsToDeviceType(overrideValue);
  }

  const NvsDeviceValue cachedValue = readNvsDeviceValue(NVS_KEY_DEV_CACHED, NvsDeviceValue::Unknown);
  if (cachedValue == NvsDeviceValue::X3 || cachedValue == NvsDeviceValue::X4) {
    LOG_INF("HW", "Using cached device type: %s", cachedValue == NvsDeviceValue::X3 ? "X3" : "X4");
    return nvsToDeviceType(cachedValue);
  }

  // No cache yet: use FreeInk's canonical two-pass X3 fingerprint and persist
  // only confirmed results. Inconclusive probes deliberately remain uncached.
  uint8_t score1 = 0;
  uint8_t score2 = 0;
  const freeink::XteinkVerdict verdict = freeink::detectXteinkVerdict(&score1, &score2);
  LOG_INF("HW", "Xteink probe scores: pass1=%u pass2=%u verdict=%u", score1, score2, static_cast<unsigned>(verdict));

  if (verdict == freeink::XteinkVerdict::X3Confirmed) {
    writeNvsDeviceValue(NVS_KEY_DEV_CACHED, NvsDeviceValue::X3);
    return HalGPIO::DeviceType::X3;
  }

  if (verdict == freeink::XteinkVerdict::X4Confirmed) {
    writeNvsDeviceValue(NVS_KEY_DEV_CACHED, NvsDeviceValue::X4);
    return HalGPIO::DeviceType::X4;
  }

  // Conservative fallback for first boot with inconclusive probes.
  return HalGPIO::DeviceType::X4;
}

}  // namespace

void HalGPIO::begin() {
#if FREEINK_MCU_C3
  _deviceType = detectDeviceTypeWithFingerprint();
  BoardConfig::selectDevice(deviceIsX3() ? BoardConfig::Board::XteinkX3 : BoardConfig::Board::XteinkX4);

  // Resolve the per-batch controller before SPI owns the display pins. FreeInk
  // checks the OEM hw_calib/screenType value first, then falls back to its
  // two-pass display-bus probe. X3's facade keys panel selection off the sibling
  // board profile, so preserve a detected UC8279 through setDisplayX3().
  freeink::applyXteinkDisplayController();
  if (deviceIsX3() && BoardConfig::ACTIVE.displayController == BoardConfig::DisplayController::UC8279) {
    BoardConfig::selectDevice(BoardConfig::Board::XteinkX3Uc8279);
  }

  SPI.begin(EPD_SCLK, SPI_MISO, EPD_MOSI, EPD_CS);

  if (deviceIsX4()) {
    pinMode(BAT_GPIO0, INPUT);
    pinMode(UART0_RXD, INPUT);
  }
#else
  _deviceType = DeviceType::X4;
#endif
  if (BoardConfig::ACTIVE.usbDetect >= 0 && !BoardConfig::ACTIVE.usbDetectActiveHigh) {
    pinMode(BoardConfig::ACTIVE.usbDetect, INPUT_PULLUP);
  }
  inputMgr.begin();
#if FREEINK_DEVICE_LILYGO
  // T5S3 IO48 key sits behind the PCA9535 expander. Mirrors BoardT5S3::begin(), which also
  // re-inits I2C/SPI and is unsafe to call here. inputMgr.begin() has started Wire.
  if (BoardConfig::ACTIVE.board == BoardConfig::Board::LilyGoT5S3) {
    BoardT5S3::setPca9535PinMode(PCA9535_IO12_BUTTON, INPUT);
    InputManager::setButtonHook(
        []() -> uint8_t { return BoardT5S3::readButton() ? static_cast<uint8_t>(1U << InputManager::BTN_DOWN) : 0; });
  }
#endif
}

bool HalGPIO::injectTouch(const float nx, const float ny, const uint16_t holdMs) {
  if (injTouchPending_ || injTouchDown_) return false;
  injTouchX_ = nx;
  injTouchY_ = ny;
  injTouchHoldMs_ = holdMs;
  injTouchPending_ = true;
  return true;
}

void HalGPIO::updateInjectedTouch() {
  injTouchDownEdge_ = injTouchReleaseEdge_ = injTouchTapEdge_ = injTouchLongEdge_ = false;
  const unsigned long now = millis();
  if (injTouchPending_) {
    injTouchPending_ = false;
    injTouchDown_ = injTouchDownEdge_ = true;
    injTouchLongFired_ = false;
    injTouchSuppressed_ = false;
    injTouchDownSinceMs_ = now;
    return;
  }
  if (!injTouchDown_) return;
  const unsigned long held = now - injTouchDownSinceMs_;
  if (!injTouchLongFired_ && held >= INJ_TOUCH_LONG_PRESS_MS) {
    injTouchLongFired_ = injTouchLongEdge_ = true;
    return;
  }
  if (held >= injTouchHoldMs_) {
    injTouchDown_ = false;
    injTouchReleaseEdge_ = !injTouchSuppressed_;
    injTouchTapEdge_ = !injTouchLongFired_ && !injTouchSuppressed_;
    injTouchLastHeldMs_ = held;
    injTouchHeldValid_ = true;
  }
}

void HalGPIO::update() {
  inputMgr.update();
  if (inputMgr.wasTouchPressed()) injTouchHeldValid_ = false;  // a real touch reports its own time
  updateInjectedTouch();
  // Synthetic press: down for at least one frame, released once its hold time has run.
  injPressed_ = 0;
  injReleased_ = 0;
  if (injDown_) {
    injHeldMs_ = millis() - injDownSinceMs_;
    if (injReleaseDue_ || injHoldMs_ == 0) {
      injReleased_ = injDown_;
      injDown_ = 0;
      injReleaseDue_ = false;
    } else if (injHoldMs_ > 0 && injHeldMs_ >= injHoldMs_) {
      // A hold stays down for one more update once its time has run, so handlers see a frame
      // that is both pressed and at the full hold time (wasLongPressed at exactly the threshold).
      injReleaseDue_ = true;
    }
  } else if (injCount_ > 0) {
    const InjectedPress next = injQueue_[injHead_];
    injPressed_ = injDown_ = static_cast<uint8_t>(1u << next.button);
    injDownSinceMs_ = millis();
    injHoldMs_ = next.holdMs;
    injHeldMs_ = 0;
    injReleaseDue_ = false;
    injHead_ = static_cast<uint8_t>((injHead_ + 1) % INJECT_QUEUE_SIZE);
    injCount_--;
  }
  const uint8_t pageButtons = inputMgr.capacitivePageButtonMask();
  capacitivePagePressedMask = pageButtons & ~previousCapacitivePageButtons;
  capacitivePageReleasedMask = previousCapacitivePageButtons & ~pageButtons;
  capacitivePagePressed = capacitivePagePressedMask != 0;
  previousCapacitivePageButtons = pageButtons;
  const bool connected = isUsbConnected();
  usbStateChanged = (connected != lastUsbConnected);
  lastUsbConnected = connected;
}

bool HalGPIO::injectPress(const uint8_t buttonIndex, const uint16_t holdMs) {
  if (buttonIndex > BTN_POWER || injCount_ >= INJECT_QUEUE_SIZE) return false;
  injQueue_[(injHead_ + injCount_) % INJECT_QUEUE_SIZE] = {buttonIndex, holdMs};
  injCount_++;
  return true;
}

bool HalGPIO::wasUsbStateChanged() const { return usbStateChanged; }

bool HalGPIO::isPressed(uint8_t buttonIndex) const {
  return (injDown_ >> buttonIndex & 1) || inputMgr.isPressed(buttonIndex);
}

void HalGPIO::prepareForDeepSleep() {
  if (!inputMgr.prepareForDeepSleep()) LOG_ERR("GPIO", "Failed to put touch controller to sleep");
}

bool HalGPIO::wasPressed(uint8_t buttonIndex) const {
  return (injPressed_ >> buttonIndex & 1) || inputMgr.wasPressed(buttonIndex);
}

bool HalGPIO::wasAnyPressed() const { return injPressed_ || inputMgr.wasAnyPressed(); }

bool HalGPIO::anyButtonDownRaw() { return inputMgr.getState() != 0; }

bool HalGPIO::wasReleased(uint8_t buttonIndex) const {
  return (injReleased_ >> buttonIndex & 1) || inputMgr.wasReleased(buttonIndex);
}

bool HalGPIO::wasAnyReleased() const { return injReleased_ || inputMgr.wasAnyReleased(); }

bool HalGPIO::rawInputActive() {
  if (inputMgr.isPowerButtonPhysicallyPressed()) return true;
#if FREEINK_DEVICE_LILYGO
  if (BoardConfig::ACTIVE.board == BoardConfig::Board::LilyGoT5S3 && BoardT5S3::readButton()) return true;
#endif
  // On the Xteink ladder these fields are button indices (0..5), not GPIOs. Read as pins they hit
  // GPIO0..5, some of which idle LOW, and report a press that never ends.
  if (BoardConfig::ACTIVE.inputStyle != BoardConfig::InputStyle::XteinkAdcLadder) {
    const int8_t pins[] = {BoardConfig::ACTIVE.input.back, BoardConfig::ACTIVE.input.confirm,
                           BoardConfig::ACTIVE.input.left, BoardConfig::ACTIVE.input.right,
                           BoardConfig::ACTIVE.input.up,   BoardConfig::ACTIVE.input.down};
    for (const int8_t pin : pins) {
      if (pin >= 0 && digitalRead(pin) == LOW) return true;
    }
  }
  return inputMgr.isAdcLadderPhysicallyPressed();
}

unsigned long HalGPIO::getHeldTime() const {
  // An injected press reports its own hold time, not that of the last real press: a tap would
  // otherwise read as a long press.
  if (injDown_ || injReleased_) return injHeldMs_;
  return inputMgr.getHeldTime();
}

unsigned long HalGPIO::getPowerButtonHeldTime() const {
  // An injected Power press reports its own hold time, as getHeldTime() does.
  if (((injDown_ | injReleased_) >> BTN_POWER) & 1) return injHeldMs_;
  return inputMgr.getPowerButtonHeldTime();
}

bool HalGPIO::hasTouch() const { return inputMgr.hasTouch(); }

bool HalGPIO::hasHomeKey() const { return BoardConfig::hasHomeKey(); }

bool HalGPIO::wasHomeKeyPressed() const { return inputMgr.wasHomeKeyPressed(); }

bool HalGPIO::wasHomeKeyTapped() const { return inputMgr.wasHomeKeyTapped(); }

bool HalGPIO::hasToggleSwitch() const { return inputMgr.hasToggleSwitch(); }

bool HalGPIO::isToggleSwitchOn() const { return inputMgr.isToggleSwitchOn(); }

bool HalGPIO::wasHomeKeyLongPressed() const { return inputMgr.wasHomeKeyLongPressed(); }

bool HalGPIO::wasTouchTap(float& nx, float& ny) const {
  if (injTouchTapEdge_) {
    nx = injTouchX_;
    ny = injTouchY_;
    return true;
  }
  return inputMgr.wasTouchTap(nx, ny);
}

bool HalGPIO::wasTouchDown(float& nx, float& ny) const {
  if (injTouchDownEdge_) {
    nx = injTouchX_;
    ny = injTouchY_;
    return true;
  }
  return inputMgr.wasTouchPressedAt(nx, ny);
}

bool HalGPIO::wasTouchReleased() const { return injTouchReleaseEdge_ || inputMgr.wasTouchReleased(); }

bool HalGPIO::isTouchTapCandidate(float& nx, float& ny, unsigned long& heldMs) const {
  if (injTouchDown_) {
    nx = injTouchX_;
    ny = injTouchY_;
    heldMs = millis() - injTouchDownSinceMs_;
    return !injTouchLongFired_ && !injTouchSuppressed_;
  }
  return inputMgr.isTouchTapCandidate(nx, ny, heldMs);
}

bool HalGPIO::isTouchHeldAt(float& nx, float& ny) const {
  if (injTouchDown_) {
    nx = injTouchX_;
    ny = injTouchY_;
    return !injTouchSuppressed_;
  }
  return inputMgr.isTouchHeldAt(nx, ny);
}

bool HalGPIO::wasTouchLongPress(float& nx, float& ny) const {
  if (injTouchLongEdge_) {
    nx = injTouchX_;
    ny = injTouchY_;
    return true;
  }
  return inputMgr.wasTouchLongPress(nx, ny);
}

void HalGPIO::suppressTouchContact() {
  if (injTouchDown_) injTouchSuppressed_ = true;
  inputMgr.suppressTouchContact();
}

unsigned long HalGPIO::lastTouchHeldMs() const {
  return injTouchHeldValid_ ? injTouchLastHeldMs_ : inputMgr.lastTouchHeldMs();
}

bool HalGPIO::wasSwipe(float& nxStart, float& nyStart, float& nxEnd, float& nyEnd) const {
  return inputMgr.wasSwipe(nxStart, nyStart, nxEnd, nyEnd);
}

bool HalGPIO::wasTouchActivity() const {
  return injTouchDownEdge_ || injTouchReleaseEdge_ || inputMgr.wasTouchActivity();
}

void HalGPIO::setSharedConfirmPowerShortPressEmitsPower(const bool enabled) {
  InputManager::setSharedConfirmPowerShortPressEmitsPower(enabled);
}

bool HalGPIO::hasEdgeSideButtons() const {
  return BoardConfig::ACTIVE.board == BoardConfig::Board::XteinkX3 ||
         BoardConfig::ACTIVE.board == BoardConfig::Board::XteinkX3Uc8279 ||
         BoardConfig::ACTIVE.board == BoardConfig::Board::XteinkX4Pro ||
         BoardConfig::ACTIVE.board == BoardConfig::Board::XteinkX4Classic;
}

bool HalGPIO::isXteinkDevice() const {
  return BoardConfig::ACTIVE.board == BoardConfig::Board::XteinkX3 ||
         BoardConfig::ACTIVE.board == BoardConfig::Board::XteinkX3Uc8279 ||
         BoardConfig::ACTIVE.board == BoardConfig::Board::XteinkX4;
}

bool HalGPIO::verifyPowerButtonWakeup() {
  // M5Paper v1.1: the classic ESP32's reset-to-setup() latency exceeds a normal
  // wheel click, so a click wake is always released before this samples and
  // verification would re-sleep on every wake. Its wheel has hard external
  // pull-ups, so the ghost-wake debounce this implements is not needed.
  if (BoardConfig::isPaperMono() || BoardConfig::isM5PaperV11() || BoardConfig::ACTIVE.input.power < 0) {
    return true;
  }

  constexpr unsigned long POWER_WAKE_STABILITY_MS = 10;
  const bool heldAtFirstSample = inputMgr.isPowerButtonPhysicallyPressed();
  const unsigned long sampleStart = millis();
  inputMgr.update();
  while (millis() - sampleStart < POWER_WAKE_STABILITY_MS || inputMgr.isDebouncePending()) {
    delay(1);
    inputMgr.update();
  }
  return heldAtFirstSample && inputMgr.isPowerButtonPhysicallyPressed();
}

bool HalGPIO::isUsbConnected() const {
  if (!deviceIsX3() && BoardConfig::ACTIVE.usbDetect >= 0) {
    return digitalRead(BoardConfig::ACTIVE.usbDetect) == (BoardConfig::ACTIVE.usbDetectActiveHigh ? HIGH : LOW);
  }
  // X3 uses GPIO20 for I2C, not USB detection. Boards without a digital
  // USB-detect line (e.g. Sticky, whose PWR_IN_VOLT is an analog
  // divider): infer external power from charging state instead. BatteryMonitor
  // picks the board's best source — charger IC status, gauge Current() sign, or
  // a /STAT pin — and reports false on boards with no battery telemetry at all.
  // A charger IC that reports its input rail (BQ25896, SGM41562, M5 PMIC)
  // answers directly; otherwise infer from charging state, where charge
  // termination at 100% reads as "not connected".
  static const BatteryMonitor battery;
  bool known = false;
  const bool present = battery.isExternalPowerPresent(&known);
  if (known) return present;
  return battery.isCharging();
}

bool HalGPIO::coldBootImpliesPowerButton() const {
  // Xteink-style power topology: the power button energizes the rail until
  // firmware latches it, so a no-USB POWERON can only be a still-held button
  // boot, and plugging USB into an off device should charge-sleep, not boot.
  // Everything else boots on any cold boot: boards with no USB detection at
  // all (M5Paper v1.1, PaperColor, Murphy, de-link) would misread USB and
  // post-flash boots as battery button boots, and STAT-only boards like the
  // EEGO A4 misread them the same way once the charger terminates at 100%
  // (STAT inactive reads as "no USB").
  // The Metalio sleeps powered off, and its power-switch chip only turns the board on from the
  // power button, so a no-USB POWERON is that button too.
  return isXteinkDevice() || BoardConfig::isPaperMono() || BoardConfig::isSticky() || BoardConfig::isMetalioEInk4();
}

HalGPIO::WakeupReason HalGPIO::getWakeupReason() const {
  const auto wakeupCause = esp_sleep_get_wakeup_cause();
  const auto resetReason = esp_reset_reason();

  const bool usbConnected = isUsbConnected();

  if (resetReason == ESP_RST_DEEPSLEEP &&
      (wakeupCause == ESP_SLEEP_WAKEUP_GPIO || wakeupCause == ESP_SLEEP_WAKEUP_EXT1)) {
    return WakeupReason::PowerButton;
  }
  if (wakeupCause == ESP_SLEEP_WAKEUP_UNDEFINED && resetReason == ESP_RST_POWERON && !usbConnected &&
      coldBootImpliesPowerButton()) {
    return WakeupReason::PowerButton;
  }
  if (wakeupCause == ESP_SLEEP_WAKEUP_UNDEFINED && resetReason == ESP_RST_UNKNOWN && usbConnected) {
    return WakeupReason::AfterFlash;
  }
  if (wakeupCause == ESP_SLEEP_WAKEUP_UNDEFINED && resetReason == ESP_RST_POWERON && usbConnected) {
    return WakeupReason::AfterUSBPower;
  }
  return WakeupReason::Other;
}
