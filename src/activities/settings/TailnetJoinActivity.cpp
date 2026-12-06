#ifdef CROSSPOINT_PICCO_TAILNET
#include "TailnetJoinActivity.h"

#include <GfxRenderer.h>
#include <I18n.h>
#include <PiccoTailnet.h>
#include <WiFi.h>

#include <utility>

#include "MappedInputManager.h"
#include "SilentRestart.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "util/QrUtils.h"

namespace {
constexpr uint32_t joinTimeoutMs = 180000;
constexpr uint32_t pollIntervalMs = 1000;
}  // namespace

void TailnetJoinActivity::onEnter() {
  Activity::onEnter();
  ActivityResult result;
  result.isCancelled = true;
  setResult(std::move(result));
  startedAt = millis();
  requestUpdateAndWait();
  if (!piccoTailnet::beginQrJoin()) {
    RenderLock lock(*this);
    state = State::Failed;
  }
  if (state == State::Failed) cleanup();
  requestUpdate();
}

void TailnetJoinActivity::onExit() {
  Activity::onExit();
  cleanup();
}

void TailnetJoinActivity::cleanup() {
  if (cleanedUp) return;
  cleanedUp = true;
  if (!piccoTailnet::stop()) {
    silentRestart();
    return;
  }
  if (WiFi.getMode() != previousWifiMode) WiFi.mode(previousWifiMode);
}

void TailnetJoinActivity::loop() {
  int x = 0;
  int y = 0;
  const auto& metrics = UITheme::getInstance().getMetrics();
  const bool tappedBack =
      mappedInput.wasScreenTapped(x, y) && y >= renderer.getScreenHeight() - metrics.buttonHintsHeight;
  if (mappedInput.wasReleased(MappedInputManager::Button::Back) || tappedBack ||
      (!isJoining() && mappedInput.wasReleased(MappedInputManager::Button::Confirm))) {
    finish();
    return;
  }
  if (!isJoining()) return;
  const unsigned long now = millis();
  if (now - startedAt >= joinTimeoutMs) {
    {
      RenderLock lock(*this);
      state = State::TimedOut;
      approvalUrl.clear();
    }
    cleanup();
    requestUpdate();
    return;
  }
  if (now - lastPollAt < pollIntervalMs) return;
  lastPollAt = now;
  std::string url;
  const auto status = piccoTailnet::pollQrJoin(url);
  State next = State::Waiting;
  switch (status) {
    case piccoTailnet::JoinStatus::Waiting:
      next = State::Waiting;
      break;
    case piccoTailnet::JoinStatus::NeedsApproval:
      next = State::Approval;
      break;
    case piccoTailnet::JoinStatus::Joined:
      next = State::Joined;
      break;
    case piccoTailnet::JoinStatus::Failed:
      next = State::Failed;
      break;
  }
  if (next != state || (next == State::Approval && !url.empty() && url != approvalUrl)) {
    {
      RenderLock lock(*this);
      state = next;
      if (next == State::Approval && !url.empty())
        approvalUrl = std::move(url);
      else if (next != State::Approval)
        approvalUrl.clear();
    }
    if (next == State::Joined || next == State::Failed) cleanup();
    if (next == State::Joined) {
      setResult(ActivityResult{});
      if (completion == Completion::ReturnOnSuccess) {
        finish();
        return;
      }
    }
    requestUpdate();
  }
}

void TailnetJoinActivity::render(RenderLock&&) {
  renderer.clearScreen();
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int width = renderer.getScreenWidth();
  const int height = renderer.getScreenHeight();
  GUI.drawHeader(renderer, Rect{0, metrics.topPadding, width, metrics.headerHeight}, tr(STR_JOIN_TAILNET), nullptr);
  const int top = metrics.topPadding + metrics.headerHeight + metrics.verticalSpacing;
  if (state == State::Approval && !approvalUrl.empty()) {
    renderer.drawCenteredText(UI_10_FONT_ID, top, tr(STR_TAILNET_SCAN_QR));
    renderer.drawCenteredText(UI_10_FONT_ID, top + renderer.getLineHeight(UI_10_FONT_ID),
                              tr(STR_TAILNET_WAIT_FOR_JOINED));
    const int qrTop = top + 2 * renderer.getLineHeight(UI_10_FONT_ID) + metrics.verticalSpacing;
    QrUtils::drawQrCode(renderer, Rect{20, qrTop, width - 40, height - qrTop - metrics.buttonHintsHeight}, approvalUrl);
  } else {
    const char* message = state == State::Joined     ? tr(STR_TAILNET_JOINED)
                          : state == State::TimedOut ? tr(STR_TAILNET_JOIN_TIMEOUT)
                          : state == State::Failed   ? tr(STR_TAILNET_JOIN_FAILED)
                                                     : tr(STR_TAILNET_JOIN_WAITING);
    renderer.drawCenteredText(UI_10_FONT_ID, height / 2, message);
  }
  const auto labels = mappedInput.mapLabels(tr(STR_BACK), "", "", "");
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  renderer.displayBuffer();
}
#endif
