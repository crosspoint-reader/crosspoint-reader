#pragma once

#include <GfxRenderer.h>

#include <string>
#include <utility>

#include "../Activity.h"
#include "components/themes/BaseTheme.h"
#include "fontIds.h"
#include "util/ButtonNavigator.h"

/**
 * Numeric PIN entry (4 digits) on a 3x4 keypad. Result: KeyboardResult via startActivityForResult().
 * The keypad layout and drawing helpers are shared with LockScreenActivity.
 */
class PinEntryActivity : public Activity {
 public:
  static constexpr size_t PIN_LENGTH = 4;
  static constexpr int NUM_ROWS = 4;
  static constexpr int NUM_COLS = 3;
  static constexpr int SPECIAL_ROW = 3;
  static constexpr int BACKSPACE_COL = 0;
  static constexpr int ZERO_COL = 1;
  static constexpr int DONE_COL = 2;
  // Larger than the UI fonts so the PIN mask is easy to read.
  static constexpr int PIN_MASK_FONT_ID = NOTOSANS_18_FONT_ID;

  struct KeypadLayout {
    int keyWidth;
    int keyHeight;
    int keySpacing;
    int leftMargin;
    int rowWidth;
  };

  // Half-screen-wide centered keypad.
  static KeypadLayout computeKeypadLayout(int pageWidth);
  // '1'..'9', '0', '\b' (backspace), '\n' (done) or '\0' for the key at (row, col).
  static char keyAt(int row, int col);
  // Draws the full keypad with (selectedRow, selectedCol) highlighted.
  static void drawKeypad(const GfxRenderer& renderer, int startY, int pageWidth, int selectedRow, int selectedCol);
  // Draws the "****_" mask and its text field at y.
  static void drawPinMask(const GfxRenderer& renderer, int y, size_t digits);

  explicit PinEntryActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, std::string title)
      : Activity("PinEntry", renderer, mappedInput), title(std::move(title)) {}

  void onEnter() override;
  void loop() override;
  void render(RenderLock&&) override;

 private:
  std::string title;
  std::string text;
  ButtonNavigator buttonNavigator;
  int selectedRow = 0;
  int selectedCol = 0;

  void onComplete();
  void onCancel();
  bool handleKeyPress();
};
