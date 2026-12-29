#include "Bitmap.h"

#include <ImageOpsConfig.h>
#include <Logging.h>

#if CROSSPOINT_ACCELERATED_IMAGES
#include <ImageOps.h>
#endif

#include <algorithm>
#include <cstdlib>
#include <cstring>

// ============================================================================
// IMAGE PROCESSING OPTIONS
// ============================================================================
// Dithering is applied when converting high-color BMPs to the display's native
// 2-bit (4-level) grayscale. Images whose palette entries all map to native
// gray levels (0, 85, 170, 255 ±21) are mapped directly without dithering.
// For cover images, dithering is done in JpegToBmpConverter.cpp instead.
constexpr bool USE_ATKINSON = true;  // Use Atkinson dithering instead of Floyd-Steinberg
// ============================================================================

Bitmap::~Bitmap() {
  delete[] errorCurRow;
  delete[] errorNextRow;

  delete atkinsonDitherer;
  delete fsDitherer;
}

uint16_t Bitmap::readLE16(HalFile& f) {
  const int c0 = f.read();
  const int c1 = f.read();
  const auto b0 = static_cast<uint8_t>(c0 < 0 ? 0 : c0);
  const auto b1 = static_cast<uint8_t>(c1 < 0 ? 0 : c1);
  return static_cast<uint16_t>(b0) | (static_cast<uint16_t>(b1) << 8);
}

uint32_t Bitmap::readLE32(HalFile& f) {
  const int c0 = f.read();
  const int c1 = f.read();
  const int c2 = f.read();
  const int c3 = f.read();

  const auto b0 = static_cast<uint8_t>(c0 < 0 ? 0 : c0);
  const auto b1 = static_cast<uint8_t>(c1 < 0 ? 0 : c1);
  const auto b2 = static_cast<uint8_t>(c2 < 0 ? 0 : c2);
  const auto b3 = static_cast<uint8_t>(c3 < 0 ? 0 : c3);

  return static_cast<uint32_t>(b0) | (static_cast<uint32_t>(b1) << 8) | (static_cast<uint32_t>(b2) << 16) |
         (static_cast<uint32_t>(b3) << 24);
}

const char* Bitmap::errorToString(BmpReaderError err) {
  switch (err) {
    case BmpReaderError::Ok:
      return "Ok";
    case BmpReaderError::FileInvalid:
      return "FileInvalid";
    case BmpReaderError::SeekStartFailed:
      return "SeekStartFailed";
    case BmpReaderError::NotBMP:
      return "NotBMP (missing 'BM')";
    case BmpReaderError::DIBTooSmall:
      return "DIBTooSmall (<40 bytes)";
    case BmpReaderError::BadPlanes:
      return "BadPlanes (!= 1)";
    case BmpReaderError::UnsupportedBpp:
      return "UnsupportedBpp (expected 1, 2, 4, 8, 24, or 32)";
    case BmpReaderError::UnsupportedCompression:
      return "UnsupportedCompression (expected BI_RGB or BI_BITFIELDS for 32bpp)";
    case BmpReaderError::BadDimensions:
      return "BadDimensions";
    case BmpReaderError::ImageTooLarge:
      return "ImageTooLarge (max 2048x3072)";
    case BmpReaderError::PaletteTooLarge:
      return "PaletteTooLarge";

    case BmpReaderError::SeekPixelDataFailed:
      return "SeekPixelDataFailed";
    case BmpReaderError::BufferTooSmall:
      return "BufferTooSmall";

    case BmpReaderError::OomRowBuffer:
      return "OomRowBuffer";
    case BmpReaderError::OomDitherer:
      return "OomDitherer";
    case BmpReaderError::ShortReadRow:
      return "ShortReadRow";
  }
  return "Unknown";
}

