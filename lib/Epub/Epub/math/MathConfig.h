#pragma once

// MathML layout is a build option, off unless the build sets -DCROSSPOINT_MATHML=1
// (docs/sd-card-fonts.md, "Math Font"). Off, nothing refers to the math code and the
// linker drops it; <math> elements are read as ordinary text, as before.
#ifndef CROSSPOINT_MATHML
#define CROSSPOINT_MATHML 0
#endif
