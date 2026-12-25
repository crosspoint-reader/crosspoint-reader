#pragma once

#include "Canvas.h"
#include "Color.h"

namespace pdf {

// What an image dictionary says, from an XObject or an inline image.
struct ImageInfo {
  int width = 0;
  int height = 0;
  int bits = 8;
  bool stencil = false;  // painted with the fill color
  const ColorSpace* space = nullptr;
  float decode[8] = {};
  bool hasDecode = false;
  const FaxOptions* fax = nullptr;  // of an inline image
};

// An image reduced to about the size it is shown at.
struct Raster {
  int width = 0;
  int height = 0;
  uint8_t* gray = nullptr;   // for a stencil: coverage
  uint8_t* alpha = nullptr;  // null when opaque; the same size as `gray`
};

// `object` is the image XObject, or missing for an inline image. Closes `data`: PDFio reads one stream at a time.
bool decodeImage(const ImageInfo& info, const OpenedStream& data, Value object, int targetWidth, int targetHeight,
                 Raster& out);
// Shows only the parts that `mask` covers. Takes over the mask.
void applyAlpha(Raster& raster, Raster& mask);
void releaseRaster(Raster& raster);

// Draws the unit square of `matrix`.
void drawRaster(const Raster& raster, bool stencil, const Matrix& matrix, const Clip& clip, const Paint& paint);

}  // namespace pdf
