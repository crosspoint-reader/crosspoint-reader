#include "LineGuideRender.h"

#if CUSTOM_DCNA_FEATURES

#include <BidiUtils.h>
#include <GfxRenderer.h>
#include <GlyphBitmap.h>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>

#include "Epub/LineGuide.h"
#include "Epub/blocks/TextBlock.h"

namespace lineguide {

namespace {

// Returns byte count of a leading whitespace codepoint (ASCII space/tab, NBSP, en/em space), or 0.
size_t leadingSpaceBytes(const char* const s) {
  const auto c0 = static_cast<uint8_t>(s[0]);
  if (c0 == ' ' || c0 == '\t') return 1;
  if (c0 == 0xC2 && static_cast<uint8_t>(s[1]) == 0xA0) return 2;
  if (c0 == 0xE2 && static_cast<uint8_t>(s[1]) == 0x80) {
    const auto c2 = static_cast<uint8_t>(s[2]);
    if (c2 == 0x82 || c2 == 0x83) return 3;  // en-space / em-space (paragraph indent)
  }
  return 0;
}

size_t skipLeadingSpaces(const char* const s) {
  size_t off = 0;
  while (s[off] != '\0') {
    const size_t step = leadingSpaceBytes(s + off);
    if (step == 0) break;
    off += step;
  }
  return off;
}

bool hasVisibleContent(const char* const s) {
  const size_t off = skipLeadingSpaces(s);
  return s[off] != '\0';
}

int measureWordWidth(const GfxRenderer& renderer, const TextBlock& block, const int sectionFontId, const uint16_t idx,
                     const int8_t tracking) {
  const char* const word = block.wordText(idx);
  const int wordFont = TextBlock::renderFontId(renderer, block.wordFontId(idx, sectionFontId), sectionFontId);
  const EpdFontFamily::Style style = block.wordStyle(idx);
  const auto baseDir =
      static_cast<BidiUtils::BidiBaseDir>(BidiUtils::detectParagraphLevel(word, block.getBlockStyle().isRtl ? 1 : 0));
  const uint8_t boundary = block.focusBoundary(idx);
  if (boundary > 0) {
    const size_t boldLen = std::min<size_t>(boundary, block.wordTextLen(idx));
    if (BidiUtils::startsWithRtl(word)) {
      char boldBuf[40];
      const size_t copyLen = std::min(boldLen, sizeof(boldBuf) - 1);
      std::memcpy(boldBuf, word, copyLen);
      boldBuf[copyLen] = '\0';
      const auto boldStyle = static_cast<EpdFontFamily::Style>(style | EpdFontFamily::BOLD);
      return block.focusSplitX(idx) + renderer.getTextAdvanceX(wordFont, boldBuf, boldStyle, tracking, baseDir,
                                                               GfxRenderer::TextMeasureMode::Rendered);
    }
    return block.focusSplitX(idx) + renderer.getTextAdvanceX(wordFont, word + boldLen, style, tracking, baseDir,
                                                             GfxRenderer::TextMeasureMode::Rendered);
  }
  return renderer.getTextAdvanceX(wordFont, block.laidOutWord(idx), style, tracking, baseDir,
                                  GfxRenderer::TextMeasureMode::Rendered);
}

int measureLeadingSpacesWidth(const GfxRenderer& renderer, const TextBlock& block, const int sectionFontId,
                              const uint16_t idx, const size_t spaceBytes, const int8_t tracking) {
  if (spaceBytes == 0) return 0;
  const char* const word = block.wordText(idx);
  const int wordFont = TextBlock::renderFontId(renderer, block.wordFontId(idx, sectionFontId), sectionFontId);
  const EpdFontFamily::Style style = block.wordStyle(idx);
  const auto baseDir =
      static_cast<BidiUtils::BidiBaseDir>(BidiUtils::detectParagraphLevel(word, block.getBlockStyle().isRtl ? 1 : 0));
  char buf[32];
  int total = 0;
  size_t pos = 0;
  while (pos < spaceBytes) {
    const size_t chunk = std::min(spaceBytes - pos, sizeof(buf) - 1);
    std::memcpy(buf, word + pos, chunk);
    buf[chunk] = '\0';
    total += renderer.getTextAdvanceX(wordFont, buf, style, tracking, baseDir, GfxRenderer::TextMeasureMode::Rendered);
    pos += chunk;
  }
  return total;
}

}  // namespace

void renderLineGuide(const GfxRenderer& renderer, const TextBlock& block, const int sectionFontId, const int x,
                     const int y, const int ascender, const int rubyShift) {
  const Config& cfg = config();
  const uint16_t count = block.wordCount();
  if (cfg.mode == Mode::Off || count == 0 || renderer.isFontCacheScanning()) return;

  // Locate first and last words carrying visible text (skip whitespace-only tokens).
  uint16_t firstIdx = count;
  uint16_t lastIdx = count;
  for (uint16_t i = 0; i < count; ++i) {
    if (hasVisibleContent(block.wordText(i))) {
      firstIdx = i;
      break;
    }
  }
  if (firstIdx == count) return;
  for (uint16_t i = count; i-- > firstIdx;) {
    if (hasVisibleContent(block.wordText(i))) {
      lastIdx = i;
      break;
    }
  }

  const int8_t tracking = block.getBlockStyle().characterSpacing;
  const size_t indentBytes = skipLeadingSpaces(block.wordText(firstIdx));
  const int indentPx = measureLeadingSpacesWidth(renderer, block, sectionFontId, firstIdx, indentBytes, tracking);

  int minLeftX = 0;
  int maxRightX = 0;
  const int lastW = measureWordWidth(renderer, block, sectionFontId, lastIdx, tracking);
  if (lastW <= 0) return;

  if (block.getBlockStyle().isRtl) {
    const int firstW =
        (firstIdx == lastIdx) ? lastW : measureWordWidth(renderer, block, sectionFontId, firstIdx, tracking);
    const int firstLeft = x + block.wordXpos(firstIdx);
    const int firstRight = firstLeft + std::max(0, firstW - indentPx);
    const int lastLeft = x + block.wordXpos(lastIdx);
    minLeftX = std::min(firstLeft, lastLeft);
    maxRightX = std::max(firstRight, lastLeft + lastW);
  } else {
    minLeftX = x + block.wordXpos(firstIdx) + indentPx;
    maxRightX = x + block.wordXpos(lastIdx) + lastW;
  }

  // Probe whether UI scaling is active (TextSettingsPreview vs physical reader).
  int probeX = 0, probeY = 0, probeW = 100, probeH = 1;
  renderer.physicalRect(probeX, probeY, probeW, probeH);
  const float uiScale = (probeW != 100 && renderer.uiScale() > 0.0f) ? renderer.uiScale() : 1.0f;

  // EpdFontData holds physical pixel metrics; convert descent to logical units when UI-scaled
  // so it matches y, ascender, and getLineHeight() in the same coordinate space.
  const int fontId = TextBlock::renderFontId(renderer, block.blockFontId(sectionFontId), sectionFontId);
  int rawDescent = 0;
  int physFontPx = static_cast<int>(ascender * uiScale + 0.5f);
  const auto& fontMap = renderer.getFontMap();
  const auto fontIt = fontMap.find(fontId);
  if (fontIt != fontMap.end()) {
    physFontPx = static_cast<int>(fontIt->second.getSizeInPixels() + 0.5f);
    if (const EpdFontData* data = fontIt->second.getData(EpdFontFamily::REGULAR)) {
      rawDescent = std::abs(data->descender);
      if (rawDescent == 0 && data->advanceY > data->ascender) {
        rawDescent = data->advanceY - data->ascender;
      }
    }
  }
  const int descent = uiScale != 1.0f ? static_cast<int>(rawDescent / uiScale + 0.5f) : rawDescent;

  // Use this line's own fontId so headings and footnotes keep their real inter-line gap.
  const int lineAdvance =
      cfg.lineCompression > 0.0f ? renderer.getLineHeight(fontId, cfg.lineCompression) : renderer.getLineHeight(fontId);
  const int gapBelow = std::max(0, lineAdvance - ascender - descent);
  const int baselineY = y + rubyShift + ascender;
  const Span span = computeSpanFromBounds(minLeftX, maxRightX, baselineY, descent, gapBelow, cfg.offsetPx);
  if (!span.valid) return;

  // Convert logical coords to physical panel pixels (identity in reader; scaled in TextSettingsPreview).
  int px = span.x0;
  int py = span.y;
  int pw = span.x1 - span.x0;
  int ph = 1;
  renderer.physicalRect(px, py, pw, ph);
  if (pw <= 0 || !renderer.glyphIntersectsStrip(px, py, px + pw - 1, py)) return;

  const Span physSpan{static_cast<int16_t>(px), static_cast<int16_t>(px + pw), static_cast<int16_t>(py), true};
  // 2bpp glyph coverage: 1 = LightGray (MSB only on 4-tone / 1/3 ink in gray16 UI),
  // 2 = DarkGray (LSB+MSB on 4-tone / 2/3 ink in gray16 UI). In BW-only mode both
  // paint ink, so Light switches to sparser spacing to stay lighter than Medium.
  const uint8_t ink2bpp = cfg.tone == Tone::Medium ? 2 : 1;
  const bool sparseLight = cfg.bwOnly && cfg.tone == Tone::Light;

  // 128 pixels at 2bpp = 32 bytes on stack: zero heap allocation and ~5 draw calls per line.
  constexpr int CHUNK_PX = 128;
  uint8_t chunk[CHUNK_PX / 4];
  for (int cx = physSpan.x0; cx < physSpan.x1; cx += CHUNK_PX) {
    const int cw = std::min(CHUNK_PX, static_cast<int>(physSpan.x1) - cx);
    packMarks2bpp(physSpan, cfg.mode, physFontPx, ink2bpp, cx, cw, chunk, sparseLight);
    renderer.drawGlyphBitmap(chunk, cw, 1, {cx, py, 1, 0, 0, 1}, /*twoBit=*/true, renderer.getRenderMode(),
                             /*state=*/true);
  }
}

}  // namespace lineguide

#endif
