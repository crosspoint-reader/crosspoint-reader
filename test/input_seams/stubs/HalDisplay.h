#pragma once

#include <cstdint>

class HalDisplay {
 public:
  // Matches lib/hal/HalDisplay.h.
  enum RefreshMode { FULL_REFRESH, HALF_REFRESH, FAST_REFRESH };
  enum class GrayscaleMode : uint8_t { Overlay, Absolute, Direct };
  enum class GrayscaleBase : uint8_t { Separate, Combined };

  // Reading waveform hook used by ReaderUtils::ReaderRefreshScope.
  void setReaderRefresh(bool) {}
  void setInverted(bool) {}
};

inline HalDisplay display;
