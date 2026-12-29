#pragma once
#include <I18n.h>

#include <algorithm>
#include <atomic>
#include <functional>
#include <string>
#include <vector>

#include "GfxRenderer.h"
#include "MappedInputManager.h"
#include "components/UITheme.h"
#include "components/UiAppHelpers.h"
#include "components/icons/navIcons.h"

// currentIndex is the option in use, which themes with sheets mark with a check;
// pass NO_CURRENT_OPTION for a list of actions.
//
// Modal option picker drawn over the current screen (no clear) via
// fui::optionDialog. Touch hit-testing is the SDK's InteractionBuffer: each
// render registers the option buttons (plus a chrome guard rect) on the render
// task, and handleInput routes touch snapshots against that table on the loop
// task, gated by the uiReady handshake (same pattern as UiListActivity).
// render() builds into InteractionBuffer's non-published generation
// (beginPublishCycle()) and publishes it only once every hit() call for the
// frame is done (publish()), so handleInput()'s routePublished()/
// publishedData() reads on the loop task always see a complete table, never
// one render is mid-rebuilding. uiReady closes when show() replaces the
// popup's data, then stays open across ordinary repaints after the first
// publication so a release cannot be dropped during a highlight repaint.
class OptionPopup {
 public:
  static constexpr int NO_CURRENT_OPTION = -1;

  void show(StrId titleId, const StrId* optionIds, int optionCount, int currentIndex,
            std::function<void(int)> onSelect) {
    title = I18N.get(titleId);
    headline.clear();
    ownedStrings.resize(optionCount);
    for (int i = 0; i < optionCount; i++) {
      ownedStrings[i] = I18N.get(optionIds[i]);
    }
    activate(currentIndex, std::move(onSelect));
  }

  void show(const char* titleStr, const char* const* options, int optionCount, int currentIndex,
            std::function<void(int)> onSelect) {
    title = titleStr;
    headline.clear();
    ownedStrings.resize(optionCount);
    for (int i = 0; i < optionCount; i++) {
      ownedStrings[i] = options[i];
    }
    activate(currentIndex, std::move(onSelect));
  }

  // As above, plus a subject line inside the dialog (a book or event title).
  // It wraps to several lines under the caption; the dialog grows to fit.
  void show(const char* titleStr, const char* headlineStr, const char* const* options, int optionCount,
            int currentIndex, std::function<void(int)> onSelect) {
    show(titleStr, options, optionCount, currentIndex, std::move(onSelect));
    headline = headlineStr ? headlineStr : "";
  }

  // Message dialog: a wrapped body under the (optional) title and subject line,
  // like the Wi-Fi forget-network prompt. Pass an empty title for a
  // message-only look.
  void showMessage(const char* titleStr, const char* messageStr, const char* const* options, int optionCount,
                   int currentIndex, std::function<void(int)> onSelect, const char* headlineStr = nullptr) {
    show(titleStr, headlineStr, options, optionCount, currentIndex, std::move(onSelect));
    message = messageStr ? messageStr : "";
  }

  void show(StrId titleId, std::vector<std::string> options, int currentIndex, std::function<void(int)> onSelect) {
    title = I18N.get(titleId);
    headline.clear();
    ownedStrings = std::move(options);
    activate(currentIndex, std::move(onSelect));
  }

