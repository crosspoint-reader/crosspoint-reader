#pragma once

#ifdef CROSSPOINT_PICCO_TAILNET
#include <esp_wifi_types.h>

#include <string>

#include "activities/Activity.h"

class TailnetJoinActivity final : public Activity {
 public:
  enum class Completion { ShowResult, ReturnOnSuccess };

  TailnetJoinActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, wifi_mode_t previousWifiMode,
                      Completion completion = Completion::ShowResult)
      : Activity("TailnetJoin", renderer, mappedInput), previousWifiMode(previousWifiMode), completion(completion) {}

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
  const Completion completion;
  bool cleanedUp = false;
  State state = State::Waiting;
  std::string approvalUrl;
  unsigned long startedAt = 0;
  unsigned long lastPollAt = 0;
};
#endif
