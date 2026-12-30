#include "ProfileActivity.h"

#include <I18n.h>
#include <KOReaderCredentialStore.h>
#include <Memory.h>

#include <cstdio>

#include "CrossPointSettings.h"
#include "SilentRestart.h"
#include "activities/util/KeyboardEntryActivity.h"
#include "util/TaskWatchdog.h"

namespace {
void serviceProfileScan() {
  resetTaskWatchdogIfSubscribed();
  delay(1);
}

bool copySettings(const ReaderProfile::SeedPaths& target) {
  return SETTINGS.saveForNewProfile(target.settings) && KOREADER_STORE.saveForNewProfile(target.sync);
}
}  // namespace

void ProfileActivity::profileError(const char* message) {
  const char* options[] = {tr(STR_OK_BUTTON)};
  optionPopup.showMessage(tr(STR_READER_PROFILE), message ? message : tr(STR_PROFILE_FAILED), options, 1, 0, nullptr);
}

void ProfileActivity::editProfileName(ProfileEdit edit, uint8_t row) {
  const char* initial = "";
  if (edit == ProfileEdit::Rename)
    initial = row == profile_picker::Page::ACTIVE_ROW ? ReaderProfile::name() : names[row - 1];
  auto keyboard = makeUniqueNoThrow<KeyboardEntryActivity>(renderer, mappedInput, tr(STR_PROFILE_NAME), initial,
                                                           ReaderProfile::NAME_BYTES, InputType::Text);
  if (!keyboard) {
    RenderLock lock;
    profileError();
    return;
  }
  startActivityForResult(std::move(keyboard), [this, edit, row](const ActivityResult& result) {
    if (result.isCancelled) {
      finish();
      return;
    }
    const auto& text = std::get<KeyboardResult>(result.data).text;
    if (edit == ProfileEdit::Rename) {
      const bool renamed =
          row == profile_picker::Page::ACTIVE_ROW
              ? ReaderProfile::renameActive(text, serviceProfileScan)
              : ReaderProfile::renameInactive(page.idAt(row), names[row - 1], text, serviceProfileScan);
      RenderLock lock;
      if (renamed) {
        finish();
      } else {
        profileError();
      }
      return;
    }
    const bool created = SETTINGS.saveToFile() && ReaderProfile::addOnRestart(text, copySettings, serviceProfileScan);
    RenderLock lock;
    if (!created) {
      profileError();
      return;
    }
    silentRestart();
  });
}

void ProfileActivity::onEnter() {
  Activity::onEnter();
  openProfiles(0);
  requestUpdate();
}

void ProfileActivity::loop() {
  int heldRow = -1;
  const auto update = [this] {
    if (optionPopup.isActive()) requestUpdate();
  };
  if (!optionPopup.handleInput(mappedInput, update, pickingProfile ? &heldRow : nullptr)) {
    finish();
    return;
  }
  if (heldRow < 0 || heldRow >= page.addRow()) return;
  if (heldRow > 0 && !names[heldRow - 1][0]) return;
  pickingProfile = false;
  if (heldRow == profile_picker::Page::ACTIVE_ROW) {
    manageProfile();
  } else {
    manageOther(heldRow);
  }
  requestUpdate();
}

void ProfileActivity::render(RenderLock&&) {
  if (!optionPopup.isActive()) return;
  renderer.clearScreen();
  optionPopup.processRender(renderer, mappedInput);
}

void ProfileActivity::confirmDelete(uint32_t row) {
  const char* options[] = {tr(STR_CANCEL), tr(STR_DELETE)};
  RenderLock lock;
  optionPopup.showMessage(
      tr(STR_PROFILE_DELETE), tr(STR_PROFILE_DELETE_CONFIRM), options, 2, 0,
      [this, row](int choice) {
        if (choice != 1) return;
        const auto result = ReaderProfile::removeInactive(page.idAt(row), names[row - 1], serviceProfileScan);
        if (result == ReaderProfile::Removal::Removed) {
          openProfiles(0);
          return;
        }
        const char* ok[] = {tr(STR_OK_BUTTON)};
        const auto message = result == ReaderProfile::Removal::Incomplete ? tr(STR_PROFILE_DELETE_INCOMPLETE)
                                                                          : tr(STR_PROFILE_DELETE_FAILED);
        RenderLock errorLock;
        optionPopup.showMessage(tr(STR_PROFILE_DELETE), message, ok, 1, 0, nullptr);
      },
      names[row - 1]);
}

