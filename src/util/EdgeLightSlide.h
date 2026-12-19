#pragma once

#include <BoardConfig.h>

#if FREEINK_CAP_TOUCH && FREEINK_CAP_FRONTLIGHT

#include <cstdint>

class GfxRenderer;
class MappedInputManager;

// A vertical drag that starts and stays inside the left screen-edge band sets
// the frontlight brightness; inside the right band it sets the warmth. The
// level follows the finger: up raises it, down lowers it.
class EdgeLightSlide {
 public:
  enum class State : uint8_t {
    Idle,      // the contact, if any, belongs to the activity
    TookOver,  // this frame the slide took the contact; the activity sees it released
    Active,    // the slide owns the contact; skip the activity's input
  };

  // Call once per input frame.
  State update(const MappedInputManager& mappedInput, const GfxRenderer& renderer);
  // Ends a slide in progress and keeps the level it reached.
  void cancel(const MappedInputManager& mappedInput);

 private:
  void finish(bool lightIsFinal);

  bool tracking = false;        // a contact is down
  bool eligible = false;        // it started inside an edge band and has not left it
  bool active = false;          // it travelled far enough to own the contact
  bool left = false;            // left band: brightness; right band: warmth
  bool turnedOff = false;       // this slide switched the light off
  bool lightOnChanged = false;  // this slide switched the light on or off
  bool switchReleased = false;  // another control toggled the light during this slide
  bool lightOn = false;         // the on/off state it last saw or chose
  int startX = 0;
  int startY = 0;
  int initialValue = 0;
};

#endif
