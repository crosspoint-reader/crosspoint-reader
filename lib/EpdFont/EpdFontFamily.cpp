#include "EpdFontFamily.h"

#include <Utf8.h>

const EpdFont* EpdFontFamily::getFont(const Style style) const {
  if (useFallbackOnly()) return fallbackFont(style);
  // Extract font style bits; render-time overlay bits do not affect font selection.
  const bool hasBold = (style & BOLD) != 0;
  const bool hasItalic = (style & ITALIC) != 0;

  if (hasBold && hasItalic) {
    if (boldItalic) return boldItalic;
    if (bold) return bold;
    if (italic) return italic;
  } else if (hasBold && bold) {
    return bold;
  } else if (hasItalic && italic) {
    return italic;
  }

  return regular;
}

void EpdFontFamily::getTextDimensions(const char* string, int* w, int* h, const Style style) const {
  const auto* font = getFont(style);
  const auto* fallback = fallbackFont(style);
  font->getTextDimensions(string, w, h, fallback);
  if (font != fallback && useFallbackOnly()) fallback->getTextDimensions(string, w, h, fallback);
}

const EpdFontData* EpdFontFamily::getData(const Style style) const { return getFont(style)->data; }

namespace {
// The 2010 jōyō list made these the standard forms, and books print either member of each pair.
// The built-in subset carries 叱 塡 剥 頰; SD fonts may lack the Ext B 𠮟 too.
constexpr uint32_t JOYO_VARIANTS[][2] = {{0x20B9F, 0x53F1}, {0x5861, 0x586B}, {0x525D, 0x5265}, {0x9830, 0x982C}};

uint32_t joyoVariant(const uint32_t cp) {
  for (const auto& pair : JOYO_VARIANTS) {
    if (pair[0] == cp) return pair[1];
    if (pair[1] == cp) return pair[0];
  }
  return 0;
}

// font's glyph for cp, with the source its bitmap is read from.
const EpdGlyph* glyphFrom(const EpdFont* font, const uint32_t cp, EpdGlyph& scratch, GlyphBitmapSource* source) {
  if (source) *source = {font->data, 0};
  return font->getGlyph(cp, scratch, source ? &source->index : nullptr);
}

// A glyph an SD font's miss handler loaded: its bitmap is found by its cache address.
const EpdGlyph* loadedFrom(const EpdFont* font, const EpdGlyph* glyph, GlyphBitmapSource* source) {
  if (source) *source = {font->data, 0};
  return glyph;
}
}  // namespace

const EpdFont* EpdFontFamily::nonCjkFallbackFont(const uint32_t cp, const Style style) const {
  if (!fallbackFirstForNonCjk || utf8IsCjkCodepoint(cp)) return nullptr;
  const EpdFont* fbFont = fallbackFamily->getFont(style);
  return fbFont->hasGlyph(cp) ? fbFont : nullptr;
}

// The last stops, after the global fallback: the variant cut (Chinese forms, loaded only for a
// Chinese dictionary session), then the built-in Japanese subset, then the built-in symbols. The variant loads a glyph
// it covers but has not got resident, even for getGlyphResident(): it exists only during a lookup, for a few
// characters, and pricing them at zero width would overlap the entry's text.
const EpdGlyph* EpdFontFamily::lastResortGlyph(const uint32_t cp, const Style style, EpdGlyph& scratch,
                                               GlyphBitmapSource* source) const {
  for (const EpdFontFamily* b : {variantFallback_, builtinFallback_, symbolFallback_}) {
    if (b == nullptr || b == this || b == fallbackFamily || b == globalFallback_) continue;
    const EpdFont* bf = b->getFont(style);
    if (bf->hasGlyph(cp)) return glyphFrom(bf, cp, scratch, source);
    if (bf->data->glyphMissHandler) {
      if (const EpdGlyph* loaded = bf->data->glyphMissHandler(bf->data->glyphMissCtx, cp)) {
        return loadedFrom(bf, loaded, source);
      }
    }
  }
  return nullptr;
}

std::optional<EpdGlyph> EpdFontFamily::getGlyph(const uint32_t cp, const Style style) const {
  EpdGlyph scratch;
  const auto* glyph = getGlyph(cp, scratch, style, nullptr);
  return glyph ? std::optional<EpdGlyph>(*glyph) : std::nullopt;
}

