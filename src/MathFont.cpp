#include "MathFont.h"

#if CROSSPOINT_MATHML

#include <EpdFontFamily.h>
#include <Epub/math/MathRenderer.h>
#include <GfxRenderer.h>
#include <HalStorage.h>
#include <Logging.h>
#include <SdCardFont.h>

#include <new>

namespace {

constexpr const char* const PATHS[] = {"/.fonts/math.cpfont", "/fonts/math.cpfont"};
// convert-math-font.sh rasterizes at this size; formulas scale it to the reader font.
constexpr int POINT_SIZE = 18;

}  // namespace

void MathFont::load(GfxRenderer& renderer) {
  if (renderer.getFontMap().count(MathRenderer::MATH_FONT_ID) != 0) return;
  for (const char* path : PATHS) {
    if (!Storage.exists(path)) continue;
    // Kept for the life of the firmware: about a kilobyte for the coverage table and
    // the on-demand glyph ring. Glyph bitmaps are loaded per page like any SD font.
    auto* font = new (std::nothrow) SdCardFont();
    if (!font) return;
    if (!font->load(path) || !font->getEpdFont(0)) {
      LOG_ERR("MATH", "Could not load %s", path);
      delete font;
      continue;
    }
    renderer.registerSdCardFont(MathRenderer::MATH_FONT_ID, font);
    renderer.insertFont(MathRenderer::MATH_FONT_ID, EpdFontFamily(POINT_SIZE, font->getEpdFont(0)));
    const uint32_t hash = font->contentHash();
    // 0 means no font and 0xFFFFFFFF a build without MathML (MathRenderer::fontKey).
    MathRenderer::setFontKey(hash != 0 && hash != 0xFFFFFFFF ? hash : 1);
    LOG_DBG("MATH", "Math font loaded from %s", path);
    return;
  }
}

#endif  // CROSSPOINT_MATHML
