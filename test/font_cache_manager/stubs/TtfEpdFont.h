#pragma once

#include <cstdint>

#define CROSSPOINT_VECTOR_FONTS 1

class TtfEpdFont {
 public:
  int buildCalls = 0;
  int incrementalCalls = 0;

  void clearCache() {}
  void releaseResidentCaches() {}
  bool build(const char*, uint8_t) {
    ++buildCalls;
    return true;
  }
  bool addCoverage(const char*, uint8_t) {
    ++incrementalCalls;
    return false;
  }
};