const EpdGlyph* EpdFontFamily::getGlyph(const uint32_t cp, EpdGlyph& scratch, const Style style,
                                        GlyphBitmapSource* source, const bool tryVariant) const {
  if (const EpdFont* first = nonCjkFallbackFont(cp, style)) return glyphFrom(first, cp, scratch, source);
  const EpdFont* f = getFont(style);
  if (f->hasGlyph(cp)) return glyphFrom(f, cp, scratch, source);
  // The requested font may cover cp without it being RAM-resident: SD fonts keep only the
  // current page's glyphs in their interval table, so hasGlyph() (residency) says no while
  // hasCodepoint() (full coverage index, RAM-only, no card I/O) says yes. Give f its own
  // on-demand load HERE, before the fallback chain. Otherwise a cold glyph walks straight
  // past the selected font to the global fallback -- which is the reader-size companion
  // (loaded at SETTINGS.fontPointSize) -- and a 12pt UI string draws in 14pt glyphs from a
  // different typeface. Device log: a Home title measured 244px through UDDigiKyokasho_12
  // and then drew from NotoSansJP_14, overflowing the card it had just been truncated to fit.
  if (f->hasCodepoint(cp)) return glyphFrom(f, cp, scratch, source);
  if (fallbackFamily) {
    const EpdFont* fbFont = fallbackFamily->getFont(style);
    if (fbFont->hasGlyph(cp)) return glyphFrom(fbFont, cp, scratch, source);
  }
  // Last resort: try the global fallback (SD card font) which can load
  // any glyph on demand via its glyphMissHandler.
  if (globalFallback_ && globalFallback_ != this && globalFallback_ != fallbackFamily) {
    const EpdFont* gf = globalFallback_->getFont(style);
    if (gf->hasGlyph(cp)) return glyphFrom(gf, cp, scratch, source);
    // Try glyphMissHandler directly for codepoints outside the interval table
    if (gf->data->glyphMissHandler) {
      if (const EpdGlyph* loaded = gf->data->glyphMissHandler(gf->data->glyphMissCtx, cp)) {
        return loadedFrom(gf, loaded, source);
      }
    }
  }
  if (const EpdGlyph* lastResort = lastResortGlyph(cp, style, scratch, source)) return lastResort;
  if (const uint32_t variant = tryVariant ? joyoVariant(cp) : 0)
    return getGlyph(variant, scratch, style, source, false);
  if (const EpdGlyph* own = glyphFrom(f, cp, scratch, source)) return own;
  return missingCjkGlyph(f, cp, scratch, source);
}

// A hanzi or kana nothing can draw (a Chinese UI with no SD font on the card) and a font with no
// replacement glyph of its own: stand a question mark in for it, so the label reads as missing
// characters instead of as a shorter, different word. Only CJK: the other codepoints that reach
// this point are mostly ones that are meant to draw nothing (joiners, selectors, soft hyphens).
const EpdGlyph* EpdFontFamily::missingCjkGlyph(const EpdFont* f, const uint32_t cp, EpdGlyph& scratch,
                                               GlyphBitmapSource* source) {
  return utf8IsCjkCodepoint(cp) && f->hasGlyph('?') ? glyphFrom(f, '?', scratch, source) : nullptr;
}

const EpdGlyph* EpdFontFamily::getGlyphResident(const uint32_t cp, EpdGlyph& scratch, const Style style,
                                                GlyphBitmapSource* source, const bool tryVariant) const {
  if (const EpdFont* first = nonCjkFallbackFont(cp, style)) return glyphFrom(first, cp, scratch, source);
  const EpdFont* f = getFont(style);
  if (f->hasGlyph(cp)) return glyphFrom(f, cp, scratch, source);
  if (fallbackFamily) {
    const EpdFont* fbFont = fallbackFamily->getFont(style);
    if (fbFont->hasGlyph(cp)) return glyphFrom(fbFont, cp, scratch, source);
  }
  if (globalFallback_ && globalFallback_ != this && globalFallback_ != fallbackFamily) {
    const EpdFont* gf = globalFallback_->getFont(style);
    if (gf->hasGlyph(cp)) return glyphFrom(gf, cp, scratch, source);
    // Deliberately NO glyphMissHandler here.
    // Covered but not in RAM: the caller prices it from the companion's advance table.
    if (gf->hasCodepoint(cp)) return nullptr;
  }
  if (f->hasCodepoint(cp)) return nullptr;
  if (const EpdGlyph* lastResort = lastResortGlyph(cp, style, scratch, source)) return lastResort;
  if (const uint32_t variant = tryVariant ? joyoVariant(cp) : 0) {
    return getGlyphResident(variant, scratch, style, source, false);
  }
  // Nothing anywhere can draw cp, so getGlyph() will hand back this font's replacement glyph:
  // measure that, or a title of undrawable characters is centred as if it were empty.
  if (const EpdGlyph* own = glyphFrom(f, cp, scratch, source)) return own;
  return missingCjkGlyph(f, cp, scratch, source);
}

