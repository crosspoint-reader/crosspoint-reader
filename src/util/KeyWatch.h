#pragma once

#include <HalGPIO.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <atomic>

// Notes the buttons pressed while the main loop is stuck in a blocking request, where
// HalGPIO::update() does not run and a short press would be lost. Only on boards whose
// buttons can be read beside it (HalGPIO::contactMask()).
class KeyWatch {
 public:
  KeyWatch() = default;
  KeyWatch(const KeyWatch&) = delete;
  KeyWatch& operator=(const KeyWatch&) = delete;
  ~KeyWatch() { end(); }

  void begin() {
    if (!done.load() || !gpio.canReadContacts()) return;
    quit = false;
    done = false;
    // Above the loop task's priority: that one is busy with the request.
    if (xTaskCreate(&run, "KeyWatch", STACK_BYTES, this, 2, nullptr) != pdPASS) done = true;
  }
  // Only between arm(true) and arm(false): the loop reads the same buttons otherwise.
  void arm(const bool on) { armed = on; }
  // It ends itself, so it is never stopped inside a reading.
  void end() {
    armed = false;
    quit = true;
    while (!done.load()) vTaskDelay(1);
  }
  // Buttons pressed since the last call, a bit per HalGPIO::BTN_*.
  uint8_t take() { return seen.exchange(0); }
  // A press is waiting for take().
  bool pending() const { return seen.load() != 0; }

 private:
  static constexpr uint32_t STACK_BYTES = 2560;
  static constexpr uint32_t PERIOD_MS = 10;

  static void run(void* self) {
    auto& watch = *static_cast<KeyWatch*>(self);
    uint8_t last = 0;
    while (!watch.quit.load()) {
      const uint8_t now = watch.armed.load() ? gpio.contactMask() : 0;
      watch.seen |= now & last;  // two readings that agree, as InputManager's debounce asks
      last = now;
      vTaskDelay(pdMS_TO_TICKS(PERIOD_MS));
    }
    watch.done = true;
    vTaskDelete(nullptr);
  }

  std::atomic<bool> armed{false};
  std::atomic<bool> quit{false};
  std::atomic<bool> done{true};
  std::atomic<uint8_t> seen{0};
};
