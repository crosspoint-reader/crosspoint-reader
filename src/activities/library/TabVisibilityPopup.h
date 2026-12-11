#pragma once

#include <I18n.h>

#include <algorithm>
#include <atomic>
#include <functional>
#include <utility>

#include "GfxRenderer.h"
#include "MappedInputManager.h"
#include "components/UITheme.h"
#include "components/UiAppHelpers.h"
#include "util/LibraryTabMask.h"

// Library-only multi-select popup for the visible tab mask. Uses the shared
// option-dialog chrome and fui::checkbox rows; touch and physical buttons both
// work. Closing (Done, Back, or a tap outside) returns the working mask.
class TabVisibilityPopup {
 public:
  void show(uint8_t initialMask, const StrId* labels, int count, uint8_t disabledMask,
            std::function<void(uint8_t)> onClose) {
    if (count < 1 || count > library_tabs::COUNT) return;
    mask_.store(initialMask);
    disabledMask_.store(static_cast<uint8_t>(disabledMask & library_tabs::ALL_MASK));
    labels_ = labels;
    count_ = count;
    onClose_ = std::move(onClose);
    selected_.store(0);
    active_.store(true);
    uiReady_.store(false);
  }

  bool isActive() const { return active_.load(); }
  uint8_t mask() const { return mask_.load(); }

  void dismiss() {
    active_.store(false);
    onClose_ = nullptr;
  }

  bool processRender(GfxRenderer& renderer, const MappedInputManager& input) const {
    if (!active_.load()) return false;
    const auto labels = input.mapLabels(tr(STR_DONE), tr(STR_SELECT), tr(STR_DIR_UP), tr(STR_DIR_DOWN));
    GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
    render(renderer);
    renderer.displayBuffer();
    return true;
  }

  bool handleInput(MappedInputManager& input, const std::function<void()>& requestUpdate) {
    if (!active_.load()) return false;

    const freeink::ui::InputSnapshot snap = touchSnapshotFrom(input);
    if (snap.touchPressed || snap.touchReleased || snap.touchHeld) {
      if (uiReady_.load()) {
        const freeink::ui::ActionEvent event = interactions_.routePublished(snap);
        if (event && event.action == ACTION_ROW) {
          selected_.store(event.value);
          toggle(event.value);
          requestUpdate();
          return true;
        }
        if (event && event.action == ACTION_DONE) {
          close();
          requestUpdate();
          return true;
        }
        if (event && event.action == ACTION_CHROME) return true;
        if (snap.touchReleased && snap.touchX >= 0) {
          close();
          requestUpdate();
          return true;
        }
      }
      if (!snap.touchReleased || snap.touchX >= 0) return true;
    }

    return handleButtons(input.wasPressed(MappedInputManager::Button::NavPrevious),
                         input.wasPressed(MappedInputManager::Button::NavNext),
                         input.wasReleased(MappedInputManager::Button::Confirm),
                         input.wasReleased(MappedInputManager::Button::Back), requestUpdate);
  }

 private:
  static constexpr freeink::ui::ActionId ACTION_ROW = 1;
  static constexpr freeink::ui::ActionId ACTION_DONE = 2;
  static constexpr freeink::ui::ActionId ACTION_CHROME = 3;
  // OptionPopup already instantiates Frame<17> in this translation unit; reuse
  // that capacity so the picker does not add a second template copy to flash.
  // Measured on the default build: 6,592 B flash saved for 288 B more RAM.
  static constexpr int FRAME_CAPACITY = 17;

  bool handleButtons(const bool previous, const bool next, const bool confirm, const bool back,
                     const std::function<void()>& requestUpdate) {
    if (!active_.load()) return false;
    if (previous) {
      selected_.store((selected_.load() - 1 + count_) % count_);
      requestUpdate();
      return true;
    }
    if (next) {
      selected_.store((selected_.load() + 1) % count_);
      requestUpdate();
      return true;
    }
    if (confirm) {
      toggle(selected_.load());
      requestUpdate();
      return true;
    }
    if (back) {
      close();
      requestUpdate();
      return true;
    }
    return true;
  }

  void toggle(const int row) {
    if (row < 0 || row >= count_) return;
    const uint8_t bit = static_cast<uint8_t>(1u << row);
    const uint8_t disabled = disabledMask_.load();
    if ((disabled & bit) != 0) return;
    const uint8_t currentMask = mask_.load();
    // A disabled row does not keep a checked row visible on the tab bar.
    if ((currentMask & bit) != 0 && (currentMask & static_cast<uint8_t>(~disabled) & static_cast<uint8_t>(~bit)) == 0)
      return;
    mask_.store(static_cast<uint8_t>(currentMask ^ bit));
  }

  void close() {
    active_.store(false);
    auto callback = std::move(onClose_);
    onClose_ = nullptr;
    if (callback) callback(mask_.load());
  }

