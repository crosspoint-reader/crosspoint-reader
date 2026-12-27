#pragma once

#include <HalStorage.h>

#include <cstdint>
#include <string>

#include "BitmapHelpers.h"
#include "RowWindow.h"

enum class BmpReaderError : uint8_t {
  Ok = 0,
  FileInvalid,
  SeekStartFailed,

  NotBMP,
  DIBTooSmall,

  BadPlanes,
  UnsupportedBpp,
  UnsupportedCompression,

  BadDimensions,
  ImageTooLarge,
  PaletteTooLarge,

  SeekPixelDataFailed,
  BufferTooSmall,
  OomRowBuffer,
  ShortReadRow,
  OomDitherer,
};

class Bitmap {
 public:
  static const char* errorToString(BmpReaderError err);

  // baseOffset: where the bitmap starts in the file (a second bitmap stored
  // after the first one's pixel data starts at that one's dataEnd()).
  explicit Bitmap(HalFile& file, bool dithering = false, bool originalThresholds = false, uint32_t baseOffset = 0)
      : file(file), dithering(dithering), originalThresholds(originalThresholds), baseOffset(baseOffset) {}
  ~Bitmap();
  BmpReaderError parseHeaders();
  BmpReaderError readNextRow(uint8_t* data, uint8_t* rowBuffer) const;
  BmpReaderError rewindToData() const;
  // Unprocessed luminance of display-order row y (0 = top); leaves readNextRow()'s dither state alone.
  BmpReaderError readRowGray(int y, uint8_t* gray, uint8_t* rowBuffer) const;
  int getWidth() const { return width; }
  int getHeight() const { return height; }
  bool isTopDown() const { return topDown; }
  bool hasGreyscale() const { return bpp > 1; }
  int getRowBytes() const { return rowBytes; }
  bool is1Bit() const { return bpp == 1; }
  uint16_t getBpp() const { return bpp; }
  HalFile& source() const { return file; }
  // File offset just past the pixel data.
  uint32_t dataEnd() const { return bfOffBits + static_cast<uint32_t>(rowBytes) * static_cast<uint32_t>(height); }
  // True when the bitmap at `path` is damaged, or when it is a 1- or 2-bit one
  // with no complete 8-bit gray copy of the same size after its pixel data and
  // no "<path>.nogray" marker beside it.
  static bool lacksGrayCopy(const std::string& path);
  bool hasNativePalette() const { return nativePalette; }

 private:
  static uint16_t readLE16(HalFile& f);
  static uint32_t readLE32(HalFile& f);

  HalFile& file;
  bool dithering = false;
  bool originalThresholds = false;
  uint32_t baseOffset = 0;
  int width = 0;
  int height = 0;
  bool topDown = false;
  uint32_t bfOffBits = 0;
  uint16_t bpp = 0;
  uint32_t colorsUsed = 0;
  bool nativePalette = false;  // true if all palette entries map to native gray levels
  int rowBytes = 0;
  uint8_t paletteLum[256] = {};

  // Dithering state (mutable for const methods)
  mutable int16_t* errorCurRow = nullptr;
  mutable int16_t* errorNextRow = nullptr;
  mutable int prevRowY = -1;  // Track row progression for error propagation

  mutable AtkinsonDitherer* atkinsonDitherer = nullptr;
  mutable FloydSteinbergDitherer* fsDitherer = nullptr;

  // Read-ahead window over the raw pixel rows (see RowWindow.h): one file
  // read serves many rows, so a per-row read's ~0.1ms FS-call overhead
  // stops dominating cover-tile draws. Rule: any code that moves the file
  // must drop the window first — parseHeaders(), rewindToData() and
  // readRowGray() invalidate at entry. The window grows when a reused bitmap
  // parses wider rows. rowWindowFailed latches until the next parseHeaders()
  // after an allocation failure and falls back to per-row reads (exact
  // pre-window behavior).
  mutable RowWindow rowWindow_;
  mutable bool rowWindowFailed = false;
};
