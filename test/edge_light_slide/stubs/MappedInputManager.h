#pragma once

class MappedInputManager {
 public:
  enum class TouchView { Live, Released, Hidden };

  bool down = false;
  int touchX = 0;
  int touchY = 0;
  mutable TouchView view = TouchView::Live;
  mutable int suppressed = 0;

  bool isScreenTouchHeld(int& x, int& y) const {
    x = touchX;
    y = touchY;
    return down;
  }
  void suppressTouchContact() const { ++suppressed; }
  void setTouchView(const TouchView value) const { view = value; }
};
