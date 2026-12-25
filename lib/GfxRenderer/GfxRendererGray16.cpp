// The 16-level gray frame: GfxRenderer's gray-edge plane and 16-level stills.
#include "GfxRenderer.h"

#if CROSSPOINT_GRAY_UI
#include <HalMemory.h>
#include <Logging.h>

#include <algorithm>
#include <cmath>
#include <cstring>

#include "../Memory/Memory.h"
#include "GlyphBitmap.h"
#include "RotateCoordinates.h"

namespace {
// A gray-frame buffer in PSRAM, allocated on first use and kept by the renderer.
bool ensureGrayBuffer(HalMemory::PsramBuffer& buffer, const size_t bytes, const char* name) {
  if (!buffer) buffer = HalMemory::allocatePsram(bytes);
  if (!buffer) LOG_ERR("GFX", "No PSRAM for the gray %s buffer (%u bytes)", name, static_cast<unsigned>(bytes));
  return static_cast<bool>(buffer);
}
}  // namespace

uint8_t GfxRenderer::grayUnder(const int px, const int py) const {
  const uint8_t ink = grayInk_[py * panelWidth + px];
  if (ink != GRAY_FOLLOWS_FB) return ink;
  return (frameBuffer[py * panelWidthBytes + (px >> 3)] & (0x80 >> (px & 7))) ? 0 : 15;
}

void GfxRenderer::grayBlend(const int x, const int y, const int target, const int coverage) const {
  if (coverage <= 0 || x < clipLeft_ || y < clipTop_ || x >= clipRight_ || y >= clipBottom_) return;
  int px, py;
  rotateCoordinates(orientation, x, y, &px, &py, panelWidth, panelHeight);
  if (px < 0 || px >= panelWidth || py < 0 || py >= panelHeight) return;
  const int under = grayUnder(px, py);
  grayInk_[py * panelWidth + px] = static_cast<uint8_t>(under + ((target - under) * std::min(coverage, 256)) / 256);
}

// Glyph coverage 1..3 of 3 (a 1-bit glyph is all 3) blended over what is under
// it: black text toward full ink, white text toward paper. The framebuffer
// already holds the glyph as solid, so where nothing recorded a level the page
// under black text is taken as white and under white text as black.
void GfxRenderer::recordGlyphInk(const uint8_t* bitmap, const int width, const int height,
                                 const glyphBitmap::Frame& physical, const bool twoBit, const bool state, int left,
                                 int top, int right, int bottom) const {
  left = std::max(left, 0);
  top = std::max(top, 0);
  right = std::min(right, width);
  bottom = std::min(bottom, height);
  const int target = state ? 15 : 0;
  for (int y = top; y < bottom; ++y) {
    for (int x = left; x < right; ++x) {
      const int source = y * width + x;
      const int coverage = twoBit ? (bitmap[source >> 2] >> (6 - (source & 3) * 2)) & 3
                                  : ((bitmap[source >> 3] >> (7 - (source & 7))) & 1) * 3;
      if (coverage == 0) continue;
      const int px = physical.x + x * physical.dxX + y * physical.dyX;
      const int py = physical.y + x * physical.dxY + y * physical.dyY;
      if (px < 0 || px >= panelWidth || py < 0 || py >= panelHeight) continue;
      uint8_t& ink = grayInk_[py * panelWidth + px];
      const int under = ink != GRAY_FOLLOWS_FB ? ink : 15 - target;
      ink = static_cast<uint8_t>(under + ((target - under) * coverage) / 3);
    }
  }
}

void GfxRenderer::clearGrayRect(const int x0, const int y0, const int x1, const int y1) const {
  for (int y = y0; y <= y1; ++y) {
    memset(grayInk_.get() + y * panelWidth + x0, GRAY_FOLLOWS_FB, x1 - x0 + 1);
  }
}

