#pragma once

#include <cstdint>
#include <string>

#include "activities/Activity.h"

class DailyVerseActivity final : public Activity {
  uint32_t sdFileSize = 0;
  uint32_t currentOffset = 0;
  uint32_t nextOffset = 0;
  int builtinIndex = 0;
  bool usingSdFile = false;
  std::string currentRef;
  std::string currentText1;
  std::string currentText2;

  void initSource();
  void loadBuiltinVerse(int index);
  bool loadSdVerseAt(uint32_t offset, bool alignToNextLine);
  void loadSdPrevVerse();
  void loadSdRandomVerse();
  void parseLine(const std::string& line);
  void selectInitialVerse();

 public:
  explicit DailyVerseActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : Activity("DailyVerse", renderer, mappedInput) {}
  void onEnter() override;
  void loop() override;
  void render(RenderLock&&) override;
};
