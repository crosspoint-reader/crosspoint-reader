#pragma once

#include <Arduino.h>
#include <InputManager.h>

// Display SPI pins (custom pins for XteinkX4, not hardware SPI defaults)
#define EPD_SCLK 8   // SPI Clock
#define EPD_MOSI 10  // SPI MOSI (Master Out Slave In)
#define EPD_CS 21    // Chip Select
#define EPD_DC 4     // Data/Command
#define EPD_RST 5    // Reset
#define EPD_BUSY 6   // Busy

#define SPI_MISO 7  // SPI MISO, shared between SD card and display (Master In Slave Out)

#define BAT_GPIO0 0  // Battery voltage

#define UART0_RXD 20  // Used for USB connection detection

// Xteink X3 Hardware
#define X3_I2C_SDA 20
#define X3_I2C_SCL 0
#define X3_I2C_FREQ 400000

// TI BQ27220 Fuel gauge I2C
#define I2C_ADDR_BQ27220 0x55  // Fuel gauge I2C address
#define BQ27220_SOC_REG 0x2C   // StateOfCharge() command code (%)
#define BQ27220_CUR_REG 0x0C   // Current() command code (signed mA)
#define BQ27220_VOLT_REG 0x08  // Voltage() command code (mV)

// Analog DS3231 RTC I2C
#define I2C_ADDR_DS3231 0x68  // RTC I2C address
#define DS3231_SEC_REG 0x00   // Seconds command code (BCD)

// QST QMI8658 IMU I2C
#define I2C_ADDR_QMI8658 0x6B        // IMU I2C address
#define I2C_ADDR_QMI8658_ALT 0x6A    // IMU I2C fallback address
#define QMI8658_WHO_AM_I_REG 0x00    // WHO_AM_I command code
#define QMI8658_WHO_AM_I_VALUE 0x05  // WHO_AM_I expected value

class HalGPIO {
#if CROSSPOINT_EMULATED == 0
  InputManager inputMgr;
#endif

  bool lastUsbConnected = false;
  bool usbStateChanged = false;
  uint8_t previousCapacitivePageButtons = 0;
  bool capacitivePagePressed = false;
  uint8_t capacitivePagePressedMask = 0;   // cover page keys that went down this update
  uint8_t capacitivePageReleasedMask = 0;  // cover page keys that went up this update

 public:
  enum class DeviceType : uint8_t { X4, X3 };

 private:
  // injectPress() state. Presses wait in a small FIFO (drained one per press+release cycle); the
  // rest are button bitmasks for the current update().
  struct InjectedPress {
    uint8_t button = 0;
    uint16_t holdMs = 0;  // 0: a tap, released on the next update()
  };
  static constexpr uint8_t INJECT_QUEUE_SIZE = 16;
  InjectedPress injQueue_[INJECT_QUEUE_SIZE] = {};
  uint8_t injHead_ = 0;
  uint8_t injCount_ = 0;
  uint8_t injDown_ = 0;
  uint8_t injPressed_ = 0;
  uint8_t injReleased_ = 0;
  // The press in flight: when it went down, how long it stays down, and its hold time as of the
  // last update() (kept through the release frame, which is when handlers read it).
  unsigned long injDownSinceMs_ = 0;
  uint16_t injHoldMs_ = 0;
  unsigned long injHeldMs_ = 0;
  // injectTouch() state: a touch waiting to go down, the one that is down, and this update()'s edges.
  // InputManager::TOUCH_LONG_PRESS_MS, which is private.
  static constexpr unsigned long INJ_TOUCH_LONG_PRESS_MS = 500;
  bool injTouchPending_ = false;
  bool injTouchDown_ = false;
  bool injTouchDownEdge_ = false;
  bool injTouchReleaseEdge_ = false;
  bool injTouchTapEdge_ = false;
  bool injTouchLongEdge_ = false;
  bool injTouchLongFired_ = false;
  // suppressTouchContact() during the touch: like a real contact, it reports no hold or release.
  bool injTouchSuppressed_ = false;
  float injTouchX_ = 0.0f;
  float injTouchY_ = 0.0f;
  uint16_t injTouchHoldMs_ = 0;
  unsigned long injTouchDownSinceMs_ = 0;
  unsigned long injTouchLastHeldMs_ = 0;
  bool injTouchHeldValid_ = false;
  void updateInjectedTouch();
  // The hold time has run; the press is released on the next update().
  bool injReleaseDue_ = false;

  DeviceType _deviceType = DeviceType::X4;

 public:
  HalGPIO() = default;

  // Inline device type helpers for cleaner downstream checks
  inline bool deviceIsX3() const { return _deviceType == DeviceType::X3; }
  inline bool deviceIsX4() const { return _deviceType == DeviceType::X4; }
  bool isXteinkDevice() const;

  // True when the board's page buttons sit on the left/right screen edges
  // (X3, X4 Pro) rather than an off-screen vertical rocker. Drives side-hint
  // placement and the flipped large-step direction in selection activities.
  // Keyed off the active BoardConfig profile, not the X3/X4 runtime detection.
  bool hasEdgeSideButtons() const;

  // Start button GPIO and setup SPI for screen and SD card
  void begin();
  void prepareForDeepSleep();

