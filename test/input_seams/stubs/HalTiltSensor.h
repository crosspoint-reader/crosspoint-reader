#pragma once

class HalTiltSensor {
 public:
  bool wasTiltedForward() const { return false; }
  bool wasTiltedBack() const { return false; }
};

inline HalTiltSensor halTiltSensor;
