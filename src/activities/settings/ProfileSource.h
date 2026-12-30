#pragma once

// Called only by Connectivity, before opening a network client or starting a scan.
class ProfileSource {
 public:
  static bool setWifi(bool useDevice);
  static bool setOpds(bool useDevice);
};
