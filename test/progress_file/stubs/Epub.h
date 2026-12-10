#pragma once
#include <string>
struct Epub {
  Epub(const std::string&, const char*) {}
  std::string getCachePath() const { return "/book"; }
  bool load(bool, bool) { return true; }
  int getSpineItemsCount() const { return 10; }
  int getBookSize() const { return 1; }
  float calculateProgress(int spine, float fraction) const { return (spine + fraction) / 10.0f; }
};
