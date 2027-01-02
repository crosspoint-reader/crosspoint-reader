#pragma once

#include <cstdint>

// Groups distinct codepoints by font and style before the page is drawn.
class FontScratch {
 public:
  static constexpr unsigned MAX_CODES = 512;

  void beginScan() { scanning_ = true; }
  bool scanning() const { return scanning_; }
  uint32_t* codes() { return codes_; }
  void beginPrewarm() { scanning_ = false; }
  void finish() { scanning_ = false; }

 private:
  bool scanning_ = false;
  uint32_t codes_[MAX_CODES + 1]{};
};
