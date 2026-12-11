#pragma once

class MappedInputManager;

// Vertical drag along the screen's side edges adjusts the frontlight live:
//   left edge  -> brightness   (drag up = brighter, down = dimmer)
//   right edge -> warmth       (drag up = warmer,   down = cooler)
//
// Handled once, globally, from ActivityManager::loop() like the other edge
// gestures, so it works in every screen. Touch boards with a frontlight only.
namespace LightEdgeGesture {

// Call once per loop pass with the logical screen size. Returns true while the
// gesture owns the current touch (including the frame the finger lifts), in
// which case the caller must not forward the contact to the other gesture
// handlers or the active activity.
bool update(MappedInputManager& input, int screenWidth, int screenHeight);

}  // namespace LightEdgeGesture