// The row spans of an arc cover pixels whose centre is within `radius` of the
// corner centre; the shape's true edge runs half a pixel further out. The
// pixels in that last half-step, which the spans left alone, get part ink.
void GfxRenderer::grayArcEdge(const int radius, const int innerRadius, const int cx, const int cy, const int xDir,
                              const int yDir, const int ink) const {
  // The qualifying pixels sit in thin rings -- (radius, radius+1) and, for
  // strokes, (innerRadius-1, innerRadius) -- so test the squared distance
  // first and sqrtf only the few ring pixels that need a coverage value.
  // The scan still visits every pixel of the corner box, but only ring
  // pixels pay the sqrtf, which is what made gray-frame UI composition
  // slow (~3ms per keypress with every key corner re-rendering).
  const int radiusSq = radius * radius;
  const int outerSq = (radius + 1) * (radius + 1);
  for (int dy = 0; dy <= radius; ++dy) {
    for (int dx = 0; dx <= radius; ++dx) {
      const int distSq = dx * dx + dy * dy;
      int coverage = 0;
      if (distSq > radiusSq) {
        if (distSq >= outerSq) continue;
        coverage = static_cast<int>((radius + 1 - sqrtf(static_cast<float>(distSq))) * 256);
      } else if (innerRadius > 0 && distSq < innerRadius * innerRadius) {
        if (distSq <= (innerRadius - 1) * (innerRadius - 1)) continue;
        coverage = static_cast<int>((sqrtf(static_cast<float>(distSq)) - innerRadius + 1) * 256);
      }
      if (coverage > 0) grayBlend(cx + xDir * dx, cy + yDir * dy, ink, coverage);
    }
  }
}

// How the Metalio E-Ink4-Plus drives each level of a gray UI frame with the
// EPDiy driver; other drivers refuse the table and use their own. Measured on
// the glass from photographed test ramps (see the SDK's EpdiyDriver for what
// the three numbers mean). The panel's own table pushes a gray toward black
// before clearing it, which showed the screen being left as a black-and-white
// picture of itself; here a level is cleared with white frames alone. Row 0 is
// the top-up for unchanged pixels and the timing (new ink drawn while old ink
// clears).
// Edge levels only: the UI sends GRAY_EDGE_LIGHT_INK (9), GRAY_EDGE_DARK_INK
// (12) and 15. They go straight from white to their level, which is grainy
// over an area and unnoticeable on an edge; the other rows keep the table
// monotonic.
static constexpr uint8_t kGrayUiLevels[16][3] = {
    {1, 2, 1},                                                                                            // 0
    {1, 0, 8},  {1, 0, 8},  {1, 0, 8}, {1, 0, 8}, {1, 0, 8}, {1, 0, 8}, {1, 0, 8}, {1, 0, 8}, {1, 0, 8},  // 1..9
    {2, 0, 9},  {2, 0, 9},                                                                                // 10, 11
    {3, 0, 10}, {3, 0, 10},                                                                               // 12, 13
    {5, 0, 11},                                                                                           // 14
    {8, 0, 11},                                                                                           // 15
};

bool GfxRenderer::beginGrayFrame() const {
  if (grayFrameActive_ || !frameBuffer || _stripActive || renderMode != BW || !display.supportsGray16Image()) {
    return false;
  }
  const size_t pixels = static_cast<size_t>(panelWidth) * panelHeight;
  if (!ensureGrayBuffer(grayImage_, pixels / 2, "image") || !ensureGrayBuffer(grayInk_, pixels, "ink")) return false;
  // Once: a panel without level tuning refuses and keeps its own table.
  if (!grayLevelsApplied_) {
    grayLevelsApplied_ = true;
    display.setGray16Levels(kGrayUiLevels);
  }
  if (!grayInkCurrent_) memset(grayInk_.get(), GRAY_FOLLOWS_FB, pixels);
  grayInkCurrent_ = true;
  grayFrameActive_ = true;
  return true;
}

