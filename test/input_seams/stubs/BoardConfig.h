#pragma once

#include <cstdint>

class BoardConfig {
 public:
  enum class InputStyle : uint8_t {
    Digital,
    DigitalConfirmBackHold,
    DigitalConfirmPowerHold,
    DigitalTwoButton,
  };

  enum class Board : uint8_t {
    XteinkX4,
    XteinkX3,
    XteinkX3Uc8279,
    XteinkX4Pro,
  };

  struct Profile {
    InputStyle inputStyle = InputStyle::Digital;
    Board board = Board::XteinkX4;
  };

  // Explicit aggregate values: Clang rejects value-initializing this nested
  // type inside the enclosing class because Profile's default member
  // initializers are not usable there yet.
#if defined(FREEINK_DEVICE_X4PRO) && FREEINK_DEVICE_X4PRO
  // X4 Pro is a plain-button profile with a GT911 touch layer. Only the
  // shared-confirm hold style changes MappedInputManager, so Digital is the
  // accurate input seam here.
  static inline Profile ACTIVE{InputStyle::Digital, Board::XteinkX4Pro};
#else
  static inline Profile ACTIVE{InputStyle::Digital, Board::XteinkX4};
#endif

  static bool isOnePage() { return false; }
  static bool isX4Pro() { return ACTIVE.board == Board::XteinkX4Pro; }
  static bool hasTouch() { return isX4Pro(); }
  static bool isEegoA4() { return false; }
};