BmpReaderError Bitmap::parseHeaders() {
  // Any ditherer left from a previous file must go before this parse decides
  // anything: the read path keys off the raw pointers, and a row buffer sized
  // for the old width would overflow on this one.
  delete atkinsonDitherer;
  atkinsonDitherer = nullptr;
  delete fsDitherer;
  fsDitherer = nullptr;
  rowWindow_.invalidate();  // this parse seeks the file; the window no longer matches it
  rowWindowFailed = false;
  if (!file) return BmpReaderError::FileInvalid;
  if (!file.seek(baseOffset)) return BmpReaderError::SeekStartFailed;

  // --- BMP FILE HEADER ---
  const uint16_t bfType = readLE16(file);
  if (bfType != 0x4D42) return BmpReaderError::NotBMP;

  file.seekCur(8);
  bfOffBits = readLE32(file) + baseOffset;  // absolute, so every later seek lands in this bitmap

  // --- DIB HEADER ---
  const uint32_t biSize = readLE32(file);
  if (biSize < 40) return BmpReaderError::DIBTooSmall;

  width = static_cast<int32_t>(readLE32(file));
  const auto rawHeight = static_cast<int32_t>(readLE32(file));
  topDown = rawHeight < 0;
  height = topDown ? -rawHeight : rawHeight;

  const uint16_t planes = readLE16(file);
  bpp = readLE16(file);
  const uint32_t comp = readLE32(file);
  const bool validBpp = bpp == 1 || bpp == 2 || bpp == 4 || bpp == 8 || bpp == 24 || bpp == 32;

  if (planes != 1) return BmpReaderError::BadPlanes;
  if (!validBpp) return BmpReaderError::UnsupportedBpp;
  // Allow BI_RGB (0) for all, and BI_BITFIELDS (3) for 32bpp which is common for BGRA masks.
  if (!(comp == 0 || (bpp == 32 && comp == 3))) return BmpReaderError::UnsupportedCompression;

  file.seekCur(12);  // biSizeImage, biXPelsPerMeter, biYPelsPerMeter
  colorsUsed = readLE32(file);
  // BMP spec: colorsUsed==0 means default (2^bpp for paletted formats)
  if (colorsUsed == 0 && bpp <= 8) colorsUsed = 1u << bpp;
  if (colorsUsed > 256u) return BmpReaderError::PaletteTooLarge;
  file.seekCur(4);  // biClrImportant

  if (width <= 0 || height <= 0) return BmpReaderError::BadDimensions;

  // Safety limits to prevent memory issues on ESP32
  constexpr int MAX_IMAGE_WIDTH = 2048;
  constexpr int MAX_IMAGE_HEIGHT = 3072;
  if (width > MAX_IMAGE_WIDTH || height > MAX_IMAGE_HEIGHT) {
    return BmpReaderError::ImageTooLarge;
  }

  // Pre-calculate Row Bytes to avoid doing this every row
  rowBytes = (width * bpp + 31) / 32 * 4;

  for (int i = 0; i < 256; i++) paletteLum[i] = static_cast<uint8_t>(i);
  // The palette follows the DIB header, which is longer than 40 bytes for V4/V5 files.
  if (colorsUsed > 0 && !file.seek(baseOffset + 14 + biSize)) return BmpReaderError::SeekPixelDataFailed;
  if (colorsUsed > 0) {
    for (uint32_t i = 0; i < colorsUsed; i++) {
      uint8_t rgb[4];
      file.read(rgb, 4);  // Read B, G, R, Reserved in one go
      paletteLum[i] = (77u * rgb[2] + 150u * rgb[1] + 29u * rgb[0]) >> 8;
    }
  }

  if (!file.seek(bfOffBits)) {
    return BmpReaderError::SeekPixelDataFailed;
  }

  // Check if palette luminances map cleanly to the display's 4 native gray levels.
  // Native levels are 0, 85, 170, 255 — i.e. values where (lum >> 6) is lossless.
  // If all palette entries are near a native level, we can skip dithering entirely.
  nativePalette = bpp <= 2;  // 1-bit and 2-bit are always native
  if (!nativePalette && bpp <= 8 && colorsUsed > 0) {
    nativePalette = true;
    for (uint32_t i = 0; i < colorsUsed; i++) {
      const uint8_t lum = paletteLum[i];
      const uint8_t level = lum >> 6;            // quantize to 0-3
      const uint8_t reconstructed = level * 85;  // back to 0, 85, 170, 255
      if (lum > reconstructed + 21 || lum + 21 < reconstructed) {
        nativePalette = false;  // luminance is too far from any native level
        break;
      }
    }
  }

  // Decide pixel processing strategy:
  //  - Native palette → direct mapping, no processing needed
  //  - High-color + dithering enabled → error-diffusion dithering (Atkinson or Floyd-Steinberg)
  //  - High-color + dithering disabled → simple quantization (no error diffusion)
  const bool highColor = !nativePalette;
  if (highColor && dithering) {
    if (USE_ATKINSON) {
      atkinsonDitherer = new (std::nothrow) AtkinsonDitherer(width, originalThresholds);
      if (!atkinsonDitherer || !atkinsonDitherer->isValid()) {
        delete atkinsonDitherer;
        atkinsonDitherer = nullptr;
        LOG_ERR("BMP", "OOM: Atkinson ditherer or row buffers");
        return BmpReaderError::OomDitherer;
      }
    } else {
      fsDitherer = new (std::nothrow) FloydSteinbergDitherer(width, originalThresholds);
      if (!fsDitherer || !fsDitherer->isValid()) {
        delete fsDitherer;
        fsDitherer = nullptr;
        LOG_ERR("BMP", "OOM: Floyd-Steinberg ditherer or row buffers");
        return BmpReaderError::OomDitherer;
      }
    }
  }

  return BmpReaderError::Ok;
}

