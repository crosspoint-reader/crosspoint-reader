#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace BidiUtils {

// Paragraph-level P2/P3: scan the first N strong chars per word to find base direction.
inline constexpr int RTL_PARAGRAPH_PROBE_DEPTH = 5;

bool startsWithRtl(const char* utf8, int maxStrongChars = RTL_PARAGRAPH_PROBE_DEPTH);

int detectParagraphLevel(const char* utf8, int fallbackLevel = 0, int maxStrongChars = 64);

// True for RTL-script non-spacing marks (Hebrew niqqud/cantillation, Arabic
// harakat and Quranic annotation): zero-width for measurement, transparent for
// Arabic joining, and rendered as overlays on the preceding base glyph when
// the active font carries their glyphs (SD fonts; built-in fonts don't).
// Latin combining marks (U+0300-U+036F) intentionally return false — they are
// handled by the utf8IsCombiningMark() rendering path.
bool isTransparentMark(uint32_t cp);

// U+034F, which has no width or ink. Written for the built-in fonts after a lam-alef, before the marks of its alef.
inline constexpr uint32_t ALEF_MARKS_FOLLOW = 0x034F;

// paragraphLevel: -1 = auto-detect, 0 = LTR, 1 = RTL
// builtinFont: also write ALEF_MARKS_FOLLOW and the joined forms that only the built-in fonts have
// On failure (including workspace OOM), returns false and leaves out unchanged.
bool applyBidiVisual(const char* utf8, std::string& out, int paragraphLevel = -1, bool builtinFont = false);

// Returns false with empty visualOrder when no order is produced, including OOM.
bool computeVisualWordOrder(const std::vector<std::string>& words, bool paragraphIsRtl,
                            std::vector<uint16_t>& visualOrder);

}  // namespace BidiUtils
