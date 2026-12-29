#pragma once

#include <Bitmap.h>
#include <FreeInkUICore.h>
#include <HalMemory.h>
#include <HalStorage.h>

#include <array>
#include <string>

class GfxRenderer;

// Screen-lifetime thumbnail decoding and PSRAM region snapshots.
class HomeCoverCache {
 public:
  static constexpr size_t MAX_COVERS = 7;
  // Bound draws a false spine along the art; Plain rounds the corners.
  enum class Style : uint8_t { Bound, Plain };
  explicit HomeCoverCache(GfxRenderer& renderer, Style style = Style::Bound) : renderer(renderer), style(style) {}
  void begin();
  void prepare();
  void invalidate();
  void invalidate(size_t index);
  bool paint(freeink::ui::Rect rect, size_t index, const std::string& path);

 private:
  struct CachedCover {
    freeink::ui::Rect rect{};
    size_t offset = 0;
    size_t bytes = 0;
    bool valid = false;
  };
  HalMemory::PsramBuffer coverCache;
  std::array<CachedCover, MAX_COVERS> cachedCovers{};
  size_t coverCacheCapacity = 0;
  size_t coverCacheUsed = 0;
  int coverCacheOrientation = -1;
  bool coverCacheInverted = false;

  HalFile coverFile;
  Bitmap coverBitmap{coverFile};
  GfxRenderer& renderer;
  const Style style;

  bool paintArt(freeink::ui::Rect rect, const std::string& path);
  void paintBound(freeink::ui::Rect rect, bool hasArt);
  void paintPlain(freeink::ui::Rect rect, bool hasArt);
};
