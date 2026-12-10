#pragma once

#include <HalDisplay.h>

class GfxRenderer {
 public:
  // Matches the production GfxRenderer::Orientation declaration order. It is
  // an unscoped enum in production, so both GfxRenderer::Portrait and
  // GfxRenderer::Orientation::Portrait are valid.
  enum Orientation : uint8_t {
    Portrait = 0,
    LandscapeClockwise = 1,
    PortraitInverted = 2,
    LandscapeCounterClockwise = 3,
  };

  struct GrayscaleCapabilities {
    HalDisplay::GrayscaleBase base = HalDisplay::GrayscaleBase::Combined;
  };

  Orientation getOrientation() const { return orientation; }
  void setOrientation(const Orientation next) { orientation = next; }

  int getScreenWidth() const { return 480; }
  int getScreenHeight() const { return 800; }

  void tapToLogical(const float nx, const float ny, int& x, int& y) const {
    x = static_cast<int>(nx * getScreenWidth());
    y = static_cast<int>(ny * getScreenHeight());
  }

  void displayBuffer(HalDisplay::RefreshMode) const {}
  void displayBufferAsync(HalDisplay::RefreshMode) const {}
  void displayGrayscaleBase(HalDisplay::RefreshMode = HalDisplay::HALF_REFRESH) const {}
  bool displayGrayscaleBase(HalDisplay::GrayscaleMode, HalDisplay::RefreshMode = HalDisplay::HALF_REFRESH) const {
    return true;
  }
  void waitRefreshComplete() const {}
  GrayscaleCapabilities grayscaleCapabilities() const { return {}; }

 private:
  Orientation orientation = Orientation::Portrait;
};
