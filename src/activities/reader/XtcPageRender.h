#pragma once

#include <cstddef>
#include <cstdint>

#include "XtcZoom.h"

namespace xtcpage {

inline size_t bufferBytes(uint16_t width, uint16_t height, uint8_t bitDepth) {
  if (width == 0 || height == 0) {
    return 0;
  }
  if (bitDepth == 2) {
    return static_cast<size_t>(width) * ((static_cast<size_t>(height) + 7) / 8) * 2;
  }
  if (bitDepth == 1) {
    return ((static_cast<size_t>(width) + 7) / 8) * height;
  }
  return 0;
}

enum class PageFailure {
  Metadata,
  Load,
  Memory,
};

// The reader uses the same page-load screen for metadata and payload failures;
// only an allocation failure changes the message.
template <typename Renderer, typename Style>
void drawPageFailureScreen(Renderer& renderer, PageFailure failure, int fontId, Style style, const char* pageLoadText,
                           const char* memoryText) {
  const char* text = failure == PageFailure::Memory ? memoryText : pageLoadText;
  renderer.clearScreen();
  renderer.drawCenteredText(fontId, 300, text, true, style);
  renderer.displayBuffer();
}

enum class RenderPass {
  Mono,
  GrayscaleBase,
  GrayscaleLsb,
  GrayscaleMsb,
  GrayscaleCleanup,
};

// Returns true when this pass writes a pixel, with its black/white state.
inline bool passDrawsPixel(RenderPass pass, uint8_t value, bool& black) {
  switch (pass) {
    case RenderPass::Mono:
      if (value != 0) return false;
      black = true;
      return true;
    case RenderPass::GrayscaleBase:
    case RenderPass::GrayscaleCleanup:
      if (value < 1) return false;
      black = true;
      return true;
    case RenderPass::GrayscaleLsb:
      if (value != 1) return false;
      black = false;
      return true;
    case RenderPass::GrayscaleMsb:
      if (value != 1 && value != 2) return false;
      black = false;
      return true;
  }
  return false;
}

// Reads one packed source pixel. Returns false when the coordinate is outside
// the declared geometry, the bit depth is unsupported, or the buffer is short.
inline bool packedPixelAt(const uint8_t* page, size_t pageSize, uint16_t width, uint16_t height, uint8_t bitDepth,
                          uint16_t x, uint16_t y, uint8_t& value) {
  if (!page || width == 0 || height == 0 || x >= width || y >= height) {
    return false;
  }

  if (bitDepth == 2) {
    const size_t columnBytes = (static_cast<size_t>(height) + 7) / 8;
    const size_t planeSize = static_cast<size_t>(width) * columnBytes;
    if (planeSize > pageSize || planeSize > pageSize - planeSize) {
      return false;
    }

    const size_t column = static_cast<size_t>(width - 1 - x);
    const size_t offset = column * columnBytes + y / 8;
    const unsigned bit = 7u - static_cast<unsigned>(y % 8);
    const uint8_t plane1 = page[offset];
    const uint8_t plane2 = page[planeSize + offset];
    value = static_cast<uint8_t>((((plane1 >> bit) & 1u) << 1) | ((plane2 >> bit) & 1u));
    return true;
  }

  if (bitDepth == 1) {
    const size_t rowBytes = (static_cast<size_t>(width) + 7) / 8;
    if (rowBytes == 0 || rowBytes > pageSize / height) {
      return false;
    }

    const size_t rowStart = static_cast<size_t>(y) * rowBytes;
    value = static_cast<uint8_t>((page[rowStart + x / 8] >> (7u - x % 8u)) & 1u);
    return true;
  }

  return false;
}

// Destination-driven viewport pass for zoom or rational fit-width scaling.
// Unmapped destination pixels are left untouched so the caller's clearScreen
// supplies the background; mapped coordinates include the renderer-space origin.
template <typename DrawPixel>
bool renderViewportPass(const uint8_t* page, size_t pageSize, uint16_t width, uint16_t height, uint8_t bitDepth,
                        const xtczoom::Viewport& viewport, RenderPass pass, DrawPixel&& drawPixel) {
  if (!page || width == 0 || height == 0 || viewport.viewportWidth == 0 || viewport.viewportHeight == 0 ||
      (bitDepth != 1 && bitDepth != 2) || width != viewport.imageWidth || height != viewport.imageHeight ||
      pageSize < bufferBytes(width, height, bitDepth)) {
    return false;
  }

  for (uint16_t destY = 0; destY < viewport.viewportHeight; destY++) {
    for (uint16_t destX = 0; destX < viewport.viewportWidth; destX++) {
      uint16_t sourceX = 0;
      uint16_t sourceY = 0;
      if (!xtczoom::mapPixel(viewport, destX, destY, sourceX, sourceY)) {
        continue;
      }

      uint8_t value = 0;
      if (!packedPixelAt(page, pageSize, width, height, bitDepth, sourceX, sourceY, value)) {
        return false;
      }

      bool black = false;
      if (passDrawsPixel(pass, value, black)) {
        drawPixel(static_cast<uint16_t>(viewport.originX + destX), static_cast<uint16_t>(viewport.originY + destY),
                  black);
      }
    }
  }
  return true;
}

namespace detail {

template <typename Visitor>
bool forEachPixelInRect(const uint8_t* page, size_t pageSize, uint16_t width, uint16_t height, uint8_t bitDepth,
                        uint16_t clipWidth, uint16_t clipHeight, Visitor&& visitor) {
  if (!page || width == 0 || height == 0) {
    return false;
  }

  // The clip bounds the visited rectangle; width/height stay the packed source
  // stride and are still validated against the whole buffer.
  const uint16_t columns = clipWidth < width ? clipWidth : width;
  const uint16_t rows = clipHeight < height ? clipHeight : height;

  if (bitDepth == 2) {
    const size_t columnBytes = (static_cast<size_t>(height) + 7) / 8;
    const size_t planeSize = static_cast<size_t>(width) * columnBytes;
    if (planeSize > pageSize || planeSize > pageSize - planeSize) {
      return false;
    }

    const uint8_t* plane1 = page;
    const uint8_t* plane2 = page + planeSize;
    for (uint16_t y = 0; y < rows; y++) {
      const size_t byteInColumn = y / 8;
      const size_t bitInByte = 7 - (y % 8);
      for (uint16_t x = 0; x < columns; x++) {
        const size_t column = static_cast<size_t>(width - 1 - x);
        const size_t offset = column * columnBytes + byteInColumn;
        const uint8_t value =
            static_cast<uint8_t>((((plane1[offset] >> bitInByte) & 1) << 1) | ((plane2[offset] >> bitInByte) & 1));
        visitor(x, y, value);
      }
    }
    return true;
  }

  if (bitDepth == 1) {
    const size_t rowBytes = (static_cast<size_t>(width) + 7) / 8;
    if (rowBytes == 0 || rowBytes > pageSize / height) {
      return false;
    }

    for (uint16_t y = 0; y < rows; y++) {
      const size_t rowStart = static_cast<size_t>(y) * rowBytes;
      for (uint16_t x = 0; x < columns; x++) {
        const uint8_t value = static_cast<uint8_t>((page[rowStart + x / 8] >> (7 - (x % 8))) & 1);
        visitor(x, y, value);
      }
    }
    return true;
  }

  return false;
}

}  // namespace detail

// Visits packed page pixels in logical (x, y) order. 1-bit values are 0/1;
// 2-bit values are 0..3. Returns false without visiting when the buffer cannot
// hold the declared geometry.
template <typename Visitor>
bool forEachPixel(const uint8_t* page, size_t pageSize, uint16_t width, uint16_t height, uint8_t bitDepth,
                  Visitor&& visitor) {
  return detail::forEachPixelInRect(page, pageSize, width, height, bitDepth, width, height, visitor);
}

// Bounded variant: visits only x < clipWidth and y < clipHeight, while still
// decoding with the full declared page width/height.
template <typename Visitor>
bool forEachPixel(const uint8_t* page, size_t pageSize, uint16_t width, uint16_t height, uint8_t bitDepth,
                  uint16_t clipWidth, uint16_t clipHeight, Visitor&& visitor) {
  return detail::forEachPixelInRect(page, pageSize, width, height, bitDepth, clipWidth, clipHeight, visitor);
}

template <typename DrawPixel>
bool renderPass(const uint8_t* page, size_t pageSize, uint16_t width, uint16_t height, uint8_t bitDepth,
                RenderPass pass, DrawPixel&& drawPixel) {
  return forEachPixel(page, pageSize, width, height, bitDepth, [&](uint16_t x, uint16_t y, uint8_t value) {
    bool black = false;
    if (passDrawsPixel(pass, value, black)) {
      drawPixel(x, y, black);
    }
  });
}

template <typename DrawPixel>
bool renderPass(const uint8_t* page, size_t pageSize, uint16_t width, uint16_t height, uint8_t bitDepth,
                RenderPass pass, uint16_t clipWidth, uint16_t clipHeight, DrawPixel&& drawPixel) {
  // The page dimensions remain the source stride. Bounded traversal stops at
  // the visible screen so an oversized mixed-size page cannot stall the CPU
  // walking rows or columns that will never be drawn.
  return forEachPixel(page, pageSize, width, height, bitDepth, clipWidth, clipHeight,
                      [&](uint16_t x, uint16_t y, uint8_t value) {
                        bool black = false;
                        if (passDrawsPixel(pass, value, black)) {
                          drawPixel(x, y, black);
                        }
                      });
}

}  // namespace xtcpage
