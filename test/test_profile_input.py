"""Exercise the profile picker and real popup input routing without an e-paper display."""

from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
popup = (ROOT / 'src/components/OptionPopup.h').read_text()
activity = (ROOT / 'src/activities/home/ProfileActivity.cpp').read_text()
snapshot = (ROOT / 'src/components/UiAppHelpers.h').read_text()


def section(source, start, end):
    return source[source.index(start):source.index(end, source.index(start))]


harness = r"""
#include <FreeInkApp.h>
#include <atomic>
#include <cassert>
#include <functional>
#include <string>
#include <vector>
#include "activities/home/ProfilePicker.h"
#define tr(id) #id
namespace fui = freeink::ui;
namespace haptic_feedback { void touchAction() {} }
struct MappedInputManager {
  enum class Button { NavPrevious, NavNext, Confirm, Back };
  enum class SwipeDir { None, Up, Down };
  enum Gesture { Idle, Tap, Hold, Next, Confirm, HoldButton, Back } gesture = Idle;
  int row = 0;
  bool wasScreenLongPress(int& x, int& y) const { x = 5; y = row*20+5; return gesture == Hold; }
  bool wasScreenTapped(int& x, int& y) const { x = 5; y = row*20+5; return gesture == Tap; }
  bool wasScreenTouchDown(int&, int&) const { return false; }
  bool isScreenTouchHeld(int&, int&) const { return false; }
  bool wasScreenTouchReleased() const { return false; }
  SwipeDir wasSwipe() const { return SwipeDir::None; }
  bool wasPressed(Button b) const { return b == Button::NavNext && gesture == Next; }
  bool wasReleased(Button b) const {
    return (b == Button::Confirm && gesture == Confirm) || (b == Button::Back && gesture == Back);
  }
  bool wasLongPressed(Button b, unsigned long ms) const {
    assert(b == Button::Confirm && ms == 1000);
    return gesture == HoldButton;
  }
};
""" + section(snapshot, "inline freeink::ui::InputSnapshot touchSnapshotFrom", "\n}") + r"""
}
struct OptionPopup {
""" + section(popup, "  void show(const char* titleStr, const char* const*", "  void show(StrId titleId, std::vector") + \
    section(popup, "  bool handleInput(", "  bool processRender(") + r"""
  bool isActive() const { return active; }
  void publishRows() {
    interactions.beginPublishCycle();
    fui::OptionDialogProps props;
""" + section(popup, "    props.inputMask =", "    props.titleText.") + r"""
    for (int16_t i=0; i<static_cast<int>(ownedStrings.size()); ++i) {
      interactions.addInteraction({{0, static_cast<int16_t>(i*20), 100, 20}, ACTION_OPTION,
                                   i, props.inputMask, fui::StateNormal, 0});
    }
    interactions.publish();
    uiReady = true;
  }
""" + popup[popup.index('  static constexpr int MAX_VISIBLE_OPTIONS'):] + r"""
struct RenderLock {};
static int switches, restarts, deletions;
void silentRestart() { ++restarts; }
void serviceProfileScan() {}
struct Store { bool writable = true; bool saveToFile() { return writable; } } SETTINGS;
struct ReaderProfile {
  using Name = char[25];
  enum class Removal { Removed, Incomplete };
  static uint32_t active() { return 0; }
  static uint32_t count() { return 2-deletions; }
  static uint32_t idLimit() { return 3; }
  static bool contains(uint32_t id) { return !id || (id==2 && !deletions); }
  static const char* name() { return "Alice"; }
  static bool readName(uint32_t id, Name& n) { assert(id==2); strcpy(n,"Bob"); return true; }
  static bool selectOnRestart(uint32_t id) { assert(id==2); ++switches; return true; }
  static Removal removeInactive(uint32_t id, const std::string& n, void(*)()) {
    assert(id==2 && n=="Bob"); ++deletions; return Removal::Removed;
  }
};
struct ProfileActivity {
  MappedInputManager mappedInput;
  OptionPopup optionPopup;
  bool pickingProfile = false;
  profile_picker::Page page{};
  ReaderProfile::Name names[profile_picker::Page::SIZE]{};
  void loop();
  void openProfiles(uint32_t);
  void confirmDelete(uint32_t);
  void confirmSwitch(uint32_t);
  void promptAdd() { assert(false); }
  void manageProfile();
  void manageOther(uint32_t);
  enum class ProfileEdit { Rename };
  int renameRow = -1;
  void editProfileName(ProfileEdit, uint32_t row=0) { renameRow = row; }
  void profileError(const char* = nullptr);
  void finish() {}
  void requestUpdate() {}
};
""" + section(activity, "void ProfileActivity::profileError(", "void ProfileActivity::editProfileName(") + \
    section(activity, "void ProfileActivity::loop()", "void ProfileActivity::render(") + \
    section(activity, "void ProfileActivity::confirmDelete(", "void ProfileActivity::promptAdd(") + r"""
int main() {
  using Input = MappedInputManager;
  ProfileActivity view;
  auto& popup = view.optionPopup;
  auto send = [&](Input::Gesture gesture, int row=0) {
    view.mappedInput = {gesture, row};
    view.loop();
  };
  for (bool touch : {true,false}) {
    switches = restarts = deletions = 0;
    view.openProfiles(0);
    send(Input::Hold, 1);  // no hit table until first paint
    assert(view.pickingProfile);
    popup.publishRows();
    for (auto action : {Input::Hold, Input::Tap}) {
      send(action, 0);
      assert(popup.headline=="Alice" && popup.ownedStrings.size()==2);
      assert(popup.ownedStrings[0]=="STR_PROFILE_RENAME" && popup.ownedStrings[1]=="STR_CANCEL");
      popup.publishRows();
      send(Input::Confirm);
      assert(view.renameRow==0 && !switches && !deletions);
      view.openProfiles(0);
      popup.publishRows();
    }
    send(Input::Hold, 2);
    send(Input::Hold, 4);
    assert(view.pickingProfile && popup.isActive());
    if (!touch) send(Input::Next);
    send(touch ? Input::Tap : Input::Confirm, 1);
    assert(!view.pickingProfile && popup.isActive() && popup.title=="Bob");
    assert(popup.message=="STR_PROFILE_SWITCH" && popup.ownedStrings.size()==2);
    assert(popup.selectedIndex==0 && popup.ownedStrings[0]=="STR_CANCEL" && popup.ownedStrings[1]=="STR_CONFIRM");
    popup.publishRows();
    send(Input::Confirm);
    assert(!popup.isActive() && !switches && !restarts && !deletions);
    for (bool writable : {false, true}) {
      SETTINGS.writable = writable;
      view.openProfiles(0);
      popup.publishRows();
      if (!touch) send(Input::Next);
      send(touch ? Input::Tap : Input::Confirm, 1);
      popup.publishRows();
      if (!touch) send(Input::Next);
      send(touch ? Input::Tap : Input::Confirm, 1);
      if (!writable) {
        assert(popup.isActive() && popup.message=="STR_PROFILE_LOAD_FAILED" && !switches && !restarts);
        popup.publishRows();
        send(Input::Confirm);
      }
    }
    assert(switches == 1 && restarts == 1 && !popup.isActive());
    auto manageOther = [&] {
      view.openProfiles(0);
      popup.publishRows();
      if (!touch) send(Input::Next);
      send(touch ? Input::Hold : Input::HoldButton, 1);
      assert(!view.pickingProfile && popup.title=="STR_PROFILE_MANAGE" && popup.headline=="Bob");
      assert(popup.ownedStrings.size()==3 && popup.ownedStrings[1]=="STR_RENAME" &&
             popup.ownedStrings[2]=="STR_PROFILE_DELETE");
      popup.publishRows();
      send(Input::Idle);
      assert(popup.isActive() && !deletions && switches==1);
    };
    manageOther();
    send(Input::Tap, 1);
    assert(view.renameRow==1 && switches==1 && restarts==1);
    for (auto answer : {Input::Back, Input::Confirm, Input::Tap}) {
      manageOther();
      send(Input::Tap, 2);
      assert(popup.title=="STR_PROFILE_DELETE" && popup.headline=="Bob");
      assert(popup.selectedIndex==0 && popup.ownedStrings[0]=="STR_CANCEL");
      popup.publishRows();
      send(Input::Idle);  // mapped input suppresses release of the original hold
      assert(popup.isActive() && !deletions && switches==1);
      send(answer, 1);
      assert(deletions == (answer==Input::Tap) && switches==1 && restarts==1);
    }
    assert(view.pickingProfile && popup.ownedStrings.size()==2);
  }
}
"""
with tempfile.TemporaryDirectory() as directory:
    cpp = Path(directory) / "profile-input.cpp"
    executable = cpp.with_suffix("")
    cpp.write_text(harness)
    ui = ROOT / "freeink-sdk/libs/ui/FreeInkUI"
    subprocess.run(["c++", "-std=c++20", "-I", str(ROOT / "src"), "-I", str(ui / "include"),
                    str(ui / "src/FreeInkUI.cpp"), str(cpp), "-o", str(executable)], check=True)
    subprocess.run([str(executable)], check=True)
print("Profile popup input passed")