// Compose rows [y0, y1) of grayImage_ across the full line width.
void GfxRenderer::composeGrayImageRows(const int y0, const int y1) const {
  // Edge pixels are shown at one of the two levels a book page's anti-aliasing
  // uses (GRAY_EDGE_LIGHT_INK, GRAY_EDGE_DARK_INK); anything lighter than the
  // light one is left as paper. Night mode complements the image on its way
  // out, so there the levels are picked on the complemented ink.
  static constexpr uint8_t kEdgeInk[16] = {0,
                                           0,
                                           0,
                                           0,
                                           GRAY_EDGE_LIGHT_INK,
                                           GRAY_EDGE_LIGHT_INK,
                                           GRAY_EDGE_LIGHT_INK,
                                           GRAY_EDGE_LIGHT_INK,
                                           GRAY_EDGE_LIGHT_INK,
                                           GRAY_EDGE_DARK_INK,
                                           GRAY_EDGE_DARK_INK,
                                           GRAY_EDGE_DARK_INK,
                                           GRAY_EDGE_DARK_INK,
                                           GRAY_EDGE_DARK_INK,
                                           15,
                                           15};
  const bool inverted = display.isInverted();
  const auto shown = [inverted](const uint8_t ink) {
    return inverted ? static_cast<uint8_t>(15 - kEdgeInk[15 - ink]) : kEdgeInk[ink];
  };
  // Two pixels per byte, left one in the high nibble. Most 8-pixel runs carry
  // no recorded gray, and a framebuffer pixel is shown as 0 or 15 in every mode,
  // so those runs are expanded from their framebuffer byte by table.
  static uint32_t expand[256];
  if (expand[0x00] == 0) {
    for (int b = 0; b < 256; ++b) {
      uint8_t bytes[4];
      for (int k = 0; k < 4; ++k) {
        const uint8_t hi = (b & (0x80 >> (2 * k))) ? 0 : 15;
        const uint8_t lo = (b & (0x40 >> (2 * k))) ? 0 : 15;
        bytes[k] = static_cast<uint8_t>((hi << 4) | lo);
      }
      memcpy(&expand[b], bytes, 4);
    }
  }
  static constexpr uint64_t kAllFollow = 0x0101010101010101ULL * GRAY_FOLLOWS_FB;
  uint8_t* out = grayImage_.get() + static_cast<size_t>(y0) * (panelWidth / 2);
  for (int py = y0; py < y1; ++py) {
    const uint8_t* inkRow = grayInk_.get() + static_cast<size_t>(py) * panelWidth;
    const uint8_t* fbRow = frameBuffer + static_cast<size_t>(py) * panelWidthBytes;
    for (int px = 0; px < panelWidth; px += 8, out += 4) {
      uint64_t ink;
      memcpy(&ink, inkRow + px, 8);
      if (ink == kAllFollow) {
        memcpy(out, &expand[fbRow[px >> 3]], 4);
        continue;
      }
      for (int k = 0; k < 4; ++k) {
        out[k] = static_cast<uint8_t>((shown(grayUnder(px + 2 * k, py)) << 4) | shown(grayUnder(px + 2 * k + 1, py)));
      }
    }
  }
}

bool GfxRenderer::displayGrayFrame(const HalDisplay::RefreshMode refreshMode, const bool asyncOk) const {
  composeGrayImageRows(0, panelHeight);
  // FAST drives the pixels that changed; the cleanup modes drive every pixel.
  const bool fast = refreshMode == HalDisplay::FAST_REFRESH;
  return asyncOk && display.supportsAsyncRefresh() ? display.displayGray16ImageAsync(grayImage_.get(), fast)
                                                   : display.displayGray16Image(grayImage_.get(), fast);
}