void ProfileActivity::confirmSwitch(uint32_t row) {
  const char* options[] = {tr(STR_CANCEL), tr(STR_CONFIRM)};
  RenderLock lock;
  optionPopup.showMessage(names[row - 1], tr(STR_PROFILE_SWITCH), options, 2, 0, [this, row](int choice) {
    if (choice != 1) return;
    RenderLock switchLock;
    if (!SETTINGS.saveToFile() || !ReaderProfile::selectOnRestart(page.idAt(row))) {
      profileError(tr(STR_PROFILE_LOAD_FAILED));
      return;
    }
    silentRestart();
  });
}

void ProfileActivity::openProfiles(uint32_t first) {
  using profile_picker::Page;
  page = {first, ReaderProfile::active(), ReaderProfile::count()};
  if (!page.load(ReaderProfile::idLimit(), ReaderProfile::contains, serviceProfileScan)) {
    RenderLock lock;
    profileError(tr(STR_PROFILE_LOAD_FAILED));
    return;
  }
  char activeLabel[sizeof(ReaderProfile::Name) + 32];
  snprintf(activeLabel, sizeof(activeLabel), "%s · %s", tr(STR_PROFILE_ACTIVE), ReaderProfile::name());
  const char* labels[1 + Page::SIZE + 1 + 2] = {activeLabel};
  int count = 1;
  for (uint32_t row = 1; row < page.visible(); ++row) {
    auto& name = names[row - 1];
    if (!ReaderProfile::readName(page.idAt(row), name)) name[0] = 0;
    labels[count++] = name[0] ? name : tr(STR_PROFILE_LOAD_FAILED);
  }
  labels[count++] = tr(STR_PROFILE_ADD);
  if (first > 0) labels[count++] = tr(STR_PREV_PAGE);
  if (page.hasNext()) labels[count++] = tr(STR_NEXT_PAGE);

  RenderLock pickerLock;
  pickingProfile = true;
  optionPopup.show(tr(STR_READER_PROFILE), labels, count, Page::ACTIVE_ROW, [this](int row) {
    pickingProfile = false;
    if (row == Page::ACTIVE_ROW) {
      manageProfile();
    } else if (row == page.addRow()) {
      promptAdd();
    } else if (row == page.previousRow()) {
      openProfiles(page.first - Page::SIZE);
    } else if (row == page.nextRow()) {
      openProfiles(page.first + Page::SIZE);
    } else if (row > 0 && row < page.addRow() && names[row - 1][0]) {
      confirmSwitch(row);
    } else {
      RenderLock lock;
      profileError(tr(STR_PROFILE_LOAD_FAILED));
    }
  });
}

void ProfileActivity::manageProfile() {
  const char* options[] = {tr(STR_PROFILE_RENAME), tr(STR_CANCEL)};
  RenderLock lock;
  optionPopup.show(tr(STR_PROFILE_MANAGE), ReaderProfile::name(), options, 2, 0, [this](int choice) {
    if (choice == 0) editProfileName(ProfileEdit::Rename);
  });
}

void ProfileActivity::manageOther(uint32_t row) {
  const char* options[] = {tr(STR_CANCEL), tr(STR_RENAME), tr(STR_PROFILE_DELETE)};
  RenderLock lock;
  optionPopup.show(tr(STR_PROFILE_MANAGE), names[row - 1], options, 3, 0, [this, row](int choice) {
    if (choice == 1) editProfileName(ProfileEdit::Rename, row);
    if (choice == 2) confirmDelete(row);
  });
}

void ProfileActivity::promptAdd() {
  const char* options[] = {tr(STR_CANCEL), tr(STR_CONFIRM)};
  RenderLock lock;
  optionPopup.showMessage(tr(STR_PROFILE_ADD), tr(STR_PROFILE_CREATE), options, 2, 0, [this](int choice) {
    if (choice == 1) editProfileName(ProfileEdit::Add);
  });
}
