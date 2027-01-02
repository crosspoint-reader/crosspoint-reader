#pragma once

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

#include "activities/Activity.h"
#include "components/themes/BaseTheme.h"
#include "util/QrEncoding.h"

class QrDisplayActivity final : public Activity {
 public:
  explicit QrDisplayActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, std::string textPayload)
      : Activity("QrDisplay", renderer, mappedInput), textPayload(std::move(textPayload)) {}

  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;

 private:
  struct TouchBar {
    Rect prev{};
    Rect done{};
    Rect next{};
    bool visible = false;
  };

  TouchBar touchBarLayout() const;

  std::string textPayload;
  std::vector<QrEncoding::ChunkSpan> chunks;
  size_t chunkIndex = 0;
};