// The font getGlyph() resolves cp to, in the same order, without loading a covered glyph of the
// requested font: a caller that only needs to know the font must not cost an SD read.
const EpdFontData* EpdFontFamily::getDataForGlyph(const uint32_t cp, const Style style, const bool tryVariant) const {
  if (const EpdFont* first = nonCjkFallbackFont(cp, style)) return first->data;
  const EpdFont* f = getFont(style);
  if (f->hasGlyph(cp) || f->hasCodepoint(cp)) return f->data;
  if (fallbackFamily) {
    const EpdFont* fbFont = fallbackFamily->getFont(style);
    if (fbFont->hasGlyph(cp)) return fbFont->data;
  }
  if (globalFallback_ && globalFallback_ != this && globalFallback_ != fallbackFamily) {
    const EpdFont* gf = globalFallback_->getFont(style);
    if (gf->hasGlyph(cp)) return gf->data;
    // getGlyph() loads cp here, so the global fallback is the font it resolves to.
    if (gf->data->glyphMissHandler && gf->data->glyphMissHandler(gf->data->glyphMissCtx, cp)) return gf->data;
  }
  EpdGlyph scratch;
  GlyphBitmapSource source;
  if (lastResortGlyph(cp, style, scratch, &source)) return source.font;
  if (const uint32_t variant = tryVariant ? joyoVariant(cp) : 0) return getDataForGlyph(variant, style, false);
  return f->data;
}

bool EpdFontFamily::hasCodepoint(const uint32_t cp, const Style style) const {
  if (getFont(style)->hasCodepoint(cp)) return true;
  const EpdFont* fallback = fallbackFont(style);
  return fallback && fallback->hasCodepoint(cp);
}

int8_t EpdFontFamily::getKerning(const uint32_t leftCp, const uint32_t rightCp, const Style style) const {
  const auto* font = glyphFont(leftCp, style);
  return font && font == glyphFont(rightCp, style) ? font->getKerning(leftCp, rightCp) : 0;
}

uint32_t EpdFontFamily::applyLigatures(const uint32_t cp, const char*& text, const Style style) const {
  const auto* font = getFont(style);
  return !glyphFallback || font->hasCodepoint(cp) ? font->applyLigatures(cp, text) : cp;
}

bool EpdFontFamily::useFallbackOnly() const {
#if CROSSPOINT_VECTOR_FONTS
  return glyphFallback && fallbackFamily && glyphLoadFailed && glyphLoadFailed->load(std::memory_order_relaxed);
#else
  return false;
#endif
}

const EpdFont* EpdFontFamily::fallbackFont(const Style style) const {
  return glyphFallback && fallbackFamily ? fallbackFamily->getFont(style) : nullptr;
}

const EpdFont* EpdFontFamily::glyphFont(const uint32_t cp, const Style style) const {
  return getFont(style)->fontForCodepoint(cp, fallbackFont(style));
}

const EpdGlyph* EpdFontFamily::getGlyphMetrics(const uint32_t cp, EpdGlyph& scratch, const Style style,
                                               GlyphBitmapSource* source) const {
  const EpdFont* f = getFont(style);
  if (syntheticGlyph::isSolid(cp) && !f->hasCodepoint(cp)) {
    if (source) *source = {f->data, 0};
    return f->getGlyphMetrics(cp, scratch, source ? &source->index : nullptr);
  }
  return getGlyph(cp, scratch, style, source);
}
