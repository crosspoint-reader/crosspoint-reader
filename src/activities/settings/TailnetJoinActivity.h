#pragma once

#ifdef CROSSPOINT_PICCO_TAILNET
#include <esp_wifi_types.h>

#include <string>

#include "activities/Activity.h"

class TailnetJoinActivity final : public Activity {
 public:
  TailnetJoinActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, wifi_mode_t previousWifiMode)
      : Activity("TailnetJoin", renderer, mappedInput), previousWifiMode(previousWifiMode) {}

  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;
  bool preventAutoSleep() override { return isJoining(); }

 private:
  enum class State { Waiting, Approval, Joined, Failed, TimedOut };
  bool isJoining() const { return state == State::Waiting || state == State::Approval; }
  void cleanup();

  const wifi_mode_t previousWifiMode;
  bool cleanedUp = false;
  State state = State::Waiting;
  std::string approvalUrl;
  unsigned long startedAt = 0;
  unsigned long lastPollAt = 0;
};
#endif
