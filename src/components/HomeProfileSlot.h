#pragma once

#include <algorithm>

namespace profile_picker {
// The rest of the Home status bar belongs to Control Center.
struct HeaderSlot {
  int left;
  int width;
  int statusTop;
  int bottom;
  int statusShift;
  bool contains(int x, int y) const { return x >= left && x < left + width && y >= 0 && y < bottom; }
};

inline HeaderSlot headerSlot(int contentLeft, int contentWidth, int contentTop, int statusTop, int statusHeight) {
  const int width = contentWidth / 3;
  // Keep the touch and cover boundaries fixed when fitting the whole row below the bezel.
  const int bottom = std::max(contentTop, statusTop - 3) + statusHeight + 6;
  const int rowTop = std::max(contentTop, statusTop);
  return {contentLeft + (contentWidth - width) / 2, width, rowTop, bottom, rowTop - statusTop};
}
}  // namespace profile_picker
