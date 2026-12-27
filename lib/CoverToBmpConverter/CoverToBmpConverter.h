#pragma once

#include <string>

class CoverToBmpConverter {
 public:
  // Converts a JPEG, PNG or GIF file to BMP; a BMP is copied unchanged and ignores all options.
  // destBmpPath must not exist and appears only when complete. A thumbHeight above 0 makes a 1-bit thumbnail
  // and ignores the last two options.
  static bool coverFileToBmpFile(const std::string& imagePath, const std::string& destBmpPath, int thumbHeight = 0,
                                 bool cropped = false, bool originalThresholds = false);

  // Gray-UI builds only. Stores an 8-bit gray copy of a JPEG or PNG after the pixels of the 1- or 2-bit BMP
  // already made from it, for the 16-level sleep screen. When the image cannot be converted, a "<bmpPath>.nogray"
  // marker stops later attempts.
  // Returns false only when the BMP itself is damaged.
  static bool addGrayCopy(const std::string& imagePath, const std::string& bmpPath, bool cropped);
};
