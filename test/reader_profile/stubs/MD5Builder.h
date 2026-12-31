#pragma once
#include <cstdlib>
#include <string>

// Profile creation never authenticates.
struct MD5Builder {
  void begin() { std::abort(); }
  void add(const char*) {}
  void calculate() {}
  std::string toString() { return {}; }
};