bool GfxRenderer::displayGray16Bitmap(const Bitmap& bitmap, int x, int y, int maxWidth, int maxHeight,
                                      const float cropX, const float cropY) const {
  if (uiScaleActive_) {
    const PhysicalScope off(*this);
    spRect(x, y, maxWidth, maxHeight);
    if (std::abs(maxWidth - bitmap.getWidth()) <= 1) maxWidth = bitmap.getWidth();
    if (std::abs(maxHeight - bitmap.getHeight()) <= 1) maxHeight = bitmap.getHeight();
    return displayGray16Bitmap(bitmap, x, y, maxWidth, maxHeight, cropX, cropY);
  }
  if (!display.supportsGray16Image() || display.isInverted()) return false;

  // Where the luminance comes from.
  Bitmap copy(bitmap.source(), false, false, bitmap.dataEnd());
  const Bitmap* gray = &bitmap;
  if (bitmap.getBpp() < 8) {
    if (copy.parseHeaders() != BmpReaderError::Ok || copy.getBpp() != 8 || copy.getWidth() != bitmap.getWidth() ||
        copy.getHeight() != bitmap.getHeight()) {
      return false;
    }
    gray = &copy;
  }

  const size_t imageBytes = static_cast<size_t>(panelWidth / 2) * panelHeight;
  if (!ensureGrayBuffer(grayImage_, imageBytes, "image")) return false;
  memset(grayImage_.get(), 0, imageBytes);  // white

  // The placement drawBitmap() uses: crop, fit by scaling down only, offset.
  const int width = gray->getWidth();
  const int height = gray->getHeight();
  const int cropPixX = static_cast<int>(std::floor(width * cropX / 2.0f));
  const int cropPixY = static_cast<int>(std::floor(height * cropY / 2.0f));
  const float croppedWidth = (1.0f - cropX) * static_cast<float>(width);
  const float croppedHeight = (1.0f - cropY) * static_cast<float>(height);
  float scale = 1.0f;
  bool hasTargetBounds = false;
  if (maxWidth > 0 && croppedWidth > 0.0f) {
    scale = static_cast<float>(maxWidth) / croppedWidth;
    hasTargetBounds = true;
  }
  if (maxHeight > 0 && croppedHeight > 0.0f) {
    const float heightScale = static_cast<float>(maxHeight) / croppedHeight;
    scale = hasTargetBounds ? std::min(scale, heightScale) : heightScale;
    hasTargetBounds = true;
  }
  const bool isScaled = hasTargetBounds && scale < 1.0f;

  auto scratch = makeUniqueNoThrow<uint8_t[]>(static_cast<size_t>(width) + gray->getRowBytes());
  if (!scratch) return false;
  uint8_t* const lum = scratch.get();
  uint8_t* const raw = lum + width;
  // 256 gray values into 16 levels: an ordered dither between neighbouring
  // levels keeps smooth shading from banding.
  static constexpr uint8_t kBayer[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};
  const int screenWidth = getScreenWidth();
  const int screenHeight = getScreenHeight();
  const int stride = panelWidth / 2;
  for (int row = cropPixY; row < height - cropPixY; ++row) {
    int screenY = row - cropPixY;
    if (isScaled) screenY = static_cast<int>(std::floor(screenY * scale));
    screenY += y;
    if (screenY < 0) continue;
    if (screenY >= screenHeight) break;
    if (gray->readRowGray(row, lum, raw) != BmpReaderError::Ok) return false;
    for (int col = cropPixX; col < width - cropPixX; ++col) {
      int screenX = col - cropPixX;
      if (isScaled) screenX = static_cast<int>(std::floor(screenX * scale));
      screenX += x;
      if (screenX < 0) continue;
      if (screenX >= screenWidth) break;
      int px, py;
      rotateCoordinates(orientation, screenX, screenY, &px, &py, panelWidth, panelHeight);
      if (px < 0 || px >= panelWidth || py < 0 || py >= panelHeight) continue;
      const int fine = (255 - lum[col]) * 15;  // ink in 255ths of a level
      int ink = fine / 255;
      if ((fine % 255) * 32 > (kBayer[py & 3][px & 3] * 2 + 1) * 255) ++ink;
      uint8_t& byte = grayImage_[py * stride + (px >> 1)];
      const int shift = (px & 1) ? 0 : 4;
      byte = static_cast<uint8_t>((byte & ~(0x0F << shift)) | (ink << shift));
    }
  }

  // With the panel's own table for this one frame, then back to the UI's.
  if (grayLevelsApplied_) display.setGray16Levels(nullptr);
  const bool shown = display.displayGray16Image(grayImage_.get(), false);
  if (grayLevelsApplied_) display.setGray16Levels(kGrayUiLevels);
  return shown;
}
#endif
