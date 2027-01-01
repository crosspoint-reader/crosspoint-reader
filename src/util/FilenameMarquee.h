#pragma once

#include <cstddef>
#include <cstdint>

// Render-task state for a character-stepped marquee. The caller measures the
// displayed text with the same font and wrapping rules as the list.
class FilenameMarquee {
 public:
  static constexpr uint32_t START_PAUSE_MS = 1800;
  static constexpr uint32_t STEP_MS = 350;
  static constexpr uint32_t END_PAUSE_MS = 1000;

  void reset() {
    byteOffset = 0;
    nextDeadline = 0;
    pendingDelay = 0;
    atEnd = false;
  }

  size_t offset() const { return byteOffset; }
  uint32_t deadline() const { return nextDeadline; }

  // Start each pause from the completed panel refresh, not its beginning.
  void markPainted(uint32_t now) {
    if (pendingDelay == 0) return;
    nextDeadline = now + pendingDelay;
    if (nextDeadline == 0) nextDeadline = 1;
    pendingDelay = 0;
  }

  static bool due(uint32_t now, uint32_t deadline) {
    // A zero deadline means disarmed; differences also work over millis() wrap.
    return deadline != 0 && static_cast<int32_t>(now - deadline) >= 0;
  }

  template <typename Fits>
  void update(const char* text, uint32_t now, Fits fits) {
    if (!text || !*text || fits(text)) {
      reset();
      return;
    }
    if (pendingDelay != 0) return;
    if (nextDeadline == 0) {
      schedule(START_PAUSE_MS);
      return;
    }
    if (!due(now, nextDeadline)) return;
    if (atEnd) {
      reset();
      schedule(START_PAUSE_MS);
      return;
    }

    // Always step over a complete UTF-8 code point, including Hangul.
    if (text[byteOffset]) ++byteOffset;
    while (text[byteOffset] && (static_cast<unsigned char>(text[byteOffset]) & 0xC0) == 0x80) ++byteOffset;
    // The list's wrapping ignores leading ASCII spaces; skip them too so a
    // refresh always moves the displayed text.
    while (text[byteOffset] == ' ') ++byteOffset;
    atEnd = fits(text + byteOffset) || !text[byteOffset];
    schedule(atEnd ? END_PAUSE_MS : STEP_MS);
  }

 private:
  void schedule(uint32_t delay) {
    nextDeadline = 0;
    pendingDelay = delay;
  }

  size_t byteOffset = 0;
  uint32_t nextDeadline = 0;
  uint32_t pendingDelay = 0;
  bool atEnd = false;
};
