#pragma once

#include <algorithm>
#include <cstdint>

// Scaled-glyph rules shared by text drawing and measurement. No dependency on
// GfxRenderer, so the host tests exercise them directly.
namespace scaledGlyph {

// SUP/SUB glyphs draw at half size.
constexpr int SUP_SUB_SCALE_NUM = 1;
constexpr int SUP_SUB_SCALE_DEN = 2;

// Synthesized small caps draw the full-size capitals at this scale.
constexpr int SMALL_CAPS_SCALE_NUM = 3;
constexpr int SMALL_CAPS_SCALE_DEN = 4;

// Destination size of n source pixels scaled by scaleNum/scaleDen, rounded up so edge
// rows and columns aren't clipped.
constexpr int scaledExtent(const int n, const int scaleNum, const int scaleDen) {
  return (n * scaleNum + scaleDen - 1) / scaleDen;
}

// Placement of a glyph drawn at scaleNum/scaleDen. Marks are placed from the boxes of both glyphs.
struct Box {
  int left, top, width, height;
};
constexpr Box scaledBox(const Box& box, const int scaleNum, const int scaleDen) {
  return {box.left * scaleNum / scaleDen, box.top * scaleNum / scaleDen, scaledExtent(box.width, scaleNum, scaleDen),
          scaledExtent(box.height, scaleNum, scaleDen)};
}

// 12.4 fixed-point advance of one glyph: halved for SUP/SUB, scaled for a small cap
// synthesized from the full-size capital. A small cap from the smaller companion font
// already has its own size, so its advance is kept.
constexpr int32_t advanceFP(const int32_t advance, const bool supSub, const bool smallCap,
                            const bool fromCompanionFont) {
  if (supSub) return (advance * SUP_SUB_SCALE_NUM + SUP_SUB_SCALE_DEN / 2) / SUP_SUB_SCALE_DEN;
  if (smallCap && !fromCompanionFont) {
    return (advance * SMALL_CAPS_SCALE_NUM + SMALL_CAPS_SCALE_DEN / 2) / SMALL_CAPS_SCALE_DEN;
  }
  return advance;
}

// Source pixels [begin, end) that destination pixel dst covers along one axis of length
// srcLen, scaled by scaleNum/scaleDen <= 1.
struct SrcSpan {
  int begin;
  int end;
};

constexpr SrcSpan srcSpan(const int dst, const int srcLen, const int scaleNum, const int scaleDen) {
  const int begin = dst * scaleDen / scaleNum;
  const int end = std::min(srcLen, std::max(begin + 1, ((dst + 1) * scaleDen + scaleNum - 1) / scaleNum));
  return {begin, end};
}

// 2bpp level (0 white .. 3 black) of destination pixel (dstX, dstY) of a srcW-wide glyph
// scaled by scaleNum/scaleDen <= 1. rows is srcSpan(dstY, srcH, ...), computed once per
// destination row. Each source pixel counts by the part of it the destination pixel
// covers, so strokes keep their weight; the mean is rounded. sample(x, y) returns the
// source level 0..3.
template <typename Sample>
inline int downscaledLevel(const Sample& sample, const int srcW, const SrcSpan rows, const int dstX, const int dstY,
                           const int scaleNum, const int scaleDen) {
  const SrcSpan cols = srcSpan(dstX, srcW, scaleNum, scaleDen);
  int coverage = 0;
  for (int y = rows.begin; y < rows.end; y++) {
    const int wy = std::min((y + 1) * scaleNum, (dstY + 1) * scaleDen) - std::max(y * scaleNum, dstY * scaleDen);
    for (int x = cols.begin; x < cols.end; x++) {
      const int wx = std::min((x + 1) * scaleNum, (dstX + 1) * scaleDen) - std::max(x * scaleNum, dstX * scaleDen);
      coverage += sample(x, y) * wx * wy;
    }
  }
  const int area = scaleDen * scaleDen;  // full weight of one destination pixel
  return (2 * coverage + area) / (2 * area);
}

// 2bpp level (0 white .. 3 black) of a pixel of a glyph enlarged by scale256/256 >= 1,
// from interpolated coverage in 16.16 (0 .. 3 << 16). Interpolation widens the one-pixel
// edge to about scale pixels; steepening the ramp by scale around half coverage keeps
// the outline in place and the edge about one pixel wide.
constexpr int upscaledLevel(const int32_t coverage, const int scale256) {
  constexpr int32_t half = 3 << 15;
  // Drop-cap layout clamps to this range; clamping here also bounds the product.
  const int32_t steep = half + (coverage - half) * std::clamp(scale256, 256, 4096) / 256;
  return (std::clamp(steep, int32_t{0}, int32_t{3 << 16}) + (1 << 15)) >> 16;
}

}  // namespace scaledGlyph