  bool handleInput(MappedInputManager& input, const std::function<void()>& requestUpdate) {
    if (!active) return false;

    const freeink::ui::InputSnapshot snap = touchSnapshotFrom(input);
    if (snap.touchPressed || snap.touchReleased || snap.touchHeld) {
      // Interactions are registered on the render task; only route once the
      // first render after show() has populated the table (uiReady handshake).
      if (uiReady) {
        const freeink::ui::ActionEvent event = interactions.routePublished(snap);
        if (event && event.action == ACTION_OPTION) {
          // Tap released on an option: select it, fire, dismiss.
          selectedIndex = event.value;
          confirmSelection();
          haptic_feedback::touchAction();
          requestUpdate();
          return true;
        }
        if (event && event.action == ACTION_CHROME) {
          // Taps on the dialog chrome (title, padding) keep the popup open.
          return true;
        }
        if (snap.touchReleased && snap.touchX >= 0) {
          // Tap released outside the dialog: dismiss without firing. Swipe-end
          // releases arrive with -1,-1 coords and fall through (no dismiss).
          active = false;
          haptic_feedback::touchAction();
          requestUpdate();
          return true;
        }
        if (snap.touchPressed) {
          // Touch-down on an option moves the highlight (route() latched the
          // hit as the active interaction; read it back, no re-hit-testing).
          const int16_t idx = interactions.activeIndex();
          if (idx >= 0) {
            const freeink::ui::Interaction& hit = interactions.publishedData()[idx];
            if (hit.action == ACTION_OPTION && selectedIndex != hit.value) {
              selectedIndex = hit.value;
              requestUpdate();
            }
          }
        }
      }
      if (!snap.touchReleased || snap.touchX >= 0) return true;
    }

    const auto swipe = input.wasSwipe();
    if (swipe == MappedInputManager::SwipeDir::Up || swipe == MappedInputManager::SwipeDir::Down) {
      const int rows = visibleOptions.load();
      pendingScroll.fetch_add(swipe == MappedInputManager::SwipeDir::Up ? rows : -rows);
      requestUpdate();
      return true;
    }

    return handleButtons(input.wasPressed(MappedInputManager::Button::NavPrevious),
                         input.wasPressed(MappedInputManager::Button::NavNext),
                         input.wasReleased(MappedInputManager::Button::Confirm),
                         input.wasReleased(MappedInputManager::Button::Back), requestUpdate);
  }

  bool handleButtons(const bool previous, const bool next, const bool confirm, const bool back,
                     const std::function<void()>& requestUpdate) {
    if (!active) return false;
    const int count = static_cast<int>(ownedStrings.size());
    if (previous) {
      selectedIndex = (selectedIndex - 1 + count) % count;
      pendingScroll = 0;
      followSelection = true;
      requestUpdate();
      return true;
    } else if (next) {
      selectedIndex = (selectedIndex + 1) % count;
      pendingScroll = 0;
      followSelection = true;
      requestUpdate();
      return true;
    } else if (confirm) {
      confirmSelection();
      requestUpdate();
      return true;
    } else if (back) {
      active = false;
      requestUpdate();
      return true;
    }
    return true;
  }

  bool processRender(GfxRenderer& renderer, const MappedInputManager& input) const {
    if (!active) return false;
    const auto popupLabels = input.mapLabels(tr(STR_BACK), tr(STR_SELECT), tr(STR_DIR_UP), tr(STR_DIR_DOWN));
    GUI.drawButtonHints(renderer, popupLabels.btn1, popupLabels.btn2, popupLabels.btn3, popupLabels.btn4);
    render(renderer);
    renderer.displayBuffer();
    return true;
  }

