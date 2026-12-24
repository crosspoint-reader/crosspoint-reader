#pragma once

#include <GfxRenderer.h>
#include <HalDisplay.h>
#include <HalGPIO.h>
#include <OrderedDither.h>

// Selection can populate the same pixel cache before the reader visits a page.
class EpubImageDitherScope {
 public:
  EpubImageDitherScope(GfxRenderer& renderer, bool hasGrayscaleImages)
      : absolute(hasGrayscaleImages && !gpio.deviceIsX3() &&
                 (display.getController() == HalDisplay::Controller::UC8279 || BoardConfig::isPicco()) &&
                 renderer.grayscaleCapabilities(HalDisplay::GrayscaleMode::Absolute).supported()),
        grayscale(renderer.grayscaleCapabilities(absolute ? HalDisplay::GrayscaleMode::Absolute
                                                          : HalDisplay::GrayscaleMode::Overlay)),
        renderer(renderer) {
    if (!hasGrayscaleImages || !grayscale.supported() || display.isInverted()) return;

    // The SDK reports one image palette per panel, in normal polarity.
    static imageops::OrderedGrayMap grayMap;
    static const bool hasGrayMap = [] {
      uint8_t levels[4];
      display.imageGrayLevels(levels);
      return imageops::buildOrderedGrayMap(grayMap, levels);
    }();
    if (hasGrayMap) renderer.setImageDitherGrayMap(&grayMap);
  }

  ~EpubImageDitherScope() { renderer.setImageDitherGrayMap(nullptr); }
  EpubImageDitherScope(const EpubImageDitherScope&) = delete;
  EpubImageDitherScope& operator=(const EpubImageDitherScope&) = delete;

  const bool absolute;
  const HalDisplay::GrayscaleCapabilities grayscale;

 private:
  GfxRenderer& renderer;
};
