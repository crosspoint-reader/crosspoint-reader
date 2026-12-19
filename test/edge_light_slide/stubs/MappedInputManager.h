#pragma once

class MappedInputManager {
 public:
  bool down = false;
  int touchX = 0;
  int touchY = 0;
  mutable bool takenOver = false;
  mutable int suppressed = 0;

  bool isScreenTouchHeld(int& x, int& y) const {
    x = touchX;
    y = touchY;
    return down;
  }
  void suppressTouchContact() const { ++suppressed; }
  void setTouchTakenOver(const bool value) const { takenOver = value; }
};