  void render(const GfxRenderer& renderer) const {
    if (!active) return;
    namespace fui = freeink::ui;

    // Per-render target: a GfxRendererTarget is a renderer reference plus
    // three font ids, so rebuilding it here is trivially cheap and always
    // tracks the live orientation and uiScale fonts; a target held across
    // show() would stale-bind both after a rotation or scale change.
    fui::GfxRendererTarget target = makeUiTarget(renderer);
    const fui::ThemeTokens& theme = refreshSharedUiThemeTokens(target);
    // Frame stores a const DeviceContext&; keep it in a local that outlives
    // the frame (a deviceContext() temporary would dangle).
    const fui::DeviceContext device = target.deviceContext();
    // Routing happens on the loop task against the member buffer; the frame
    // itself never dispatches, so it gets an empty snapshot.
    const fui::InputSnapshot noInput{};

    // Builds into the generation handleInput()'s routePublished()/
    // publishedData() aren't currently reading, so the loop task never sees
    // this table mid-rebuild — see publish() below and
    // InteractionBuffer::beginPublishCycle().
    interactions.beginPublishCycle();
    fui::Frame<INTERACTION_CAPACITY> frame(target, device, noInput, interactions);

    const auto& metrics = UITheme::getInstance().getMetrics();
    const int count = static_cast<int>(ownedStrings.size());
    fui::DialogOption options[MAX_VISIBLE_OPTIONS];

    fui::OptionDialogProps props;
    props.title = title.empty() ? nullptr : title.c_str();
    props.headline = headline.empty() ? nullptr : headline.c_str();
    if (!message.empty()) {
      props.message = message.c_str();
      props.messageText.font = fui::GfxRendererTarget::FONT_BODY;
      props.messageText.align = fui::TextAlign::Center;
      props.messageText.maxLines = 6;
    }
    props.options = options;
    props.optionCount = 1;
    props.verticalOptions = true;
    // Touch only: physical buttons stay on the legacy wrap/confirm path above,
    // so the buffer never competes with it for focus/confirm dispatch.
    props.inputMask = fui::InputTouch;
    props.titleText.font = fui::GfxRendererTarget::FONT_BODY;
    props.titleText.bold = true;
    props.titleText.align = fui::TextAlign::Center;
    // Captions like "Remove from Recent Books?" overflow the narrow portrait
    // dialog in one line; let them wrap and the panel grow.
    props.titleText.maxLines = 2;
    props.headlineText.font = fui::GfxRendererTarget::FONT_BODY;
    props.headlineText.align = fui::TextAlign::Center;
    props.headlineText.maxLines = 3;
    props.buttonText.font = fui::GfxRendererTarget::FONT_BODY;
    const int16_t innerPadding = static_cast<int16_t>(metrics.optionPopupInnerPadding);
    props.padding = fui::Insets{innerPadding, innerPadding, innerPadding, innerPadding};
    props.gap = static_cast<int16_t>(metrics.optionPopupItemSpacing);
    // Rounded invert-fill themes use a black pill, not the default gray focus cursor.
    if (theme.listSelectionStyle == fui::SelectionStyle::InvertFill && theme.listRowRadius > 0) {
      props.buttonStyles = fui::defaultButtonStyles();
      props.buttonStyles.focused = props.buttonStyles.selected;
      fui::setStyleRadius(props.buttonStyles, theme.listRowRadius);
    }
    // defaultPopupStyles() has no border, so opt in using the per-theme frame metrics.
    props.styles = fui::defaultPopupStyles();
    props.styles.normal.border = fui::Paint::solid(fui::Color::Black);
    props.styles.normal.borderWidth = static_cast<uint8_t>(metrics.popupFrameThickness);
    props.styles.normal.radius = static_cast<uint8_t>(metrics.popupCornerRadius);
    props.styles.selected = props.styles.normal;
    props.styles.focused = props.styles.normal;
    props.styles.active = props.styles.normal;
    props.styles.disabled = props.styles.normal;
    props.buttonHeight =
        fui::clampI16(target.lineHeight(fui::GfxRendererTarget::FONT_BODY) + metrics.optionPopupSelectionVPadding * 2);

    // A sheet lists choices as left-aligned rows and prompts as outlined buttons.
    const bool sheet = metrics.optionSheet;
    const bool sheetRows = sheet && message.empty() && !prompt;
    if (sheet) applySheetStyle(props, theme, sheetRows);

    // Fixed fraction of the screen, clamped by the theme's side margins. A
    // button label has one line and is cut off when it is too wide.
    const auto safe = UITheme::getInstance().getScreenSafeArea(renderer, true, false);
    const fui::Rect screen{fui::clampI16(safe.x), fui::clampI16(safe.y), fui::clampI16(safe.width),
                           fui::clampI16(safe.height)};
    const int16_t width = sheet ? screen.width
                                : fui::clampI16(std::min<int>(screen.width * 3 / 4,
                                                              screen.width - metrics.optionPopupDialogSideMargin * 2));
    const int singleOptionHeight = fui::optionDialogHeight(target, props, width);
    const int maxHeight = screen.height - metrics.optionPopupDialogSideMargin * 2;
    const int visibleCount = std::clamp(1 + (maxHeight - singleOptionHeight) / (props.buttonHeight + props.gap), 1,
                                        std::min(count, MAX_VISIBLE_OPTIONS));
    const bool follow = followSelection.exchange(false);
    const int selected = selectedIndex.load();
    if (follow) {
      firstOption = fui::listTopIndexFor(selected, firstOption, visibleCount, count);
    }
    const int scroll = std::clamp(pendingScroll.exchange(0), -count, count);
    firstOption = std::clamp(firstOption + scroll, 0, count - visibleCount);
    visibleOptions = visibleCount;
    for (int row = 0; row < visibleCount; ++row) {
      const int index = firstOption + row;
      // The SDK centers button labels, so sheet rows draw their own.
      options[row].label = sheetRows ? nullptr : ownedStrings[index].c_str();
      options[row].action = ACTION_OPTION;
      options[row].value = index;
      options[row].state = index == selected ? fui::StateFocused : fui::StateNormal;
    }
    if (!message.empty()) {
      // A prompt's answers must stay readable: use the small font when a
      // translation is too wide for the button.
      const fui::Insets buttonPadding = fui::ButtonProps{}.padding;
      const int labelWidth =
          width - props.padding.left - props.padding.right - buttonPadding.left - buttonPadding.right;
      for (int row = 0; row < visibleCount; ++row) {
        if (target.measureText(fui::GfxRendererTarget::FONT_BODY, options[row].label, props.buttonText).width >
            labelWidth) {
          props.buttonText.font = fui::GfxRendererTarget::FONT_SMALL;
          break;
        }
      }
    }
    props.optionCount = static_cast<uint8_t>(visibleCount);
    const int16_t height = fui::optionDialogHeight(target, props, width);
    const fui::Rect dialogRect = sheet ? fui::Rect{screen.x, fui::clampI16(screen.bottom() - height), width, height}
                                       : fui::centeredRect(screen, fui::Size{width, height});

    // Chrome guard first, options after: route() scans newest-first, so the
    // option buttons win inside the dialog and the guard absorbs the rest.
    frame.hit(dialogRect, ACTION_CHROME, 0, fui::InputTouch);
    fui::optionDialog(frame, dialogRect, props);
    if (sheet) drawSheetFrame(target, dialogRect);
    if (sheetRows) drawSheetRows(target, dialogRect, props, visibleCount);
    if (visibleCount < count) {
      constexpr int16_t barWidth = 4;
      const int trackHeight = visibleCount * (props.buttonHeight + props.gap) - props.gap;
      const int trackY = dialogRect.bottom() - props.padding.bottom - trackHeight;
      const int16_t barX = fui::clampI16(dialogRect.right() - props.padding.right / 2 - barWidth / 2);
      const int thumbHeight = std::max<int>(barWidth, trackHeight * visibleCount / count);
      const int thumbY = trackY + (trackHeight - thumbHeight) * firstOption / (count - visibleCount);
      target.fill({barX, fui::clampI16(trackY), barWidth, fui::clampI16(trackHeight)},
                  fui::Paint::dither(fui::Color::LightGray));
      target.fill({barX, fui::clampI16(thumbY), barWidth, fui::clampI16(thumbHeight)},
                  fui::Paint::solid(fui::Color::Black));
    }
    // Atomically make this generation the one handleInput() reads, now that
    // every hit() call for this frame is done.
    interactions.publish();
    uiReady = true;
  }

