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
  // Buttons reported as pressed and released for one update(): see replay().
  uint8_t replayNext = 0;
  uint8_t replayNow = 0;
  bool replayHeldNext = false;
  bool replayHeldNow = false;
#ifdef CROSSPOINT_SERIAL_TEST_HOOKS
  // Synthetic tap from the serial CMD:TAP hook: phase 1 = finger down, 2 = lifted.
  float tapNx = 0.0f;
  float tapNy = 0.0f;
  uint8_t tapPhase = 0;
  unsigned long tapDownMs = 0;
  unsigned long tapHoldMs = 0;
  bool tapPressEdge = false;
#endif

 public:
  enum class DeviceType : uint8_t { X4, X3 };

 private:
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
  bool wasReleased(uint8_t buttonIndex) const;
  bool wasAnyReleased() const;
  unsigned long getHeldTime() const;
  unsigned long getPowerButtonHeldTime() const;
  // True when any button contact is closed right now, read straight from the
  // hardware (ADC ladder off its idle rail, the power GPIO asserted, a button
  // GPIO low on non-ladder boards, or the T5S3 expander key, one I2C read),
  // without going through the debounced state.
  // Cheap enough to call every few ms.
  bool rawInputActive();
  // The front and side buttons held right now, a bit per BTN_*, without the debounced state: for a
  // second task while update() is not running. Nothing on boards whose buttons share a bus or a
  // touch controller with other readers.
  bool canReadContacts() const;
  uint8_t contactMask();
  // Reports the buttons (a bit per BTN_*) as clicked at the next update(), for a press that was
  // taken by a screen on its way out. stillHeld: as pressed only, the release is to come.
  void replay(uint8_t mask, bool stillHeld = false) {
    replayNext |= mask;
    replayHeldNext = stillHeld;
  }
  // The clicks reported this way now.
  uint8_t replayed() const { return replayHeldNow ? 0 : replayNow; }
  // True once since the last call if the touch controller signalled a report
  // (GT911 INT edge). Lets an idle wait end on a touch as it does on a button.
  bool consumeTouchEdge();
  // Constant false without FREEINK_CAP_TOUCH, so the compiler drops callers' touch branches.
  bool hasTouch() const {
#if FREEINK_CAP_TOUCH
    return inputMgr.hasTouch();
#else
    return false;
#endif
  }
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
  void discardBufferedTouch() { inputMgr.discardBufferedTouch(); }
  uint32_t touchFrameTime() const { return inputMgr.touchFrameTime(); }
  unsigned long lastTouchHeldMs() const;
  bool wasSwipe(float& nxStart, float& nyStart, float& nxEnd, float& nyEnd) const;
  // Two-finger pinch on release: scale < 1 pinched in, > 1 spread apart.
  bool wasPinch(float& scale) const;
  bool wasTouchActivity() const;
#ifdef CROSSPOINT_SERIAL_TEST_HOOKS
  // Serial test hook: touch down at normalized panel coordinates, held for
  // holdMs (at least this loop pass), then lifted as a tap.
  bool injectTap(float nx, float ny, unsigned long holdMs) {
    if (tapPhase != 0) return false;
    tapNx = nx;
    tapNy = ny;
    tapPhase = 1;
    tapPressEdge = true;
    tapDownMs = millis();
    tapHoldMs = holdMs;
    return true;
  }
#endif
  void setSharedConfirmPowerShortPressEmitsPower(bool enabled);

  // Verify that the physical power button remains held until minimumHoldMs after boot.
  // Returns true if verification succeeded, false if device should return to sleep.
  // Should only be called when wakeup reason is PowerButton.
  bool verifyPowerButtonWakeup(unsigned long minimumHoldMs);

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
