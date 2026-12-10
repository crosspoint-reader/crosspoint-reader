#pragma once

#include <cstdint>

// Test-only settings surface for the fields the production input code reads.
// Values and enum order mirror src/CrossPointSettings.h where the input path
// depends on them.
struct CrossPointSettings {
  enum VIBRATION : uint8_t { VIBRATION_TOUCH = 0, VIBRATION_TOUCH_PAGE = 1, VIBRATION_OFF = 2 };
  enum HAPTIC_INTENSITY : uint8_t { HAPTIC_LOW = 0, HAPTIC_MEDIUM = 1, HAPTIC_HIGH = 2 };
  enum SHORT_PWRBTN : uint8_t {
    IGNORE = 0,
    SLEEP = 1,
    PAGE_TURN = 2,
    FORCE_REFRESH = 3,
    FOOTNOTES = 4,
    PWR_CONFIRM = 5,
    CREATE_CLIPPING = 6,
    PWR_BOOKMARK = 7,
    PWR_SYNC = 8,
    PWR_READER_MENU = 9,
    PWR_FRONTLIGHT = 10,
  };
  enum LONG_PRESS_BUTTON_BEHAVIOR : uint8_t { OFF = 0, CHAPTER_SKIP = 1, ORIENTATION_CHANGE = 2 };
  enum SIDE_BUTTON_LAYOUT : uint8_t {
    PREV_NEXT = 0,
    NEXT_PREV = 1,
    SIDE_BUTTONS_DISABLED = 2,
    NEXT_NEXT = 3,
    PREV_PREV = 4,
  };
  enum PAGE_TURN_GESTURE : uint8_t {
    TAP_AND_SWIPE = 0,
    TAP_ONLY = 1,
    SWIPE_ONLY = 2,
    INVERTED_TAP = 3,
    PAGE_TURN_GESTURE_DISABLED = 4,
  };
  enum SHOW_READER_MENU : uint8_t {
    READER_MENU_OFF = 0,
    READER_MENU_TAP = 1,
    READER_MENU_SWIPE_UP = 2,
  };
  enum ORIENTATION : uint8_t {
    PORTRAIT = 0,
    LANDSCAPE_CW = 1,
    INVERTED = 2,
    LANDSCAPE_CCW = 3,
  };

  uint8_t doublePwrBtn = IGNORE;
  uint8_t shortPwrBtn = IGNORE;
  uint8_t vibration = VIBRATION_OFF;
  uint8_t hapticIntensity = HAPTIC_HIGH;

  uint8_t frontButtonBack = 0;
  uint8_t frontButtonConfirm = 1;
  uint8_t frontButtonLeft = 2;
  uint8_t frontButtonRight = 3;
  bool frontButtonFollowOrientation = false;
  bool sideButtonFollowOrientation = false;
  uint8_t sideButtonLayout = PREV_NEXT;

  uint8_t longPressButtonBehavior = OFF;
  bool tiltPageTurn = false;
  bool backShortToFileBrowser = false;

  uint8_t touchReaderControls = 0;
  uint8_t pageTurnGesture = TAP_AND_SWIPE;
  uint8_t previousPageGesture = TAP_AND_SWIPE;
  uint8_t showReaderMenu = READER_MENU_OFF;

  uint8_t homeButtonTapAction = 0;
  uint8_t homeButtonDoubleTapAction = 0;
  uint8_t homeButtonLongPressAction = 0;
  uint8_t screenInverted = 0;

  static bool hasPowerDoubleClick() { return false; }
  uint16_t getPowerButtonDuration() const { return 400; }
  uint8_t getRefreshFrequency() const { return 6; }
};

inline CrossPointSettings SETTINGS;