// packed 2bpp output, 0 = black, 1 = dark gray, 2 = light gray, 3 = white
BmpReaderError Bitmap::readNextRow(uint8_t* data, uint8_t* rowBuffer) const {
  // Note: rowBuffer should be pre-allocated by the caller to size 'rowBytes'
  const size_t rowBytesSz = static_cast<size_t>(rowBytes);
  // ~128 rows per refill, clamped so tiny rows stay cheap and huge rows
  // (wider than the clamp) get one row per read, no worse than unbuffered.
  const size_t window = rowBytesSz * 128 < 8192 ? rowBytesSz * 128 : 8192;
  const size_t cap = rowBytesSz > window ? rowBytesSz : window;
  if (!rowWindowFailed && rowWindow_.capacity() < cap) {
    // A reused Bitmap (Home's cover cache) can parse a wider image than the
    // one that sized the window, so grow it here.
    if (!rowWindow_.allocate(cap)) {
      LOG_ERR("BMP", "OOM: row window (%u bytes), falling back to per-row reads", static_cast<unsigned>(cap));
      rowWindowFailed = true;  // per image: parseHeaders() allows a retry
    }
  }
  if (rowWindowFailed) {
    if (file.read(rowBuffer, rowBytes) != rowBytes) return BmpReaderError::ShortReadRow;
  } else if (!rowWindow_.serveRow(rowBuffer, rowBytesSz, [this](uint8_t* dst, size_t want) {
               return file.read(dst, static_cast<int>(want));
             })) {
    return BmpReaderError::ShortReadRow;
  }

  prevRowY += 1;

  uint8_t* outPtr = data;
  uint8_t currentOutByte = 0;
  int bitShift = 6;
  int currentX = 0;

  // Helper lambda to pack 2bpp color into the output stream
  auto packPixel = [&](const uint8_t lum) {
    uint8_t color;
    if (atkinsonDitherer) {
      color = atkinsonDitherer->processPixel(adjustPixel(lum), currentX);
    } else if (fsDitherer) {
      color = fsDitherer->processPixel(adjustPixel(lum), currentX);
    } else {
      if (nativePalette) {
        // Palette matches native gray levels: direct mapping (still apply brightness/contrast/gamma)
        color = static_cast<uint8_t>(adjustPixel(lum) >> 6);
      } else {
        // Non-native palette with dithering disabled: simple quantization
        color = quantize(adjustPixel(lum), currentX, prevRowY);
      }
    }
    currentOutByte |= (color << bitShift);
    if (bitShift == 0) {
      *outPtr++ = currentOutByte;
      currentOutByte = 0;
      bitShift = 6;
    } else {
      bitShift -= 2;
    }
    currentX++;
  };

#if CROSSPOINT_ACCELERATED_IMAGES
  const auto packDecodedRow = [&]() {
    // One full 1-bit SIMD block; BGR24 reuses the same bounded scratch.
    constexpr int CHUNK_PIXELS = 128;
    alignas(16) uint8_t pixels[CHUNK_PIXELS];
    for (int first = 0; first < width; first += CHUNK_PIXELS) {
      const int count = std::min(CHUNK_PIXELS, width - first);
      if (bpp == 24) {
        imageops::bgr24ToGraySpan(rowBuffer + first * 3, pixels, count);
        for (int i = 0; i < count; ++i) packPixel(pixels[i]);
      } else {
        imageops::unpackIndexSpan(rowBuffer, pixels, count, static_cast<imageops::IndexDepth>(bpp), first);
        for (int i = 0; i < count; ++i) packPixel(paletteLum[pixels[i]]);
      }
    }
  };
#endif

  uint8_t lum;

  switch (bpp) {
    case 32: {
      const uint8_t* p = rowBuffer;
      for (int x = 0; x < width; x++) {
        lum = (77u * p[2] + 150u * p[1] + 29u * p[0]) >> 8;
        packPixel(lum);
        p += 4;
      }
      break;
    }
    case 24: {
#if CROSSPOINT_ACCELERATED_IMAGES
      packDecodedRow();
#else
      const uint8_t* p = rowBuffer;
      for (int x = 0; x < width; x++) {
        lum = (77u * p[2] + 150u * p[1] + 29u * p[0]) >> 8;
        packPixel(lum);
        p += 3;
      }
#endif
      break;
    }
    case 8: {
      for (int x = 0; x < width; x++) {
        packPixel(paletteLum[rowBuffer[x]]);
      }
      break;
    }
    case 4: {
#if CROSSPOINT_ACCELERATED_IMAGES
      packDecodedRow();
#else
      for (int x = 0; x < width; x++) {
        const uint8_t nibble = (x & 1) ? (rowBuffer[x >> 1] & 0x0F) : (rowBuffer[x >> 1] >> 4);
        packPixel(paletteLum[nibble]);
      }
#endif
      break;
    }
    case 2: {
#if CROSSPOINT_ACCELERATED_IMAGES
      if (nativePalette && !atkinsonDitherer && !fsDitherer) {
        bool identity = true;
        for (int i = 0; i < 4; ++i) {
          if ((adjustPixel(paletteLum[i]) >> 6) != i) identity = false;
        }
        if (identity) {
          const int bytes = (width + 3) / 4;
          memcpy(data, rowBuffer, bytes);
          if (width & 3) data[bytes - 1] &= static_cast<uint8_t>(0xffu << (8 - (width & 3) * 2));
          break;
        }
      }
      packDecodedRow();
#else
      for (int x = 0; x < width; x++) {
        lum = paletteLum[(rowBuffer[x >> 2] >> (6 - ((x & 3) * 2))) & 0x03];
        packPixel(lum);
      }
#endif
      break;
    }
    case 1: {
#if CROSSPOINT_ACCELERATED_IMAGES
      if (nativePalette && !atkinsonDitherer && !fsDitherer) {
        // Spread four source bits into the low bit of four 2bpp lanes.
        static constexpr uint8_t SPREAD[16] = {0, 1, 4, 5, 16, 17, 20, 21, 64, 65, 68, 69, 80, 81, 84, 85};
        const unsigned zero = adjustPixel(paletteLum[0]) >> 6;
        const unsigned one = adjustPixel(paletteLum[1]) >> 6;
        for (int x = 0; x < width; x += 4) {
          const uint8_t packed = rowBuffer[x >> 3];
          const uint8_t nibble = (x & 4) ? packed & 0x0f : packed >> 4;
          const uint8_t lanes = SPREAD[nibble];
          data[x >> 2] = static_cast<uint8_t>(lanes * one | (lanes ^ 0x55u) * zero);
        }
        if (width & 3) data[(width - 1) / 4] &= static_cast<uint8_t>(0xffu << (8 - (width & 3) * 2));
        break;
      }
      packDecodedRow();
#else
      for (int x = 0; x < width; x++) {
        // Get palette index (0 or 1) from bit at position x
        const uint8_t palIndex = (rowBuffer[x >> 3] & (0x80 >> (x & 7))) ? 1 : 0;
        // Use palette lookup for proper black/white mapping
        lum = paletteLum[palIndex];
        packPixel(lum);
      }
#endif
      break;
    }
    default:
      return BmpReaderError::UnsupportedBpp;
  }

  if (atkinsonDitherer)
    atkinsonDitherer->nextRow();
  else if (fsDitherer)
    fsDitherer->nextRow();

  // Flush remaining bits if width is not a multiple of 4
  if (bitShift != 6) *outPtr = currentOutByte;

  return BmpReaderError::Ok;
}