  // Button input methods
  void update();
  // Queue one synthetic press+release of a button (serial CMD:PRESS / CMD:HOLD in debug builds).
  // holdMs 0 is a tap: down for one update() and released on the next, so short-press handlers
  // see it like a real one. Otherwise the button stays down that long and reports its hold time,
  // so long-press and key-repeat handlers fire. Returns false (dropped) when the queue is full.
  bool injectPress(uint8_t buttonIndex, uint16_t holdMs = 0);
  // One synthetic touch (serial CMD:TAP / CMD:TOUCHHOLD in debug builds) at (nx, ny), normalized in
  // the panel's native frame like real touches. Down on the next update(), released once holdMs has
  // run: under 500 ms it is a tap, longer it fires a long press first, as the SDK classifies them.
  // Returns false while another synthetic touch is still pending or down.
  bool injectTouch(float nx, float ny, uint16_t holdMs = 0);
  bool isPressed(uint8_t buttonIndex) const;
  bool isPowerButtonPhysicallyPressed() const {
#if CROSSPOINT_EMULATED == 0
    return inputMgr.isPowerButtonPhysicallyPressed();
#else
    return isPressed(BTN_POWER);
#endif
  }
  bool wasPressed(uint8_t buttonIndex) const;
  bool wasAnyPressed() const;
  // Live pin read, independent of update()/debounce state. Long background steps (cover
  // thumbnail generation) run without ticking update(), so the cached button state is stale
  // there; this lets them notice a press and bail out. Does not consume edges -- the normal
  // update()/wasPressed() path still sees the press afterwards.
  bool anyButtonDownRaw();
  bool wasReleased(uint8_t buttonIndex) const;
  bool wasAnyReleased() const;
  unsigned long getHeldTime() const;
  unsigned long getPowerButtonHeldTime() const;
  // True when any button contact is closed right now, read straight from the
  // hardware (Xteink ADC ladder off its idle rail, a button or power GPIO asserted,
  // or the T5S3 expander key, one I2C read), without going through the debounced state.
  // Cheap enough to call every few ms.
  bool rawInputActive();
  bool hasTouch() const;
  // Capacitive Home key reported by the touch controller (X4 Pro). The tap
  // event fires on release and excludes a long hold.
  bool hasHomeKey() const;
  // Two-position slide switch (Picco). Debounced position and its change edge.
  bool hasToggleSwitch() const;
  bool isToggleSwitchOn() const;
  bool wasHomeKeyPressed() const;
  bool wasHomeKeyTapped() const;
  bool wasHomeKeyLongPressed() const;
  bool wasTouchTap(float& nx, float& ny) const;
  bool wasTouchDown(float& nx, float& ny) const;
  bool wasCapacitivePagePressed() const { return capacitivePagePressed; }
  // Per-key edges of the capacitive page keys (e.g. the Metalio cover keys), as BTN_* bits.
  bool wasCapacitivePageKeyPressed(uint8_t buttonIndex) const {
    return buttonIndex < 8 && (capacitivePagePressedMask & (1u << buttonIndex)) != 0;
  }
  bool wasCapacitivePageKeyReleased(uint8_t buttonIndex) const {
    return buttonIndex < 8 && (capacitivePageReleasedMask & (1u << buttonIndex)) != 0;
  }
  bool isCapacitivePagePressed(uint8_t buttonIndex) const {
    return buttonIndex < 8 && (previousCapacitivePageButtons & (1u << buttonIndex)) != 0;
  }
  // Raw release edge, reported even when the contact was not a tap (swipe end,
  // drag-off). Snapshot builders forward it so interaction routing can clear
  // pressed state.
  bool wasTouchReleased() const;
  bool isTouchTapCandidate(float& nx, float& ny, unsigned long& heldMs) const;
  bool isTouchHeldAt(float& nx, float& ny) const;
  // One-shot long-press, fired by the SDK classifier while the finger is still
  // down (stationary contact held past its threshold). Position = touch-down
  // point. Callers that act on it should suppressTouchContact() so the lift
  // cannot also tap.
  bool wasTouchLongPress(float& nx, float& ny) const;
  // Ignore the remainder of the current contact (its continued hold and its
  // release edge). Self-clears once the contact ends.
  void suppressTouchContact();
  unsigned long lastTouchHeldMs() const;
  bool wasSwipe(float& nxStart, float& nyStart, float& nxEnd, float& nyEnd) const;
  bool wasTouchActivity() const;
  void setSharedConfirmPowerShortPressEmitsPower(bool enabled);

  // Verify that the physical power button remains held through input debounce.
  // Returns true if verification succeeded, false if device should return to sleep.
  // Should only be called when wakeup reason is PowerButton.
  bool verifyPowerButtonWakeup();

  // Check if USB is connected
  bool isUsbConnected() const;

  // Whether a cold boot with no USB detected can be trusted to mean a held
  // power button (Xteink-style button-energized rail with reliable USB
  // detection). When false, cold boots always proceed to a normal boot.
  bool coldBootImpliesPowerButton() const;

  // Returns true once per edge (plug or unplug) since the last update()
  bool wasUsbStateChanged() const;

  enum class WakeupReason { PowerButton, AfterFlash, AfterUSBPower, Other };

  WakeupReason getWakeupReason() const;

  // Button indices
  static constexpr uint8_t BTN_BACK = 0;
  static constexpr uint8_t BTN_CONFIRM = 1;
  static constexpr uint8_t BTN_LEFT = 2;
  static constexpr uint8_t BTN_RIGHT = 3;
  static constexpr uint8_t BTN_UP = 4;
  static constexpr uint8_t BTN_DOWN = 5;
  static constexpr uint8_t BTN_POWER = 6;
};

extern HalGPIO gpio;
