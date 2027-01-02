#pragma once

#include <Epub/math/MathConfig.h>

class GfxRenderer;

// The optional math symbol font for MathML (Greek, operators, arrows, script and
// double-struck letters): /.fonts/math.cpfont or /fonts/math.cpfont on the SD card,
// made by lib/EpdFont/scripts/convert-math-font.sh.
namespace MathFont {

// Registers the font with the renderer if the SD card has it. Safe to call again.
// Does nothing in a build without MathML (CROSSPOINT_MATHML).
#if CROSSPOINT_MATHML
void load(GfxRenderer& renderer);
#else
inline void load(GfxRenderer&) {}
#endif

}  // namespace MathFont