  // Call after show() when the options answer a question: sheets then draw them
  // as buttons, and no option is marked as in use.
  void styleAsPrompt() {
    currentOption = NO_CURRENT_OPTION;
    prompt = true;
  }
  bool isActive() const { return active; }
  const char* optionLabel(int index) const { return ownedStrings[index].c_str(); }

  // Close without firing the callback (the surface under the popup is going
  // away, e.g. its host screen closes from outside the popup's own input).
  void dismiss() {
    active = false;
    onSelectCallback = nullptr;
  }

 private:
  // The render window and touch table only hold rows visible on screen.
  static constexpr int MAX_VISIBLE_OPTIONS = 16;
  static constexpr size_t INTERACTION_CAPACITY = MAX_VISIBLE_OPTIONS + 1;
  static constexpr freeink::ui::ActionId ACTION_OPTION = 1;
  static constexpr freeink::ui::ActionId ACTION_CHROME = 2;

  static constexpr int16_t SHEET_SIDE_PADDING = 18;
  static constexpr int16_t SHEET_HANDLE_TOP = 18;
  static constexpr int16_t SHEET_CONTENT_TOP = 44;
  static constexpr int16_t SHEET_ROW_PADDING = 14;

  static void applySheetStyle(freeink::ui::OptionDialogProps& props, const freeink::ui::ThemeTokens& theme,
                              const bool rows) {
    namespace fui = freeink::ui;
    props.padding = fui::Insets{SHEET_CONTENT_TOP, SHEET_SIDE_PADDING, SHEET_SIDE_PADDING, SHEET_SIDE_PADDING};
    // drawSheetFrame() rules the top edge only.
    props.styles.normal.borderWidth = 0;
    props.styles.normal.radius = 0;
    if (props.title || props.headline) props.contentHeight = 8;  // air above the options
    props.titleText.align = fui::TextAlign::Left;
    props.headlineText.align = fui::TextAlign::Left;
    props.headlineText.bold = props.title == nullptr;
    props.messageText.align = fui::TextAlign::Left;
    props.buttonStyles = theme.button;
    if (rows) {
      props.buttonText.font = FONT_LIST_LABEL;
      props.buttonStyles.normal.borderWidth = 0;
    } else {
      props.gap = 12;
    }
    props.buttonStyles.focused = props.buttonStyles.selected;
  }

