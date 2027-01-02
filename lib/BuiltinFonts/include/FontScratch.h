#pragma once

#include <FreeInkType.h>

#include <cstdint>
#include <new>

// Codepoints collected by the prewarm scan and the outline raster's working memory. They are
// never needed at once, so they share about 2 KB.
class FontScratch {
 public:
  static constexpr unsigned MAX_CODES = 512;
  using Bands = freeink::inktype::Workspace;
  using Codes = uint32_t[MAX_CODES + 1];
  static_assert(sizeof(Bands) <= sizeof(Codes));

  void beginScan() {
    new (&codes_) Codes;
    phase_ = Phase::Scan;
  }
  bool scanning() const { return phase_ == Phase::Scan; }
  uint32_t* codes() { return codes_; }

  // The scanned text stays valid until the last font has been prewarmed.
  void beginPrewarm() { phase_ = Phase::Prewarm; }
  void finish() {
    new (&bands_) Bands;
    phase_ = Phase::Raster;
  }

  // Null while the memory holds codepoints.
  Bands* raster() { return phase_ == Phase::Raster ? &bands_ : nullptr; }

 private:
  enum class Phase : uint8_t { Raster, Scan, Prewarm };
  Phase phase_ = Phase::Raster;
  union {
    Bands bands_{};
    Codes codes_;
  };
};
