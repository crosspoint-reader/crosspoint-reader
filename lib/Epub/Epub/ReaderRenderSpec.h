#pragma once
#include <cstdint>

// Which book-embedded (@font-face) fonts replace the reader font. Accents keeps the
// reader font wherever the book uses its body font.
enum class PublisherFonts : uint8_t { Off = 0, Accents = 1, All = 2 };

// The resolved text-rendering configuration a reader hands to the layout
// engine. Section-cache validation keys on every field: a section file built
// with a different spec is discarded and rebuilt.
//
// Build one via CrossPointSettings::readerRenderSpec(width, height), which
// fills every field: the settings-derived ones from the store, the viewport
// from the caller. Taking the viewport as arguments is what keeps a spec from
// existing in a half-filled state — the 0 defaults below are a last-resort
// backstop (a 0x0 viewport lays out nothing), not an invitation to omit it.
struct ReaderRenderSpec {
  int fontId = 0;
  float lineCompression = 1.0f;  // Multiplier of font size in pixels, independent of advanceY.
  bool extraParagraphSpacing = false;
  uint8_t paragraphIndentSpaces = 2;
  int8_t characterSpacing = 0;
  uint8_t wordSpacingPercent = 100;
  uint8_t paragraphAlignment = 0;
  uint16_t viewportWidth = 0;
  uint16_t viewportHeight = 0;
  bool hyphenationEnabled = false;
  bool embeddedStyle = true;
  uint8_t imageRendering = 0;
  bool focusReadingEnabled = false;
  PublisherFonts publisherFonts = PublisherFonts::Off;
};

// Whether two specs lay text out alike apart from the viewport: every settings-derived field.
inline bool sameTypography(const ReaderRenderSpec& a, const ReaderRenderSpec& b) {
  return a.fontId == b.fontId && a.lineCompression == b.lineCompression &&
         a.extraParagraphSpacing == b.extraParagraphSpacing && a.paragraphIndentSpaces == b.paragraphIndentSpaces &&
         a.paragraphAlignment == b.paragraphAlignment && a.hyphenationEnabled == b.hyphenationEnabled &&
         a.embeddedStyle == b.embeddedStyle && a.imageRendering == b.imageRendering &&
         a.focusReadingEnabled == b.focusReadingEnabled && a.characterSpacing == b.characterSpacing &&
         a.wordSpacingPercent == b.wordSpacingPercent && a.publisherFonts == b.publisherFonts;
}

// Whether a section laid out with one spec is valid for the other: the same typography and viewport.
inline bool sameLayout(const ReaderRenderSpec& a, const ReaderRenderSpec& b) {
  return sameTypography(a, b) && a.viewportWidth == b.viewportWidth && a.viewportHeight == b.viewportHeight;
}

// Stable signature for clipping anchors. Page-local word ordinals are valid
// only for the exact layout that produced them.
inline uint32_t readerRenderSpecSignature(const ReaderRenderSpec& spec) {
  uint32_t signature = 2166136261U;
  const auto mix = [&signature](const uint32_t value) {
    signature ^= value;
    signature *= 16777619U;
  };
  // Bump when the same spec values lay out differently, so old clipping word ranges stop matching.
  constexpr uint32_t LAYOUT_SIGNATURE_VERSION = 2;
  mix(LAYOUT_SIGNATURE_VERSION);
  mix(static_cast<uint32_t>(spec.fontId));
  mix(static_cast<uint32_t>(spec.lineCompression * 1000.0f));
  mix(spec.extraParagraphSpacing);
  mix(static_cast<uint8_t>(spec.characterSpacing));
  mix(spec.wordSpacingPercent);
  mix(spec.paragraphAlignment);
  mix(spec.viewportWidth);
  mix(spec.viewportHeight);
  mix(spec.hyphenationEnabled);
  mix(spec.embeddedStyle);
  mix(spec.imageRendering);
  mix(spec.focusReadingEnabled);
  mix(static_cast<uint8_t>(spec.publisherFonts));
  return signature == 0 ? 1 : signature;
}