  static void drawSheetFrame(freeink::ui::DrawTarget& target, const freeink::ui::Rect rect) {
    namespace fui = freeink::ui;
    constexpr int16_t HANDLE_WIDTH = 72;
    constexpr int16_t HANDLE_HEIGHT = 5;
    const fui::Paint ink = fui::Paint::solid(fui::Color::Black);
    target.fill(fui::Rect{rect.x, rect.y, rect.width, 2}, ink);
    target.fill(
        fui::makeRect(rect.x + (rect.width - HANDLE_WIDTH) / 2, rect.y + SHEET_HANDLE_TOP, HANDLE_WIDTH, HANDLE_HEIGHT),
        ink, 2);
  }

  // Labels and the check mark, over the row backgrounds optionDialog drew.
  void drawSheetRows(freeink::ui::DrawTarget& target, const freeink::ui::Rect rect,
                     const freeink::ui::OptionDialogProps& props, const int visibleCount) const {
    namespace fui = freeink::ui;
    const freeink::Icon& check = icon_check_24;
    const int stride = props.buttonHeight + props.gap;
    const int firstY = rect.bottom() - props.padding.bottom - (visibleCount * stride - props.gap);
    const int selected = selectedIndex.load();
    for (int row = 0; row < visibleCount; ++row) {
      const int index = firstOption + row;
      const fui::Paint ink = fui::Paint::solid(index == selected ? fui::Color::White : fui::Color::Black);
      fui::Rect content = fui::makeRect(rect.x + props.padding.left + SHEET_ROW_PADDING, firstY + row * stride,
                                        rect.width - props.padding.left - props.padding.right - SHEET_ROW_PADDING * 2,
                                        props.buttonHeight);
      if (index == currentOption) {
        target.bitmap(
            fui::makeRect(content.right() - check.w, content.y + (content.height - check.h) / 2, check.w, check.h),
            fui::bitmapFromIcon(check), fui::BitmapMode::Center, ink);
        content.width = fui::clampI16(content.width - check.w - 8);
      }
      fui::TextStyle style = fui::textStyleWithForeground(props.buttonText, ink);
      style.align = fui::TextAlign::Left;
      target.text(content, ownedStrings[index].c_str(), style);
    }
  }

  void confirmSelection() {
    active = false;
    // A selection can open another popup, for example to display an error.
    auto callback = std::move(onSelectCallback);
    if (callback) callback(selectedIndex.load());
  }

  void activate(int currentIndex, std::function<void(int)> onSelect) {
    const int count = static_cast<int>(ownedStrings.size());
    currentOption = currentIndex >= 0 && currentIndex < count ? currentIndex : NO_CURRENT_OPTION;
    selectedIndex = std::max(currentOption, 0);
    firstOption = 0;
    visibleOptions = 1;
    pendingScroll = 0;
    followSelection = true;
    onSelectCallback = std::move(onSelect);
    message.clear();
    prompt = false;
    uiReady = false;
    active = count > 0;
  }

  bool active = false;
  std::string title;
  std::string headline;
  std::string message;
  std::vector<std::string> ownedStrings;
  std::atomic<int> selectedIndex{0};
  int currentOption = NO_CURRENT_OPTION;
  bool prompt = false;
  // Only rendering moves the viewport; input queues scroll/follow requests.
  mutable int firstOption = 0;
  mutable std::atomic<int> visibleOptions{1};
  mutable std::atomic<int> pendingScroll{0};
  mutable std::atomic<bool> followSelection{true};
  std::function<void(int)> onSelectCallback;
  // Written by the render task (frame registration), routed by the loop task;
  // uiReady closes the rebuild window exactly like UiListActivity::uiReady.
  mutable freeink::ui::InteractionBuffer<INTERACTION_CAPACITY> interactions;
  mutable std::atomic<bool> uiReady{false};
};
