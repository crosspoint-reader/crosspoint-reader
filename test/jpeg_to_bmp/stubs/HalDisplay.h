#pragma once

struct JpegTestDisplay {
  int width = 240;
  int height = 160;
  int getDisplayWidth() const { return width; }
  int getDisplayHeight() const { return height; }
};
inline JpegTestDisplay display;
