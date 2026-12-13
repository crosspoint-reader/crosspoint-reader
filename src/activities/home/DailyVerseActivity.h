#pragma once

#include <string>

#include "activities/Activity.h"

class DailyVerseActivity final : public Activity {
  int verseCount = 0;
  int currentIndex = 0;
  bool usingSdFile = false;
  std::string currentRef;
  std::string currentText1;
  std::string currentText2;

  void scanSdFile();
  void loadVerse(int index);
  void parseLine(const std::string& line);
  void selectInitialVerse();

 public:
  explicit DailyVerseActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : Activity("DailyVerse", renderer, mappedInput) {}
  void onEnter() override;
  void loop() override;
  void render(RenderLock&&) override;
};
