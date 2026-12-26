#pragma once

#include <cstdint>

// Delay navigation until release so a sleep hold cannot also turn a page.
class UpperButtonInput {
 public:
  static constexpr uint32_t HOLD_MS = 800;
  enum class Action : uint8_t { None, Tap, Sleep };

  void update(uint32_t now, bool pressed, bool held, bool released) {
    // Transfer callbacks may poll several times before the main loop runs.
    if (action == Action::Sleep) return;
    action = Action::None;
    if (pressed) {
      started = now;
      tracking = true;
    }
    if (!tracking) return;
    if (now - started >= HOLD_MS && (held || released)) {
      action = Action::Sleep;
      tracking = false;
    } else if (released || !held) {
      if (released) action = Action::Tap;
      tracking = false;
    }
  }

  bool takeSleepRequest() {
    if (action != Action::Sleep) return false;
    action = Action::None;
    return true;
  }

  Action action = Action::None;

 private:
  uint32_t started = 0;
  bool tracking = false;
};
