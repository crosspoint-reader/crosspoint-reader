#pragma once

class GfxRenderer {
 public:
  int width = 480;
  int height = 800;
  int getScreenWidth() const { return width; }
  int getScreenHeight() const { return height; }
};