BmpReaderError Bitmap::readRowGray(const int y, uint8_t* gray, uint8_t* rowBuffer) const {
  rowWindow_.invalidate();  // the seek below moves the file; drop the window first
  const uint32_t fileRow = topDown ? y : height - 1 - y;
  if (!file.seek(bfOffBits + fileRow * rowBytes)) return BmpReaderError::SeekPixelDataFailed;
  if (file.read(rowBuffer, rowBytes) != rowBytes) return BmpReaderError::ShortReadRow;

  switch (bpp) {
    case 32:
    case 24: {
#if CROSSPOINT_ACCELERATED_IMAGES
      if (bpp == 24) {
        imageops::bgr24ToGraySpan(rowBuffer, gray, width);
        break;
      }
#endif
      const int step = bpp / 8;
      const uint8_t* p = rowBuffer;
      for (int x = 0; x < width; x++, p += step) gray[x] = (77u * p[2] + 150u * p[1] + 29u * p[0]) >> 8;
      break;
    }
    case 8:
      for (int x = 0; x < width; x++) gray[x] = paletteLum[rowBuffer[x]];
      break;
#if CROSSPOINT_ACCELERATED_IMAGES
    case 4:
    case 2:
    case 1:
      imageops::unpackIndexSpan(rowBuffer, gray, width, static_cast<imageops::IndexDepth>(bpp));
      for (int x = 0; x < width; x++) gray[x] = paletteLum[gray[x]];
      break;
#else
    case 4:
      for (int x = 0; x < width; x++)
        gray[x] = paletteLum[(x & 1) ? (rowBuffer[x >> 1] & 0x0F) : (rowBuffer[x >> 1] >> 4)];
      break;
    case 2:
      for (int x = 0; x < width; x++) gray[x] = paletteLum[(rowBuffer[x >> 2] >> (6 - ((x & 3) * 2))) & 0x03];
      break;
    case 1:
      for (int x = 0; x < width; x++) gray[x] = paletteLum[(rowBuffer[x >> 3] & (0x80 >> (x & 7))) ? 1 : 0];
      break;
#endif
    default:
      return BmpReaderError::UnsupportedBpp;
  }
  return BmpReaderError::Ok;
}

BmpReaderError Bitmap::rewindToData() const {
  rowWindow_.invalidate();  // the seek below moves the file; drop the window first
  if (!file.seek(bfOffBits)) {
    return BmpReaderError::SeekPixelDataFailed;
  }

  // Reset dithering when rewinding
  if (fsDitherer) fsDitherer->reset();
  if (atkinsonDitherer) atkinsonDitherer->reset();

  return BmpReaderError::Ok;
}

bool Bitmap::lacksGrayCopy(const std::string& path) {
  HalFile file;
  if (!Storage.openFileForRead("BMP", path, file)) return false;
  Bitmap bitmap(file);
  if (bitmap.parseHeaders() != BmpReaderError::Ok || file.size() < bitmap.dataEnd()) return true;
  if (bitmap.getBpp() > 2 || Storage.exists((path + ".nogray").c_str())) return false;
  Bitmap gray(file, false, false, bitmap.dataEnd());
  return gray.parseHeaders() != BmpReaderError::Ok || gray.getBpp() != 8 || gray.getWidth() != bitmap.getWidth() ||
         gray.getHeight() != bitmap.getHeight() || file.size() < gray.dataEnd();
}