  void render(const GfxRenderer& renderer) const {
    namespace fui = freeink::ui;
    fui::GfxRendererTarget target = makeUiTarget(renderer);
    const fui::ThemeTokens& theme = refreshSharedUiThemeTokens(target);
    const fui::DeviceContext device = target.deviceContext();
    const fui::InputSnapshot noInput{};

    interactions_.beginPublishCycle();
    fui::Frame<FRAME_CAPACITY> frame(target, device, noInput, interactions_);

    const auto& metrics = UITheme::getInstance().getMetrics();
    const int16_t lineH = target.lineHeight(theme.bodyText.font);
    const int16_t rowH = static_cast<int16_t>(std::max<int>(lineH + 12, 44));
    const int16_t rowGap = 6;
    const int16_t contentHeight = static_cast<int16_t>(count_ * rowH + (count_ - 1) * rowGap);

    fui::DialogOption done{};
    done.label = tr(STR_DONE);
    done.action = ACTION_DONE;

    fui::OptionDialogProps props;
    props.title = tr(STR_LIBRARY_VISIBLE_TABS);
    props.options = &done;
    props.optionCount = 1;
    props.contentHeight = contentHeight;
    props.inputMask = fui::InputTouch;
    props.titleText = theme.bodyText;
    props.titleText.bold = true;
    props.titleText.align = fui::TextAlign::Center;
    props.buttonText = theme.bodyText;
    const int16_t innerPadding = static_cast<int16_t>(metrics.optionPopupInnerPadding);
    props.padding = fui::Insets{innerPadding, innerPadding, innerPadding, innerPadding};
    props.gap = static_cast<int16_t>(metrics.optionPopupItemSpacing);
    props.buttonHeight =
        fui::clampI16(target.lineHeight(fui::GfxRendererTarget::FONT_BODY) + metrics.optionPopupSelectionVPadding * 2);
    if (theme.listSelectionStyle == fui::SelectionStyle::InvertFill && theme.listRowRadius > 0) {
      props.buttonStyles = fui::defaultButtonStyles();
      props.buttonStyles.focused = props.buttonStyles.selected;
      fui::setStyleRadius(props.buttonStyles, theme.listRowRadius);
    }
    props.styles = fui::defaultPopupStyles();
    props.styles.normal.border = fui::Paint::solid(fui::Color::Black);
    props.styles.normal.borderWidth = static_cast<uint8_t>(metrics.popupFrameThickness);
    props.styles.normal.radius = static_cast<uint8_t>(metrics.popupCornerRadius);
    props.styles.selected = props.styles.normal;
    props.styles.focused = props.styles.normal;
    props.styles.active = props.styles.normal;
    props.styles.disabled = props.styles.normal;

    const auto safe = UITheme::getInstance().getScreenSafeArea(renderer, true, false);
    const fui::Rect screen{fui::clampI16(safe.x), fui::clampI16(safe.y), fui::clampI16(safe.width),
                           fui::clampI16(safe.height)};
    const int16_t width =
        fui::clampI16(std::min<int>(screen.width * 3 / 4, screen.width - metrics.optionPopupDialogSideMargin * 2));
    const int16_t height = fui::clampI16(fui::optionDialogHeight(target, props, width), 0, screen.height);
    const fui::Rect dialogRect = fui::centeredRect(screen, fui::Size{width, height});

    frame.hit(dialogRect, ACTION_CHROME, 0, fui::InputTouch);
    const fui::Rect content = fui::optionDialog(frame, dialogRect, props);

    const uint8_t currentMask = mask_.load();
    for (int i = 0; i < count_; i++) {
      const fui::Rect row{content.x, static_cast<int16_t>(content.y + i * (rowH + rowGap)), content.width, rowH};
      const uint8_t bit = static_cast<uint8_t>(1u << i);
      const bool checked = (currentMask & bit) != 0;
      const uint8_t disabled = disabledMask_.load();
      const bool enabled =
          (disabled & bit) == 0 &&
          (!checked || (currentMask & static_cast<uint8_t>(~disabled) & static_cast<uint8_t>(~bit)) != 0);
      const bool focused = selected_.load() == i;
      if (!enabled) {
        // A disabled checkbox publishes no hit, so swallow taps on its row
        // here instead of letting the release fall through and close the
        // picker as an outside tap.
        frame.hit(row, ACTION_CHROME, 0, fui::InputTouch);
        // The last checked row cannot be unchecked. Its grey box marks it
        // disabled; a 2 px outline is the button cursor when it is selected.
        if (focused) target.stroke(row, fui::Paint::solid(fui::Color::Black), 2);
      } else if (focused) {
        target.fill(row, fui::Paint::dither(fui::Color::LightGray));
      }
      fui::CheckboxProps cb;
      cb.label = I18N.get(labels_[i]);
      cb.checked = checked;
      cb.action = ACTION_ROW;
      cb.value = static_cast<int16_t>(i);
      cb.inputMask = fui::InputTouch;
      cb.enabled = enabled;
      cb.text = theme.bodyText;
      if (!enabled) cb.text.color = fui::Color::LightGray;
      cb.boxSize = 20;
      cb.sidePadding = 8;
      cb.gap = 8;
      cb.minTouchSize = 44;
      cb.styles = fui::defaultButtonStyles();
      cb.styles.disabled.background = fui::Paint::dither(fui::Color::LightGray);
      cb.styles.disabled.foreground = fui::Paint::solid(fui::Color::Black);
      fui::checkbox(frame, row, cb);
    }

    interactions_.publish();
    uiReady_.store(true);
  }

  std::atomic<uint8_t> mask_{0};
  std::atomic<uint8_t> disabledMask_{0};
  std::atomic<int> selected_{0};
  const StrId* labels_ = nullptr;
  int count_ = 0;
  std::atomic<bool> active_{false};
  mutable std::atomic<bool> uiReady_{false};
  mutable freeink::ui::InteractionBuffer<FRAME_CAPACITY> interactions_;
  std::function<void(uint8_t)> onClose_;
};
