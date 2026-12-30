#pragma once

#include "ProfilePicker.h"
#include "ReaderProfile.h"
#include "activities/Activity.h"
#include "components/OptionPopup.h"

class ProfileActivity final : public Activity {
  enum class ProfileEdit : uint8_t { Rename, Add };
  static_assert(profile_picker::Page::SIZE <= UINT8_MAX);
  OptionPopup optionPopup;
  bool pickingProfile = false;
  profile_picker::Page page{};
  ReaderProfile::Name names[profile_picker::Page::SIZE]{};

  void openProfiles(uint32_t first);
  void manageProfile();
  void manageOther(uint32_t row);
  void promptAdd();
  void confirmSwitch(uint32_t row);
  void confirmDelete(uint32_t row);
  void editProfileName(ProfileEdit edit, uint8_t row = profile_picker::Page::ACTIVE_ROW);
  void profileError(const char* message = nullptr);

 public:
  ProfileActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : Activity("Profiles", renderer, mappedInput) {}
  void onEnter() override;
  void loop() override;
  void render(RenderLock&&) override;
};
