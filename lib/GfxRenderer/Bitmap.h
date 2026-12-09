#pragma once

#include <HalStorage.h>

#include <cstdint>
#include <string>

#include "BitmapHelpers.h"
#include "RowWindow.h"

#pragma pack(push, 1)
struct BmpHeader {
  struct {
    uint16_t bfType;
    uint32_t bfSize;
    uint16_t bfReserved1;
    uint16_t bfReserved2;
    uint32_t bfOffBits;
  } fileHeader;
  struct {
    uint32_t biSize;
    int32_t biWidth;
    int32_t biHeight;
    uint16_t biPlanes;
    uint16_t biBitCount;
    uint32_t biCompression;
    uint32_t biSizeImage;
    int32_t biXPelsPerMeter;
    int32_t biYPelsPerMeter;
    uint32_t biClrUsed;
    uint32_t biClrImportant;
  } infoHeader;
  struct RgbQuad {
    uint8_t rgbBlue;
    uint8_t rgbGreen;
    uint8_t rgbRed;
    uint8_t rgbReserved;
  };
  RgbQuad colors[2];
};
#pragma pack(pop)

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
  // True for a 1- or 2-bit bitmap at `path` with nothing stored after its
  // pixel data and no "<path>.nogray" marker beside it: its 8-bit gray copy
  // has not been attempted yet.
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
