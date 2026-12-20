#pragma once

#include <algorithm>
#include <cstdint>

// A page position that survives re-pagination. Images do not advance the
// visible-text offset, so several pages can start at the same one: the image
// pages, then the text after them. pageAtOffset counts from the first.
struct TextAnchor {
  static constexpr uint16_t LAST_PAGE = UINT16_MAX;

  uint32_t offset = 0;
  uint16_t pageAtOffset = LAST_PAGE;

  // Offset a build must reach before every page this anchor can name exists.
  uint32_t buildTarget() const { return pageAtOffset == 0 ? offset : offset + 1; }

  // Whether first..last, the pages laid out so far at this offset, include the named one.
  bool isWithin(const uint16_t first, const uint16_t last) const {
    return pageAtOffset != LAST_PAGE && last >= first && last - first >= pageAtOffset;
  }

  // first and last are the pages the current layout has at this offset.
  uint16_t resolve(const uint16_t first, const uint16_t last) const {
    return static_cast<uint16_t>(std::min<uint32_t>(static_cast<uint32_t>(first) + pageAtOffset, last));
  }
};
