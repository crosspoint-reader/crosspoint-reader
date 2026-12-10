#pragma once
#include <string>
struct Xtc {
  Xtc(const std::string&, const char*) {}
  std::string getCachePath() const { return "/book"; }
  bool load() { return true; }
  uint32_t getPageCount() const { return 100; }
  int calculateProgress(uint32_t page) const { return static_cast<int>(page); }
};
