#pragma once

#if CUSTOM_DCNA_FEATURES

class GfxRenderer;
class TextBlock;

namespace lineguide {

// Draws the configured line guide under a rendered TextBlock line.
void renderLineGuide(const GfxRenderer& renderer, const TextBlock& block, int sectionFontId, int x, int y, int ascender,
                     int rubyShift);

}  // namespace lineguide

#endif
