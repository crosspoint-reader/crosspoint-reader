#include "HomeCoverCache.h"

#include <FreeInkUIGfxRenderer.h>
#include <FreeInkUIIcon.h>
#include <GfxRenderer.h>
#include <HalDisplay.h>
#include <Logging.h>

#include <algorithm>

#include "UITheme.h"
#include "icons/homeIcons.h"

namespace fui = freeink::ui;

void HomeCoverCache::begin() {
  // Cover regions do not overlap. Each may widen by one physical byte per row.
  coverCacheCapacity = renderer.getRegionByteSize(0, 0, renderer.getScreenWidth(), renderer.getScreenHeight()) +
                       MAX_COVERS * std::max(renderer.getScreenWidth(), renderer.getScreenHeight());
  coverCache = HalMemory::allocatePsram(coverCacheCapacity);
  if (!coverCache) {
    LOG_ERR("HOME", "PSRAM cover cache unavailable (%u bytes); rendering uncached", unsigned(coverCacheCapacity));
    coverCacheCapacity = 0;
  }
}

void HomeCoverCache::invalidate() {
  coverCacheUsed = 0;
  cachedCovers.fill(CachedCover{});
}

void HomeCoverCache::invalidate(size_t index) {
  if (index < cachedCovers.size()) cachedCovers[index].valid = false;
}

void HomeCoverCache::prepare() {
  const int orientation = static_cast<int>(renderer.getOrientation());
  // Night mode stores images pre-inverted, so a snapshot from the other
  // polarity would paste back as a negative.
  const bool inverted = display.isInverted();
  if (coverCacheOrientation != orientation || coverCacheInverted != inverted) {
    invalidate();
    coverCacheOrientation = orientation;
    coverCacheInverted = inverted;
  }
}

namespace {
// Bound art nudges a few px right of center; the spine hugs its left edge
// either way.
constexpr int ART_SHIFT = 3;
constexpr int PLAIN_RADIUS = 8;
}  // namespace

bool HomeCoverCache::paintArt(fui::Rect rect, const std::string& path) {
  if (path.empty() || !Storage.openFileForRead("HOME", path, coverFile)) return false;
  bool drawn = false;
  if (coverBitmap.parseHeaders() == BmpReaderError::Ok && coverBitmap.getWidth() > 0 && coverBitmap.getHeight() > 0) {
    drawn = GUI.drawCoverThumbFill(renderer, coverBitmap, Rect{rect.x, rect.y, rect.width, rect.height},
                                   style == Style::Bound ? ART_SHIFT : 0);
  }
  coverFile.close();
  return drawn;
}

void HomeCoverCache::paintBound(fui::Rect rect, const bool hasArt) {
  if (!hasArt) GUI.drawCoverPlaceholder(renderer, Rect{rect.x, rect.y, rect.width, rect.height});
  renderer.drawRect(rect.x, rect.y, rect.width, rect.height);
  if (!hasArt) return;
  // False spine glued to the art's left edge (centered art means that
  // edge moves with each cover's fit margin): a dark band with a
  // dithered crease makes every cover read as a bound book. Drawn here
  // so the PSRAM snapshot captures it.
  const int artLeft = std::max<int>(rect.x, rect.x + (rect.width - renderer.bitmapWidth(coverBitmap)) / 2 + ART_SHIFT);
  renderer.fillRect(artLeft, rect.y, 3, rect.height);
  renderer.fillRectDither(artLeft + 3, rect.y, 2, rect.height, Color::LightGray);
}

void HomeCoverCache::paintPlain(fui::Rect rect, const bool hasArt) {
  if (!hasArt) {
    const fui::BitmapRef icon = fui::bitmapFromIcon(icon_home_book_38);
    fui::GfxRendererTarget(renderer).bitmap(rect, icon, fui::BitmapMode::Center);
  } else {
    renderer.maskRoundedRectOutsideCorners(rect.x, rect.y, rect.width, rect.height, PLAIN_RADIUS);
  }
  // A thin edge keeps a white cover apart from the page.
  renderer.drawRoundedRect(rect.x, rect.y, rect.width, rect.height, hasArt ? 1 : 2, PLAIN_RADIUS, true);
}

bool HomeCoverCache::paint(fui::Rect rect, size_t index, const std::string& path) {
  if (index >= cachedCovers.size()) return false;
  auto& cached = cachedCovers[index];
  uint8_t* const cacheData = coverCache.get();
  if (coverCache && cached.valid && cached.rect.x == rect.x && cached.rect.y == rect.y &&
      cached.rect.width == rect.width && cached.rect.height == rect.height &&
      renderer.copyBufferToRegion(rect.x, rect.y, rect.width, rect.height, cacheData + cached.offset, cached.bytes)) {
    return true;
  }
  cached.valid = false;
  const bool hasArt = paintArt(rect, path);
  if (style == Style::Plain) {
    paintPlain(rect, hasArt);
  } else {
    paintBound(rect, hasArt);
  }
  if (coverCache) {
    const size_t needed = renderer.getRegionByteSize(rect.x, rect.y, rect.width, rect.height);
    if (needed > cached.bytes && needed <= coverCacheCapacity - coverCacheUsed) {
      cached.offset = coverCacheUsed;
      cached.bytes = needed;
      coverCacheUsed += needed;
    }
    if (needed > 0 && needed <= cached.bytes) {
      cached.rect = rect;
      cached.valid =
          renderer.copyRegionToBuffer(rect.x, rect.y, rect.width, rect.height, cacheData + cached.offset, cached.bytes);
    }
  }
  return true;  // The cover slot is painted, including fallback art.
}
