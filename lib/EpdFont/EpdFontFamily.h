#pragma once
#include <VectorFontSupport.h>

#include <optional>

#if CROSSPOINT_VECTOR_FONTS
#include <atomic>
#endif

#include "EpdFont.h"

class EpdFontFamily {
 public:
  // Bitmask of text style flags carried per-word through layout and serialized in page cache.
  // Bits 0-1 select the font variant (BOLD/ITALIC); bits 2-5 are decoration/positioning overlays
  // applied at render time without changing the underlying font. getFont() ignores all bits
  // above bit 1 so decorations compose freely with bold/italic (e.g. BOLD | UNDERLINE | SUP).
  enum Style : uint8_t {
    REGULAR = 0,
    BOLD = 1,
    ITALIC = 2,
    BOLD_ITALIC = 3,
    UNDERLINE = 4,       // drawn as a line below baseline by TextBlock::render()
    STRIKETHROUGH = 8,   // drawn as a line through midline by TextBlock::render()
    SUP = 16,            // superscript: glyph scaled 50%, raised ~40% of ascender
    SUB = 32,            // subscript: glyph scaled 50%, lowered ~25% of ascender
    RUBY_CONTINUE = 64,  // Group ruby follower marker (used internally by Epub layout)
    SMALL_CAPS = 128,    // lowercase letters drawn as capitals from a smaller font size
  };
  static constexpr uint8_t TEXT_DECORATION_MASK = static_cast<uint8_t>(UNDERLINE | STRIKETHROUGH);

  // pointSize becomes pixels at FONT_RASTER_DPI.
  constexpr explicit EpdFontFamily(uint16_t pointSize, const EpdFont* regular, const EpdFont* bold = nullptr,
                                   const EpdFont* italic = nullptr, const EpdFont* boldItalic = nullptr)
      : regular(regular),
        bold(bold),
        italic(italic),
        boldItalic(boldItalic),
        sizeInPixels(pointSize * FONT_RASTER_DPI / 72.0f) {}
  ~EpdFontFamily() = default;
  float getSizeInPixels() const { return sizeInPixels; }
  void getTextDimensions(const char* string, int* w, int* h, Style style = REGULAR) const;
  const EpdFontData* getData(Style style = REGULAR) const;
  // The font that draws `cp`, which can be the fallback. Null when neither has it.
  const EpdFontData* getDataFor(uint32_t cp, Style style) const;
  std::optional<EpdGlyph> getGlyph(uint32_t cp, Style style = REGULAR) const;
  const EpdGlyph* getGlyph(uint32_t cp, EpdGlyph& scratch, Style style, GlyphBitmapSource* source) const;
  const EpdGlyph* getGlyphMetrics(uint32_t cp, EpdGlyph& scratch, Style style = REGULAR,
                                  GlyphBitmapSource* source = nullptr) const;
  // Advance alone, or -1 without a glyph. See EpdFont::getAdvance().
  int32_t getAdvance(uint32_t cp, Style style = REGULAR) const;
  void setGlyphFallback(const EpdFontFamily* fallback, const bool omitMissing = true) {
    glyphFallback = fallback;
    omitMissingGlyphs = omitMissing;
  }
#if CROSSPOINT_VECTOR_FONTS
  void setGlyphLoadFailureFlag(const std::atomic<bool>* failure) { glyphLoadFailed = failure; }
#endif
  bool hasGlyphFallback() const { return glyphFallback != nullptr; }
  /// Returns true if the resolved style's font can render `cp` directly
  /// (interval coverage only — see EpdFont::hasCodepoint).
  bool hasCodepoint(uint32_t cp, Style style = REGULAR) const;
  int8_t getKerning(uint32_t leftCp, uint32_t rightCp, Style style = REGULAR) const;
  uint32_t applyLigatures(uint32_t cp, const char*& text, Style style = REGULAR) const;
  static constexpr bool hasTextDecoration(const Style style) {
    return (static_cast<uint8_t>(style) & TEXT_DECORATION_MASK) != 0;
  }

 private:
  const EpdFont* regular;
  const EpdFont* bold;
  const EpdFont* italic;
  const EpdFont* boldItalic;
  float sizeInPixels;
  const EpdFontFamily* glyphFallback = nullptr;
  bool omitMissingGlyphs = true;
#if CROSSPOINT_VECTOR_FONTS
  const std::atomic<bool>* glyphLoadFailed = nullptr;
#endif

  const EpdGlyph* lookup(uint32_t cp, EpdGlyph& scratch, Style style, GlyphBitmapSource* source, bool allowSolid) const;
  bool useFallbackOnly() const;

  const EpdFont* fallbackFont(Style style) const;
  const EpdFont* glyphFont(uint32_t cp, Style style) const;

  const EpdFont* getFont(Style style) const;
};
