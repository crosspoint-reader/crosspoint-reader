"""Exercise settings source selectors with the SDK list layout and production event handlers."""

from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
lists = (ROOT / "src/activities/UiListActivity.cpp").read_text()
folder = ROOT / "src/activities/settings"
settings = (folder / "SettingsActivity.cpp").read_text()
root = (folder / "SettingsListActivity.cpp").read_text()
picker = (folder / "SettingsSourceList.cpp").read_text()
picker_header = (folder / "SettingsSourceList.h").read_text()


def section(source, start, end):
    return source[source.index(start):source.index(end, source.index(start))]


harness = r"""
#include <FreeInkApp.h>
#include <algorithm>
#include <array>
#include <cassert>
#include <cstring>
#include <functional>
#include <utility>
#define FREEINK_CAP_TOUCH 1
#define tr(id) #id
enum class StrId { STR_SCOPE_DEVICE, STR_SCOPE_PROFILE, STR_WIFI_NETWORKS, STR_OPDS_SERVERS, READER, CONTROLS };
enum class SettingsSection { General, Display, Reader, Controls, Library, Network };
constexpr StrId SETTINGS_SECTION_TITLES[] = {{}, {}, StrId::READER, StrId::CONTROLS, {}, {}};
enum class SettingsGroup { Reader, Controls };
namespace fui = freeink::ui;
enum class SettingAction { Network, KOReaderSync, OPDSBrowser, Bluetooth, Plugins, Reader, Controls };
// A repaint can clear the SDK's referenced event while the row handler waits.
struct RenderLock {
  static inline fui::ActionEvent* pending = nullptr;
  RenderLock() = default;
  template<class T> RenderLock(T&) { if (pending) *pending = {}; }
};
struct MappedInputManager {
  enum class Button { Confirm };
  int tx = 0, ty = 0;
  bool hold = false;
  bool wasScreenTapped(int& x, int& y) { x = tx; y = ty; return true; }
  bool wasLongPressed(Button, unsigned long ms) { assert(ms == 1000); return hold; }
  void resetHomeButtonInput() {}
};
struct Target : fui::DrawTarget {
  fui::Rect value{}, row{};
  fui::Size measureText(fui::FontId, const char* text, fui::TextStyle) const override {
    return {static_cast<int16_t>(strlen(text) * 11), 24};
  }
  int16_t lineHeight(fui::FontId) const override { return 24; }
  void fill(fui::Rect, fui::Paint, uint8_t, uint8_t) override {}
  void stroke(fui::Rect, fui::Paint, uint8_t, uint8_t, uint8_t) override {}
  void line(fui::Point, fui::Point, uint8_t, fui::Paint) override {}
  void triangle(fui::Point, fui::Point, fui::Point, fui::Paint) override {}
  void text(fui::Rect r, const char* text, fui::TextStyle) override {
    if (!strcmp(text, "OPDS Servers")) row = r;
    if (!strcmp(text, "STR_SCOPE_DEVICE") || !strcmp(text, "STR_SCOPE_PROFILE")) value = r;
  }
  void bitmap(fui::Rect, fui::BitmapRef, fui::BitmapMode, fui::Paint, fui::Rotation) override {}
};
struct { uint32_t current = 1; uint32_t visit() const { return current; } } activityManager;
struct Renderer { void clearScreen() {} };
struct UiListActivity {
  Renderer renderer;
  int backgroundPaints = 0;
  void renderUi() { ++backgroundPaints; }
  void drawChrome() {}
  void render(RenderLock&&) { renderUi(); }
  Target uiTarget;
  fui::FreeInkApp<24, 6> app{uiTarget, {}};
  fui::ListNav nav;
  MappedInputManager mappedInput;
  static constexpr int ACTION_ROW = 1;
  int opened = -1;
  bool ready = true;
  bool routingReady() { return ready; }
  enum class RowTap { Stale, Label, Value };
  RowTap rowTapPart(const fui::ListItem&, int);
  void onRowAction(const fui::ActionEvent& event) { opened = event.value; }
};
struct State {
  bool useDeviceWifi, useDeviceOpds, pluginsEnabled, useDeviceReader, useDeviceControls;
  bool operator==(const State&) const = default;
  bool setGroupSource(SettingsGroup, bool);
} SETTINGS;
struct ProfileSource {
  static inline bool failed = false;
  static bool setWifi(bool v) { if (!failed) SETTINGS.useDeviceWifi = v; return !failed; }
  static bool setOpds(bool v) { if (!failed) SETTINGS.useDeviceOpds = v; return !failed; }
};
bool State::setGroupSource(SettingsGroup group, bool value) {
  if (ProfileSource::failed) return false;
  (group == SettingsGroup::Reader ? useDeviceReader : useDeviceControls) = value;
  return true;
}
constexpr int16_t VALUE_INSET = 8;
struct SettingsSourceList : UiListActivity {
""" + section(picker_header, "  struct SourceRow", "  OptionPopup optionPopup;") + r"""
  int listCount() const { return 6; }
  struct Setting { SettingAction action; StrId nameId; };
  bool redrawPopupBackground = false;
  uint32_t lastRenderVisit = 0;
  void render(RenderLock&&);
  std::array<Setting, 6> settings{};
  fui::ListItem rowItems_[6]{};
  int index = 1;
  struct {
    bool active = false;
    bool isActive() const { return active; }
    bool processRender(Renderer&, MappedInputManager&) { return active; }
    StrId title{};
    int current = -1;
    std::function<void(int)> callback;
    void show(StrId id, const StrId* options, int count, int selected, std::function<void(int)> onSelect) {
      assert(!active && count == 2 && options[0] == StrId::STR_SCOPE_DEVICE && options[1] == StrId::STR_SCOPE_PROFILE);
      active = true;
      title = id;
      current = selected;
      callback = std::move(onSelect);
    }
    void close(int choice = -1) {
      assert(active && callback);
      active = false;
      auto cb = std::move(callback);
      if (choice >= 0) cb(choice);
    }
    template<class T> bool handleInput(MappedInputManager&, T) { return active; }
    void showMessage(const char*, const char*, const char**, int, int, std::nullptr_t) { active = true; }
  } optionPopup;
  void requestUpdate() {}
  bool handleCustomInput();
  void onRowAction(const fui::ActionEvent&);
  void openSourcePicker(int, SourceRow);
};
struct SettingsListActivity : SettingsSourceList {
  SourceRow sourceRow(int) const override;
};
struct SettingsActivity : SettingsSourceList {
  SourceRow sourceRow(int) const override;
  const char* valueText(const Setting& setting) {
""" + section(settings[settings.index("std::string SettingsActivity::settingValueText"):], "  if (setting.action == SettingAction::Network)\n", "  if (setting.type == SettingType::ENUM") + r"""
    return nullptr;
  }
};
""" + section(lists, "UiListActivity::RowTap UiListActivity::rowTapPart", "void UiListActivity::swipeDeleteTrampoline") + section(
    settings, "SettingsSourceList::SourceRow SettingsActivity::sourceRow", "void SettingsActivity::manageNetworkList"
) + section(root, "SettingsSourceList::SourceRow SettingsListActivity::sourceRow", "void SettingsListActivity::buildScreen") + picker[picker.index("bool SettingsSourceList::handleCustomInput"):] + r"""
int main() {
  using Action = SettingAction;
  SettingsActivity fixed;
  for (auto action : {Action::KOReaderSync, Action::Bluetooth}) assert(!fixed.valueText({action}));
  assert(!strcmp(fixed.valueText({Action::Plugins}), "STR_DISABLED"));
  SETTINGS.pluginsEnabled = true;
  assert(!strcmp(fixed.valueText({Action::Plugins}), "STR_ENABLED"));
  for (int rotation = 0; rotation < 4; ++rotation) {
    for (auto action : {Action::Network, Action::OPDSBrowser, Action::KOReaderSync, Action::Bluetooth,
                        Action::Reader, Action::Controls}) {
      for (bool device : {false, true}) {
        SettingsActivity network;
        SettingsListActivity groups;
        for (int fixedIndex : {0, 1, 4, 5}) assert(!groups.sourceRow(fixedIndex).item);
        const bool reader = action == Action::Reader, controls = action == Action::Controls;
        const bool group = reader || controls;
        SettingsSourceList& a = group ? static_cast<SettingsSourceList&>(groups) : network;
        const int index = a.index = reader ? 2 : controls ? 3 : 1;
        const bool wifi = action == Action::Network;
        const bool selectable = group || wifi || action == Action::OPDSBrowser;
        const auto title = group ? SETTINGS_SECTION_TITLES[index] : wifi ? StrId::STR_WIFI_NETWORKS : StrId::STR_OPDS_SERVERS;
        a.settings[index] = {action, title};
        const State initial{wifi ? device : !device, wifi ? !device : device, false,
                            reader ? device : !device, reader ? !device : device};
        SETTINGS = initial;
        a.rowItems_[index-1].label = "First row";
        a.rowItems_[index].actionValue = index;
        a.rowItems_[index].label = "OPDS Servers";
        if (group) {
          const auto row = groups.sourceRow(index);
          assert(row.item == &a.rowItems_[index]);
          a.rowItems_[index].value = row.useDevice ? tr(STR_SCOPE_DEVICE) : tr(STR_SCOPE_PROFILE);
        } else {
          a.rowItems_[index].value = network.valueText(a.settings[index]);
        }
        fui::DeviceContext panel{};
        panel.hasTouch = true;
        panel.width = rotation % 2 ? 960 : 540;
        panel.height = rotation % 2 ? 540 : 960;
        panel.safeArea = {8, 8, 8, 8};
        if (rotation == 0) panel.safeArea.top = 24;
        if (rotation == 1) panel.safeArea.right = 24;
        if (rotation == 2) panel.safeArea.bottom = 24;
        if (rotation == 3) panel.safeArea.left = 24;
        a.app.setDevice(panel);
        auto theme = a.app.theme();
        theme.listInset = rotation % 2 ? 18 : 0;
        theme.listScrollSide = rotation < 2 ? 0 : 1;
        a.app.setTheme(theme);
        a.app.setScreen([](auto& screen, void* user) {
          fui::ListProps props;
          auto& owner = *static_cast<SettingsSourceList*>(user);
          props.items = &owner.rowItems_[owner.index-1];
          props.count = 2;
          props.valueInset = VALUE_INSET;
          props.action = 1;
          props.partialTrailingRow = true;
          screen.syncListViewport(static_cast<SettingsSourceList*>(user)->nav, props, 2);
          screen.list(props);
        }, &a);
        a.app.on(1, [](const fui::ActionEvent& e, void* user) {
          auto pending = e;
          RenderLock::pending = &pending;
          static_cast<SettingsSourceList*>(user)->onRowAction(pending);
          RenderLock::pending = nullptr;
        }, &a);
        a.app.render();
        const auto value = a.uiTarget.value;
        assert(value.empty() == !selectable);
        const auto unchanged = [&] {
          assert(SETTINGS == initial);
        };
        auto tap = [&](int x) {
          SETTINGS = initial;
          a.opened = -1;
          fui::InputSnapshot s{};
          s.touchX = a.mappedInput.tx = x;
          s.touchY = a.mappedInput.ty = a.uiTarget.row.y + a.uiTarget.row.height / 2;
          s.touchReleased = true;
          assert(a.app.route(s));
        };
        auto& menu = a.optionPopup;
        tap(panel.width / 4);
        assert(a.opened == index && !menu.active);
        unchanged();
        a.render(RenderLock{});
        assert(a.backgroundPaints == 1);
        a.nav.selected = index;
        assert(!a.handleCustomInput());
        a.mappedInput.hold = true;
        assert(a.handleCustomInput() == selectable);
        unchanged();
        if (!selectable) {
          tap(panel.width - 45);
          assert(a.opened == index && !menu.active);
          continue;
        }
        const int current = device ? 0 : 1;
        assert(menu.active && menu.current == current && menu.title == title);
        a.render(RenderLock{});
        assert(a.backgroundPaints == 1);
        activityManager.current += 2;  // Open and close the control center.
        a.render(RenderLock{});
        a.render(RenderLock{});
        assert(menu.active && menu.current == current && a.backgroundPaints == 2);
        menu.close();
        unchanged();
        for (int x : {int(value.x), value.right() - 1}) {
          tap(x);
          assert(a.opened == -1 && menu.active && menu.current == current && menu.title == title);
          unchanged();
          menu.close();
          unchanged();
          tap(x);
          menu.close(current);
          unchanged();
          tap(x);
          menu.close(1 - current);
          auto expected = initial;
          if (reader) expected.useDeviceReader = !device;
          else if (controls) expected.useDeviceControls = !device;
          else if (wifi) expected.useDeviceWifi = !device;
          else expected.useDeviceOpds = !device;
          assert(!menu.active && SETTINGS == expected);
        }
        a.ready = false;
        tap(value.x);
        assert(a.opened == -1 && !menu.active);
        unchanged();
        a.ready = true;
        ProfileSource::failed = true;
        tap(value.x);
        menu.close(1 - current);
        assert(menu.active && a.redrawPopupBackground);
        a.render(RenderLock{});
        assert(a.backgroundPaints == 3 && !a.redrawPopupBackground);
        unchanged();
        ProfileSource::failed = false;
      }
    }
  }
}
"""
with tempfile.TemporaryDirectory() as directory:
    cpp = Path(directory) / "sources.cpp"
    executable = Path(directory) / "sources"
    cpp.write_text(harness)
    ui = ROOT / "freeink-sdk/libs/ui/FreeInkUI"
    subprocess.run(["c++", "-std=c++20", "-I", str(ui / "include"), str(ui / "src/FreeInkUI.cpp"),
                    str(cpp), "-o", str(executable)], check=True)
    subprocess.run([str(executable)], check=True)
print("Settings and Connectivity source controls passed")
