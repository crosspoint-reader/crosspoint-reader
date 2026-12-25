#pragma once

#include <Runtime.h>

namespace pdf {

struct JpegInfo {
  int width = 0;
  int height = 0;
  int parts = 0;  // color components
  bool progressive = false;
  int adobeTransform = -1;  // -1 without Adobe's marker
};
bool readJpegInfo(const cpm::Vec<uint8_t>& data, JpegInfo& info);

// One row of samples for each part, from the top down. Parts that were not asked for are null.
using JpegRow = void (*)(void* context, const uint8_t* const* parts);

// `eighth` gives an eighth of the size (rounded up) and is the only way to read a large progressive file.
// Returns false if nothing or only a part could be decoded.
bool decodeJpeg(const cpm::Vec<uint8_t>& data, int partsWanted, bool eighth, JpegRow row, void* context);
bool mustReduceJpeg(const JpegInfo& info);

}  // namespace pdf
