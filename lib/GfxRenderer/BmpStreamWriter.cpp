#include "BmpStreamWriter.h"

#include <Logging.h>
#include <Memory.h>
#include <Print.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <algorithm>
#include <cstring>

#include "BitmapHelpers.h"

bool calculateBmpOutputSize(const int sourceWidth, const int sourceHeight, const int targetWidth,
                            const int targetHeight, const bool crop, int& outputWidth, int& outputHeight) {
  if (sourceWidth <= 0 || sourceHeight <= 0) return false;

  outputWidth = sourceWidth;
  outputHeight = sourceHeight;
  if (targetWidth <= 0 || targetHeight <= 0 || (sourceWidth == targetWidth && sourceHeight == targetHeight)) {
    return true;
  }

  const float scaleToFitWidth = static_cast<float>(targetWidth) / sourceWidth;
  const float scaleToFitHeight = static_cast<float>(targetHeight) / sourceHeight;
  const float scale = crop ? std::max(scaleToFitWidth, scaleToFitHeight) : std::min(scaleToFitWidth, scaleToFitHeight);
  outputWidth = std::max(1, static_cast<int>(sourceWidth * scale));
  outputHeight = std::max(1, static_cast<int>(sourceHeight * scale));
  return true;
}

BmpStreamWriter::BmpStreamWriter() = default;
BmpStreamWriter::~BmpStreamWriter() = default;

bool BmpStreamWriter::begin(Print& output, const int width, const int height, const bool oneBit,
                            const bool originalThresholds, const bool gray8) {
  if (width <= 0 || height <= 0) return false;

  this->output = &output;
  this->width = width;
  this->height = height;
  this->oneBit = oneBit && !gray8;
  this->gray8 = gray8;
  const int bitsPerPixel = gray8 ? 8 : (this->oneBit ? 1 : 2);
  bytesPerRow = (width * bitsPerPixel + 31) / 32 * 4;

  packedRow = makeUniqueNoThrow<uint8_t[]>(bytesPerRow);
  if (!packedRow) {
    LOG_ERR("BMP", "OOM: BMP row buffer (%d bytes)", bytesPerRow);
    return false;
  }

  if (this->oneBit) {
    atkinson1BitDitherer = makeUniqueNoThrow<Atkinson1BitDitherer>(width);
    if (!atkinson1BitDitherer || !atkinson1BitDitherer->isValid()) {
      LOG_ERR("BMP", "OOM: 1-bit ditherer");
      return false;
    }
  } else if (!gray8) {
    atkinsonDitherer = makeUniqueNoThrow<AtkinsonDitherer>(width, originalThresholds);
    if (!atkinsonDitherer || !atkinsonDitherer->isValid()) {
      LOG_ERR("BMP", "OOM: 2-bit ditherer");
      return false;
    }
  }

  if (!writeBmpHeader(output, width, height, bitsPerPixel, BmpRowOrder::TopDown)) {
    LOG_ERR("BMP", "Failed to write BMP header");
    return false;
  }
  return true;
}

bool BmpStreamWriter::writeRow(const uint8_t* grayRow, const int y) {
  if (!output || !grayRow || y < 0 || y >= height) return false;
  memset(packedRow.get(), 0, bytesPerRow);

  if (gray8) {
    for (int x = 0; x < width; x++) packedRow[x] = adjustPixel(grayRow[x]);
  } else if (oneBit) {
    for (int x = 0; x < width; x++) {
      packedRow[x / 8] |= atkinson1BitDitherer->processPixel(grayRow[x], x) << (7 - x % 8);
    }
    atkinson1BitDitherer->nextRow();
  } else {
    for (int x = 0; x < width; x++) {
      const uint8_t gray = adjustPixel(grayRow[x]);
      packedRow[(x * 2) / 8] |= atkinsonDitherer->processPixel(gray, x) << (6 - (x * 2) % 8);
    }
    atkinsonDitherer->nextRow();
  }

  if (output->write(packedRow.get(), bytesPerRow) != static_cast<size_t>(bytesPerRow)) {
    LOG_ERR("BMP", "Failed to write row %d", y);
    return false;
  }
  if (++rowsSinceYield >= 8) {
    rowsSinceYield = 0;
    vTaskDelay(1);
  }
  return true;
}

uint8_t* BmpStreamWriter::getScratchRow() {
  if (!scratchRow) {
    scratchRow = makeUniqueNoThrow<uint8_t[]>(width);
    if (!scratchRow) LOG_ERR("BMP", "OOM: scaled row buffer (%d bytes)", width);
  }
  return scratchRow.get();
}

bool GrayRowScaler::begin(const int sourceWidth, const int sourceHeight, BmpStreamWriter& output) {
  if (sourceWidth <= 0 || sourceHeight <= 0) return false;

  this->sourceWidth = sourceWidth;
  outputWidth = output.getWidth();
  outputHeight = output.getHeight();
  this->output = &output;

  if (sourceWidth == outputWidth && sourceHeight == outputHeight) return true;

  scaleX = (static_cast<uint32_t>(sourceWidth) << 16) / outputWidth;
  scaleY = (static_cast<uint32_t>(sourceHeight) << 16) / outputHeight;
  nextOutputBoundary = scaleY;
  rowSums = makeUniqueNoThrow<uint32_t[]>(outputWidth);
  if (!rowSums) {
    LOG_ERR("BMP", "OOM: scaling accumulator (%u bytes)", outputWidth * sizeof(uint32_t));
    return false;
  }
  if (!output.getScratchRow()) return false;
  return true;
}

bool GrayRowScaler::writeRow(const uint8_t* sourceRow, const int sourceY) {
  if (!output || !sourceRow) return false;
  if (!rowSums) return output->writeRow(sourceRow, sourceY);

  for (int outputX = 0; outputX < outputWidth; outputX++) {
    const int sourceStart = (static_cast<uint32_t>(outputX) * scaleX) >> 16;
    int sourceEnd = (static_cast<uint32_t>(outputX + 1) * scaleX) >> 16;
    if (sourceEnd > sourceWidth) sourceEnd = sourceWidth;
    if (sourceEnd <= sourceStart) sourceEnd = sourceStart + 1;
    for (int sourceX = sourceStart; sourceX < sourceEnd; sourceX++) rowSums[outputX] += sourceRow[sourceX];
  }
  accumulatedSourceRows++;

  const uint32_t sourceBoundary = static_cast<uint32_t>(sourceY + 1) << 16;
  while (sourceBoundary >= nextOutputBoundary && currentOutputY < outputHeight) {
    uint8_t* outputRow = output->getScratchRow();
    for (int outputX = 0; outputX < outputWidth; outputX++) {
      const int sourceStart = (static_cast<uint32_t>(outputX) * scaleX) >> 16;
      int sourceEnd = (static_cast<uint32_t>(outputX + 1) * scaleX) >> 16;
      if (sourceEnd > sourceWidth) sourceEnd = sourceWidth;
      if (sourceEnd <= sourceStart) sourceEnd = sourceStart + 1;
      outputRow[outputX] = rowSums[outputX] / ((sourceEnd - sourceStart) * accumulatedSourceRows);
    }
    if (!output->writeRow(outputRow, currentOutputY++)) return false;

    nextOutputBoundary = static_cast<uint32_t>(currentOutputY + 1) * scaleY;
    if (sourceBoundary >= nextOutputBoundary) continue;
    memset(rowSums.get(), 0, outputWidth * sizeof(uint32_t));
    accumulatedSourceRows = 0;
  }
  return true;
}
