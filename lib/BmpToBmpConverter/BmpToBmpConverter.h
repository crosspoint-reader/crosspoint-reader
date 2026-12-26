#pragma once

class HalFile;
class Print;

class BmpToBmpConverter {
  static bool bmpFileToBmpStreamInternal(HalFile& bmpFile, Print& bmpOut, bool crop, bool originalThresholds,
                                         bool gray8Requested);

 public:
  // Scales a BMP to the portrait display the way book covers are converted: crop or fit, then one Atkinson
  // pass into a 2-bit BMP. 1-bit sources stay 1-bit so B/W images keep the B/W refresh path.
  static bool bmpFileToBmpStream(HalFile& bmpFile, Print& bmpOut, bool crop, bool originalThresholds);
  // Same crop or fit, as an undithered 8-bit gray BMP for the 16-level sleep screen. 1-bit sources also
  // become 8-bit.
  static bool bmpFileToGray8BmpStream(HalFile& bmpFile, Print& bmpOut, bool crop);
};
