#include "TtfEpdFont.h"

#if CROSSPOINT_VECTOR_FONTS

#include <Fnv1a.h>
#include <IndicScripts.h>
#include <Logging.h>
#include <MemoryManager.h>
#include <OtTable.h>
#include <Utf8.h>
#include <esp_heap_caps.h>

#include <algorithm>
#include <cstring>
#include <iterator>

#include "ShapingTokens.h"

namespace {

// Cache growth policy: PsramAlloc ABORTS when fiFontMalloc fails, and vector
// doubling transiently needs old+new blocks, so every cache expansion must be
// an exact, heap-checked reserve. On no-PSRAM boards the block lands in
// internal DRAM and must leave working headroom for the rest of the system.
bool canGrow(const size_t bytes) {
  if (heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) >= bytes) return true;
  return heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) >= bytes &&
         heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) >= bytes + 12 * 1024;
}

// Exact reserve to `need` rounded up to `step`, capped at `ceil`. Returns
// false (leaving the vector untouched) when the heap cannot fund it.
template <typename V>
bool reserveChecked(V& v, const size_t need, const size_t step, const size_t ceil) {
  if (v.capacity() >= need) return true;
  size_t newCap = ((need + step - 1) / step) * step;
  if (newCap > ceil) newCap = ceil;
  if (newCap < need) newCap = need;  // need may legitimately exceed ceil rounding
  if (!canGrow(newCap * sizeof(typename V::value_type))) return false;
  v.reserve(newCap);
  return true;
}
}  // namespace

void TtfEpdFont::addResidentSource(const uint8_t style, const uint8_t* data, const uint32_t len) {
  if (style >= 4 || data == nullptr || len == 0) return;
  Source& s = sources_[style];
  s = Source{};
  s.present = true;
  s.streamed = false;
  s.data = data;
  s.len = len;
}

void TtfEpdFont::addStreamSource(const uint8_t style, const freeink::font::FtFont::ReadFn read, void* ctx,
                                 const unsigned long fileSize) {
  if (style >= 4 || read == nullptr || fileSize == 0) return;
  Source& s = sources_[style];
  s = Source{};
  s.present = true;
  s.streamed = true;
  s.read = read;
  s.ctx = ctx;
  s.fileSize = fileSize;
}

void TtfEpdFont::resolveFaces() {
  // Map each style face onto the best available source. Regular (0) anchors the
  // family; the others prefer an explicit file, then fall back to synthesizing
  // from a related source (wght axis / faux bold for weight, ital axis / oblique
  // for slant — all handled inside FtFont).
  const bool haveB = sources_[Bold].present;
  const bool haveI = sources_[Italic].present;
  const bool haveBI = sources_[BoldItalic].present;

  // regular
  faces_[Regular].srcIndex = Regular;
  faces_[Regular].weight = 400;
  faces_[Regular].wantItalic = false;

  // bold
  faces_[Bold].srcIndex = haveB ? Bold : Regular;
  faces_[Bold].weight = haveB ? 400 : 700;
  faces_[Bold].wantItalic = false;

  // italic
  faces_[Italic].srcIndex = haveI ? Italic : Regular;
  faces_[Italic].weight = 400;
  faces_[Italic].wantItalic = !haveI;  // oblique/axis only when using the roman source

  // bold-italic: dedicated file > bold-of-italic-file > italic-of-bold-file > roman
  Face& bi = faces_[BoldItalic];
  if (haveBI) {
    bi.srcIndex = BoldItalic;
    bi.weight = 400;
    bi.wantItalic = false;
  } else if (haveI) {
    bi.srcIndex = Italic;
    bi.weight = 700;  // wght axis / faux bold on the italic design
    bi.wantItalic = false;
  } else if (haveB) {
    bi.srcIndex = Bold;
    bi.weight = 400;
    bi.wantItalic = true;  // oblique on the bold design
  } else {
    bi.srcIndex = Regular;
    bi.weight = 700;
    bi.wantItalic = true;
  }
}

bool TtfEpdFont::load(const uint16_t pointSize, const bool twoBit, const size_t glyphCacheBytes,
                      const uint16_t maxGlyphs) {
  loaded_ = false;
  master_ = nullptr;
  for (uint8_t& lock : faceLocks_) lock = 0;
  if (!sources_[Regular].present) return false;
  pointSize_ = pointSize;
  // CrossPoint speaks point-size-at-150-DPI (matching the .cpfont converter's
  // FT_Set_Char_Size(size, size, 150, 150)); FreeInkFont speaks pixels. Convert
  // so vector fonts match the on-glyph size and metrics of the bitmap fonts:
  //   ppem = pointSize * 150 / 72, kept in 26.6 so the fractional part survives
  // (glyphs raster and advance at the exact ppem; the per-face sizePx is the
  // rounded form for the integer-pixel Font API).
  size26_6_ = (static_cast<uint32_t>(pointSize) * FONT_RASTER_DPI * 64u + 36u) / 72u;
  const uint16_t sizePx = static_cast<uint16_t>((size26_6_ + 32u) >> 6);
  resolveFaces();
  for (int i = 0; i < 4; ++i) {
    Face& f = faces_[i];
    f.owner = this;
    f.ft = &f.ftStorage_;
    f.twoBit = twoBit;
    f.sizePx = sizePx;
    // Regular face (style 0) owns the full novel cache budget split into 75% core / 25% tail;
    // styled variants (bold/italic) only hold occasional emphasis words, capped at 64KB/512 glyphs
    // with tail-only eviction.
    f.cap = (i == 0) ? glyphCacheBytes : std::min<size_t>(glyphCacheBytes, 64 * 1024);
    f.maxGlyphs = (i == 0) ? maxGlyphs : std::min<uint16_t>(maxGlyphs, 512);
    f.coreCap = (i == 0) ? (f.cap * 3) / 4 : 0;
    f.tailCap = f.cap - f.coreCap;
    f.maxCoreGlyphs = (i == 0) ? (f.maxGlyphs * 3) / 4 : 0;
    f.maxTailGlyphs = f.maxGlyphs - f.maxCoreGlyphs;
    f.inited = false;
    f.ready = false;
    f.initFailures = 0;
    // Flush the glyph/kern caches, not just the arena cursor: faultGlyph
    // consults the lookup tables before anything else, so entries rasterized
    // at a previous size would serve stale metrics — and their bitmaps get
    // overwritten as new-size glyphs refill the arena from offset 0.
    flushFace(f);
    f.widths.clear();
    f.ligPairCount = 0;                  // re-resolved in initFace; stale pairs must not leak
    for (uint32_t& g : f.ligGid) g = 0;  // across a reload with new sources
  }
  for (int i = 0; i < 4; ++i) {
    shapingCoverage_[i] = 0;
    Source& source = sources_[faces_[i].srcIndex];
    shapers_[i].setTableSource(source.present ? &TtfEpdFont::loadTable : nullptr, source.present ? &source : nullptr);
    // A face given another weight than its file's (a variable font's wght
    // axis) advances by its own metrics; slant leaves advances as they are.
    shapers_[i].setAdvanceSource(faces_[i].weight != 400 ? &TtfEpdFont::advanceThunk : nullptr, &faces_[i]);
    shapers_[i].setScale(size26_6_);
  }
  initFace(faces_[0]);  // regular eagerly: validates the font + gives metrics
  if (!faces_[0].ready) return false;
  for (int i = 1; i < 4; ++i) setupFace(faces_[i]);  // handlers + placeholder metrics (regular's)
  loaded_ = true;
  return true;
}

bool TtfEpdFont::loadVariantOf(TtfEpdFont& master, const uint16_t pointSize, const bool twoBit,
                               const size_t glyphCacheBytes, const uint16_t maxGlyphs) {
  loaded_ = false;
  TtfEpdFont* root = &master;
  while (root->master_) root = root->master_;
  if (!root->loaded_) return false;
  master_ = root;
  for (uint8_t& lock : faceLocks_) lock = 0;
  pointSize_ = pointSize;
  size26_6_ = (static_cast<uint32_t>(pointSize) * FONT_RASTER_DPI * 64u + 36u) / 72u;
  const uint16_t sizePx = static_cast<uint16_t>((size26_6_ + 32u) >> 6);
  for (int i = 0; i < 4; ++i) {
    Face& f = faces_[i];
    const Face& mf = root->faces_[i];
    f.owner = this;
    f.ft = mf.ft;
    f.srcIndex = mf.srcIndex;
    f.weight = mf.weight;
    f.wantItalic = mf.wantItalic;
    f.twoBit = twoBit;
    f.sizePx = sizePx;
    // Variants only use the tail buffer (no core retention)
    f.cap = (i == 0) ? glyphCacheBytes : std::min<size_t>(glyphCacheBytes, 64 * 1024);
    f.maxGlyphs = (i == 0) ? maxGlyphs : std::min<uint16_t>(maxGlyphs, 512);
    f.coreCap = 0;
    f.maxCoreGlyphs = 0;
    f.tailCap = f.cap;
    f.maxTailGlyphs = f.maxGlyphs;
    f.inited = false;
    f.ready = false;
    f.initFailures = 0;
    flushFace(f);
    f.widths.clear();
    f.ligPairCount = 0;
    for (uint32_t& g : f.ligGid) g = 0;
  }
  for (int i = 0; i < 4; ++i) {
    shapingCoverage_[i] = 0;
    Source& source = root->sources_[faces_[i].srcIndex];
    shapers_[i].setTableSource(source.present ? &TtfEpdFont::loadTable : nullptr, source.present ? &source : nullptr);
    shapers_[i].setAdvanceSource(faces_[i].weight != 400 ? &TtfEpdFont::advanceThunk : nullptr, &faces_[i]);
    shapers_[i].setScale(size26_6_);
  }
  initFace(faces_[0]);
  if (!faces_[0].ready) return false;
  for (int i = 1; i < 4; ++i) setupFace(faces_[i]);
  loaded_ = true;
  return true;
}

void TtfEpdFont::initFace(Face& f) {
  if (master_) {
    const size_t idx = static_cast<size_t>(&f - faces_);
    Face& mf = master_->faces_[idx];
    if (f.inited && f.ready && mf.ready) return;
    if (f.initFailures >= 2) return;
    if (!mf.ready) master_->initFace(mf);
    f.ready = mf.ready;
    f.inited = mf.inited;
    if (!f.ready) {
      f.initFailures++;
      return;
    }
    f.initFailures = 0;
    f.ligPairCount = mf.ligPairCount;
    for (int i = 0; i < 5; ++i) {
      f.ligGid[i] = mf.ligGid[i];
      f.ligPairs[i] = mf.ligPairs[i];
    }
    setupFace(f);
    return;
  }
  if (f.inited && f.ready) return;
  if (f.initFailures >= 2) return;
  const Source& s = sources_[f.srcIndex];
  if (!s.present) {
    f.ready = false;
    f.inited = true;
    return;
  }
  const auto tryInit = [&]() {
    return s.streamed ? f.ft->initStream(s.read, s.ctx, s.fileSize, f.sizePx, f.weight, f.wantItalic)
                      : f.ft->init(s.data, s.len, f.sizePx, f.weight, f.wantItalic);
  };
  f.ready = tryInit();
  if (!f.ready) {
    evictionLocked_ = true;
    freeink::MemoryManager::instance().ensureFree(16 * 1024);
    evictionLocked_ = false;
    f.ready = tryInit();
  }
  if (!f.ready) {
    // Transient failure under heap pressure; leave f.inited false so a later fault can retry,
    // but bound retries so a persistent failure doesn't thrash ensureFree on every glyph.
    f.inited = false;
    f.initFailures++;
    return;
  }
  f.initFailures = 0;
  f.inited = true;
  if (f.ready) {
    // Full auto-hinting + stem darkening pair with the BW-aware quantizer in
    // faultGlyph: the 50% ink threshold needs stems snapped to full-coverage
    // pixels or strokes break up / vary per letter on BW page turns (see
    // platformio.ini's FREEINK_FONT_ENABLE_AUTOHINT note). Auto (both axes)
    // rather than Light (vertical only): Light leaves stem WIDTHS fractional,
    // so the ink threshold prints the same-width stem as 1px or 2px depending
    // on each glyph's horizontal phase — visibly uneven letter weights. Auto
    // equalizes stem widths across the face. Darkening nudges borderline-thin
    // strokes over the threshold.
    freeink::font::FtFont::RenderOptions ro;
    ro.hinting = freeink::font::FtFont::HintingMode::Auto;
    ro.stemDarkening = true;
    if (!f.ft->setRenderOptions(ro)) {
      LOG_ERR("TTF", "Auto hinting unavailable (FREEINK_FONT_ENABLE_AUTOHINT not compiled)");
    }
    // GPOS kerning: modern variable fonts (e.g. Merriweather VF) ship pair kerning
    // exclusively in GPOS. Memory-backed (resident) faces borrow a zero-copy view.
    // For streamed faces on PSRAM-equipped boards, allow FtFont to fetch and own
    // only the exact GPOS table (allocated via fiFontMalloc into PSRAM), keeping it
    // bounded (256 KB) so multi-megabyte CJK GPOS tables won't allocate.
    // On boards without PSRAM (C3), keep budget 0 to protect tight DRAM.
#if defined(BOARD_HAS_PSRAM)
    f.ft->setGposByteBudget(256 * 1024);
#else
    f.ft->setGposByteBudget(0);
#endif
    resolveLigatures(f);
  }
  // Caches are NOT pre-reserved: the byte arenas (f.coreBmp / f.tailBmp) and the glyph tables
  // grow on demand in faultGlyph and converge on the book's page needs (see the
  // header's memory note). f.cap is only the hard ceiling that triggers a flush.
  setupFace(f);
}

void TtfEpdFont::resolveLigatures(Face& f) {
  // One GSUB pass per face init: resolve the standard Latin ligatures to glyph
  // IDs, then drop the table — nothing else queries GSUB, so a streamed face
  // never keeps its (budgeted) table copy resident.
  static constexpr uint32_t kComps[5][3] = {
      {'f', 'f', 0}, {'f', 'i', 0}, {'f', 'l', 0}, {'f', 'f', 'i'}, {'f', 'f', 'l'}};
  f.ft->setGsubByteBudget(48 * 1024);  // C3 DRAM discipline: oversized GSUB → no ligatures, not OOM
  for (int i = 0; i < 5; ++i) f.ligGid[i] = f.ft->ligatureGlyphId(kComps[i], kComps[i][2] ? 3 : 2);
  f.ft->releaseLigatureTable();

  // Pair table for EpdFont::applyLigatures(), keyed on the U+FB00–FB04
  // presentation codepoints. A ligature is usable if GSUB named a glyph or the
  // cmap maps the presentation codepoint directly. Entries are appended in
  // ascending key order (the ff/fi/fl keys sort below the FB00-chained ones).
  auto avail = [&f](const int i) { return f.ligGid[i] != 0 || f.ft->hasGlyph(0xFB00u + i); };
  f.ligPairCount = 0;
  auto add = [&f](const uint32_t left, const uint32_t right, const uint32_t out) {
    f.ligPairs[f.ligPairCount++] = EpdLigaturePair{(left << 16) | right, out};
  };
  if (avail(0)) add('f', 'f', 0xFB00);
  if (avail(1)) add('f', 'i', 0xFB01);
  if (avail(2)) add('f', 'l', 0xFB02);
  if (avail(0)) {  // ffi/ffl chain through the ff result as the new left
    if (avail(3)) add(0xFB00, 'i', 0xFB03);
    if (avail(4)) add(0xFB00, 'l', 0xFB04);
  }
}

void TtfEpdFont::setupFace(Face& f) {
  // Metrics from this face once live, else borrow the (always-live) regular
  // face's — same font/size, so a fine placeholder until this face is faulted.
  freeink::font::FtFont& src = f.ready ? *f.ft : *faces_[0].ft;
  // Fractional-ppem line metrics, rounded once here rather than per-call.
  freeink::font::FtFont::LineMetrics lm;
  int ascent, lineHeight;
  if (src.lineMetrics26_6(f.owner->size26_6_, lm)) {
    ascent = static_cast<int>((lm.ascender26_6 + 32) >> 6);
    lineHeight = static_cast<int>((lm.height26_6 + 32) >> 6);
  } else {
    ascent = src.ascent(f.sizePx);
    lineHeight = src.lineHeight(f.sizePx);
  }
  f.data = EpdFontData{};
  f.data.advanceY = static_cast<uint8_t>(lineHeight > 255 ? 255 : (lineHeight < 0 ? 0 : lineHeight));
  f.data.ascender = ascent;
  f.data.descender = lineHeight - ascent > 0 ? lineHeight - ascent : 0;
  f.data.is2Bit = f.twoBit;
  f.data.glyphMissHandler = &TtfEpdFont::missThunk;
  f.data.glyphMissCtx = &f;
  f.data.advanceHandler = &TtfEpdFont::widthThunk;
  f.data.coverageHandler = &TtfEpdFont::coverageThunk;
  f.data.vectorBitmapHandler = &TtfEpdFont::bitmapThunk;
  // GSUB-derived ligature pairs (resolveLigatures). Empty until this face
  // inits — a lazy style renders its first pass ligature-free, then picks
  // them up once its glyphs fault the face in.
  f.data.ligaturePairs = f.ligPairCount ? f.ligPairs : nullptr;
  f.data.ligaturePairCount = f.ligPairCount;
  f.data.kernHandler = &TtfEpdFont::kernThunk;
  f.data.shapeHandler = &TtfEpdFont::shapeThunk;
}

void TtfEpdFont::flushFace(Face& f) {
  f.glyphs.clear();
  f.cps.clear();
  f.slot.clear();
  f.kernKeys.clear();
  f.kernVals.clear();
  f.coreUsed = 0;
  f.tailUsed = 0;
  f.coreCount = 0;
  f.coreFull = false;
  f.miniMetadataOnly = false;
  f.faultFailed = false;
  f.flushed = true;
}

void TtfEpdFont::trimTail(Face& f) {
  if (f.miniMetadataOnly || f.tailCap == 0) {
    flushFace(f);
    return;
  }
  size_t w = 0;
  for (size_t r = 0; r < f.cps.size(); ++r) {
    if (f.slot[r] < f.coreCount) {
      f.cps[w] = f.cps[r];
      f.slot[w] = f.slot[r];
      ++w;
    }
  }
  f.cps.resize(w);
  f.slot.resize(w);
  f.glyphs.resize(f.coreCount);
  f.tailUsed = 0;
  f.flushed = true;
}

void TtfEpdFont::clearCache() {
  // Retain resident glyph data across PrewarmScopes (mirrors SdCardFont::resetStyleMiniData):
  // build() faults only missing codepoints against f.cps, which lets the idle
  // prewarm of page N+1 serve the actual page turn with zero FreeType rasterizations.
  // Full cache release still happens on memory pressure via releaseResidentCaches().
  // If an allocation failure left incomplete glyphs (miniMetadataOnly), flush so next pass retries.
  for (Face& f : faces_) {
    if (f.inited && f.miniMetadataOnly) flushFace(f);
  }
}

void TtfEpdFont::releaseResidentCaches() {
  if (evictionLocked_) return;  // mid-fault: this font's faces are live
  for (ComplexShaper& shaper : shapers_) shaper.release();
  for (int i = 0; i < 4; ++i) {
    Face& f = faces_[i];
    f.initFailures = 0;
    // Actually RELEASE the caches (swap-with-empty frees capacity; clear() alone
    // would not).
    flushFace(f);
    freeink::font::PsramVector<uint8_t>().swap(f.coreBmp);
    freeink::font::PsramVector<uint8_t>().swap(f.tailBmp);
    freeink::font::PsramVector<EpdGlyph>().swap(f.glyphs);
    freeink::font::PsramVector<uint32_t>().swap(f.cps);
    freeink::font::PsramVector<uint16_t>().swap(f.slot);
    freeink::font::PsramVector<uint64_t>().swap(f.kernKeys);
    freeink::font::PsramVector<int8_t>().swap(f.kernVals);
    freeink::font::PsramVector<uint32_t>().swap(f.widths);
    // Keep the regular face's FreeType face live so coverage()/metrics still
    // answer without a reload (mirrors SD keeping its interval table resident).
    // Shed the lazy bold/italic/bold-italic faces entirely; they re-init on the
    // next glyph fault for that style.
    if (i == 0) continue;
    if (master_) {
      f.inited = false;
      f.ready = false;
      continue;
    }
    if (faceLocks_[i] > 0) continue;
    if (f.inited) {
      f.ft->deinit();
      f.inited = false;
      f.ready = false;
    }
  }
}

const EpdGlyph* TtfEpdFont::Face::cachedGlyph(const uint32_t cp) const {
  const auto it = std::lower_bound(cps.begin(), cps.end(), cp);
  if (it == cps.end() || *it != cp) return nullptr;
  return &glyphs[slot[static_cast<size_t>(it - cps.begin())]];
}

uint16_t TtfEpdFont::widthThunk(void* ctx, const unsigned cp) {
  static constexpr uint16_t UNKNOWN = 0xFFFF;
  static constexpr size_t SLOTS = 2048;  // a power of two
  Face& f = *static_cast<Face*>(ctx);
  if (!f.ready || shaping::inTokenPlanes(cp)) return UNKNOWN;
  uint32_t* known = nullptr;
  if (cp > UINT16_MAX) {
    if (const auto* glyph = f.cachedGlyph(cp)) return glyph->advanceX;
  } else if (!f.widths.empty() || reserveChecked(f.widths, SLOTS, SLOTS, SLOTS)) {
    if (f.widths.empty()) f.widths.resize(SLOTS, 0);
    known = &f.widths[(cp * 2654435761u >> 21) & (SLOTS - 1)];
    if (*known >> 16 == cp) return static_cast<uint16_t>(*known);
  }
  const auto gid = f.ft->glyphId(cp);
  const int32_t advance = gid ? f.ft->advanceGlyph26_6(gid, f.owner->size26_6_) : -1;
  if (advance < 0) return UNKNOWN;
  const auto width = static_cast<uint16_t>(fp4::truncate26_6_to_4(advance));
  if (known) *known = cp << 16 | width;
  return width;
}

const EpdGlyph* TtfEpdFont::faultGlyph(Face& f, const uint32_t cp, const bool allowFlush) {
  if (glyphLoadFailed_ && glyphLoadFailed_->load(std::memory_order_relaxed)) return nullptr;
  if (!f.inited || (master_ && !master_->faces_[&f - faces_].ready)) initFace(f);
  if (!f.ready) {
    f.faultFailed = true;
    if (glyphLoadFailed_) glyphLoadFailed_->store(true, std::memory_order_relaxed);
    return nullptr;
  }
  if (const auto* glyph = f.cachedGlyph(cp)) return glyph;

  // Resolve to a glyph ID: cmap first, then the GSUB result for the ligature
  // presentation codepoints (whose glyphs commonly have no cmap entry at all).
  // Shaped glyph tokens name a glyph ID directly (ShapingTokens.h).
  freeink::font::FtFont::GlyphId gid = shaping::isGlyphToken(cp) ? shaping::glyphTokenId(cp) : f.ft->glyphId(cp);
  if (gid == 0 && cp >= 0xFB00u && cp <= 0xFB04u) gid = f.ligGid[cp - 0xFB00u];
  if (gid == 0 && cp != REPLACEMENT_GLYPH) return nullptr;

  const size_t faceIdx = static_cast<size_t>(&f - faces_);
  FaceLock lock(master_ ? master_ : this, faceIdx);

  // The metrics pass costs a second glyph load per miss, but retains the
  // fractional advance; GlyphBitmap.advance is whole pixels. Truncate to 12.4
  // below so only the renderer rounds advance + kerning to whole pixels.
  const uint32_t size26_6 = f.owner->size26_6_;
  freeink::font::FtFont::GlyphMetrics gm;
  const bool haveMetrics = f.ft->metricsGlyph26_6(gid, size26_6, gm);
  const freeink::font::GlyphBitmap* g = f.ft->rasterizeGlyph26_6(gid, size26_6);
  if (glyphLoadFailed_ && (!haveMetrics || !g)) {
    glyphLoadFailed_->store(true, std::memory_order_relaxed);
    return nullptr;
  }
  uint32_t px = (g && g->pixels) ? static_cast<uint32_t>(g->width) * g->height : 0;
  size_t bytes = px ? (f.twoBit ? (px + 3) / 4 : (px + 7) / 8) : 0;
  if (bytes > f.cap) {
    bytes = 0;
    px = 0;
    f.miniMetadataOnly = true;
  }
  // Determine whether this glyph routes to coreBmp or tailBmp
  if (!f.coreFull) {
    if (f.coreCount >= f.maxCoreGlyphs || f.coreUsed + bytes > f.coreCap) {
      f.coreFull = true;
    }
  }

  // Route to tail buffer when core is full, or when this face is tail-only (coreCap == 0)
  if (f.coreFull || f.coreCap == 0) {
    // Route to tail buffer: trim tail on overflow (or flush if face has no core)
    const size_t tailGlyphs = f.glyphs.size() - f.coreCount;
    if (tailGlyphs >= f.maxTailGlyphs || f.tailUsed + bytes > f.tailCap) {
      if (!allowFlush) {
        f.flushed = true;
        return nullptr;
      }
      trimTail(f);
      if (bytes > f.tailCap) {
        bytes = 0;
        px = 0;
        f.miniMetadataOnly = true;
      }
      // If trimTail fell back to flushFace, core was cleared (coreFull = false, coreCount = 0).
      // Re-evaluate coreFull for the freshly flushed face so isTail routes to core.
      if (!f.coreFull && (f.coreCount >= f.maxCoreGlyphs || f.coreUsed + bytes > f.coreCap)) {
        f.coreFull = true;
      }
    }
  }

  const bool isTail = f.coreFull || f.coreCap == 0;

  // All growth below is exact and heap-checked (see reserveChecked). On a
  // failed grow, ask the memory manager to evict rebuildable caches (render
  // glyph cache, other fonts' arenas — evictionLocked_ keeps THIS font's
  // faces alive) and retry once. After that: a failed table grow is an
  // uncached miss (caller skips the glyph this pass); a failed arena grow
  // degrades to an advance-only glyph so layout survives.
  static constexpr size_t kTableStep = 64;
  const auto growTables = [&]() {
    return reserveChecked(f.glyphs, f.glyphs.size() + 1, kTableStep, f.maxGlyphs) &&
           reserveChecked(f.cps, f.cps.size() + 1, kTableStep, f.maxGlyphs) &&
           reserveChecked(f.slot, f.slot.size() + 1, kTableStep, f.maxGlyphs);
  };
  const auto evictOthers = [&]() {
    evictionLocked_ = true;
    freeink::MemoryManager::instance().ensureFree(16 * 1024);
    evictionLocked_ = false;
  };
  if (!growTables()) {
    evictOthers();
    if (!growTables()) {
      f.faultFailed = true;
      if (glyphLoadFailed_) glyphLoadFailed_->store(true, std::memory_order_relaxed);
      return nullptr;
    }
  }

  auto& bmpVec = isTail ? f.tailBmp : f.coreBmp;
  size_t& bmpUsed = isTail ? f.tailUsed : f.coreUsed;
  const size_t bmpCap = isTail ? f.tailCap : f.coreCap;

  if (px && !reserveChecked(bmpVec, bmpUsed + bytes, 4096, bmpCap)) {
    evictOthers();
    if (!reserveChecked(bmpVec, bmpUsed + bytes, 4096, bmpCap)) {
      if (glyphLoadFailed_) {
        glyphLoadFailed_->store(true, std::memory_order_relaxed);
        return nullptr;
      }
      bytes = 0;
      px = 0;
      f.miniMetadataOnly = true;
    }
  }

  if (!g || !haveMetrics) f.miniMetadataOnly = true;
  EpdGlyph eg{};
  const int32_t adv12_4 = haveMetrics ? fp4::truncate26_6_to_4(gm.advance26_6) : (g ? g->advance << 4 : 0);
  eg.advanceX = static_cast<uint16_t>(adv12_4 < 0 ? 0 : adv12_4);
  if (px && g && g->pixels) {
    // Grow the byte arena on demand toward the book's page high-water mark.
    // flush/trim above guarantees bmpUsed + bytes <= bmpCap, so this never exceeds
    // the ceiling; capacity is retained across page turns (clearCache keeps it).
    if (bmpVec.size() < bmpUsed + bytes) bmpVec.resize(bmpUsed + bytes, 0);
    uint8_t* dst = bmpVec.data() + bmpUsed;
    for (size_t i = 0; i < bytes; ++i) dst[i] = 0;
    for (uint32_t i = 0; i < px; ++i) {
      const uint8_t a = g->pixels[i];
      if (f.twoBit) {
        // Same 25/50/75% level thresholds as the .cpfont converter
        // (fontconvert_sdcard.py's 4-bit >=4/8/12 downsample), so a TTF face
        // prints at the same stroke weight as its .cpfont rendition. The BW
        // page-turn pass inks ANY nonzero level, so the 25% start is what
        // gives CJK strokes their full weight; starting at 50% rendered
        // visibly thinner than cpfont.
        const uint8_t v = a < 64 ? 0 : a < 128 ? 1 : a < 192 ? 2 : 3;
        dst[i >> 2] |= static_cast<uint8_t>(v << ((3 - (i & 3)) * 2));
      } else if (a >= 128) {
        dst[i >> 3] |= static_cast<uint8_t>(1u << (7 - (i & 7)));
      }
    }
    eg.width = static_cast<uint8_t>(g->width);
    eg.height = static_cast<uint8_t>(g->height);
    eg.left = g->xoff;
    // FreeInkFont's yoff is negative-above (top offset from baseline); CrossPoint's
    // EpdGlyph.top is positive-above (renderer computes screen Y = cursorY - top,
    // matching the .cpfont converter's top = FreeType bitmap_top). Flip the sign.
    eg.top = static_cast<int16_t>(-g->yoff);
    eg.dataOffset = static_cast<uint32_t>(bmpUsed);
    eg.dataLength = static_cast<uint16_t>(bytes);
    bmpUsed += bytes;
  } else {
    eg.dataOffset = static_cast<uint32_t>(bmpUsed);
    eg.dataLength = 0;
  }

  f.glyphs.push_back(eg);
  if (!isTail) {
    f.coreCount++;
  }
  const uint16_t newIdx = static_cast<uint16_t>(f.glyphs.size() - 1);
  const auto it = std::lower_bound(f.cps.begin(), f.cps.end(), cp);
  const size_t pos = static_cast<size_t>(it - f.cps.begin());
  f.cps.insert(it, cp);
  f.slot.insert(f.slot.begin() + pos, newIdx);
  return &f.glyphs[newIdx];
}

int8_t TtfEpdFont::faultKern(Face& f, const uint32_t leftCp, const uint32_t rightCp) {
  if (leftCp == 0 || rightCp == 0) return 0;
  if (!f.inited || (master_ && !master_->faces_[&f - faces_].ready)) initFace(f);
  if (!f.ready) return 0;
  const uint64_t key = (uint64_t(leftCp) << 32) | rightCp;
  {
    const auto it = std::lower_bound(f.kernKeys.begin(), f.kernKeys.end(), key);
    if (it != f.kernKeys.end() && *it == key) return f.kernVals[static_cast<size_t>(it - f.kernKeys.begin())];
  }

  // 26.6 → 4.4 (round-half-away), clamped to the int8 contract (±8px, far
  // beyond any real kern at reader sizes).
  const int32_t k26 = f.ft->kerning26_6(leftCp, rightCp, f.owner->size26_6_);
  int32_t k4 = (k26 + (k26 < 0 ? -2 : 2)) / 4;
  if (k4 < -128) k4 = -128;
  if (k4 > 127) k4 = 127;

  // Text uses few distinct pairs; the cap only guards against pathological
  // content churning the cache without bound.
  static constexpr size_t kKernCap = 512;
  if (f.kernKeys.size() >= kKernCap) {
    f.kernKeys.clear();
    f.kernVals.clear();
  }
  // One-time exact reserve: with capacity pinned at the cap, the sorted
  // inserts below never touch the allocator. Uncached result if the heap
  // cannot fund the cache at all.
  if (!reserveChecked(f.kernKeys, kKernCap, kKernCap, kKernCap) ||
      !reserveChecked(f.kernVals, kKernCap, kKernCap, kKernCap)) {
    return static_cast<int8_t>(k4);
  }
  const auto it = std::lower_bound(f.kernKeys.begin(), f.kernKeys.end(), key);
  const size_t pos = static_cast<size_t>(it - f.kernKeys.begin());
  f.kernKeys.insert(it, key);
  f.kernVals.insert(f.kernVals.begin() + pos, static_cast<int8_t>(k4));
  return static_cast<int8_t>(k4);
}

const EpdGlyph* TtfEpdFont::missThunk(void* ctx, const uint32_t codepoint) {
  Face* f = static_cast<Face*>(ctx);
  return f->owner->faultGlyph(*f, codepoint);
}
std::optional<int8_t> TtfEpdFont::kernThunk(void* ctx, const uint32_t leftCp, const uint32_t rightCp) {
  Face* f = static_cast<Face*>(ctx);
  return f->owner->faultKern(*f, leftCp, rightCp);
}
bool TtfEpdFont::shapeThunk(void* ctx, const char* utf8, std::string* out) {
  Face* f = static_cast<Face*>(ctx);
  TtfEpdFont* owner = f->owner;
  const uint8_t src = f->srcIndex;
  if (owner->shapingCoverage_[src] == 0) {
    // Only faces that draw a shaped script get a shaper: a Latin face would
    // load its layout tables just to emit .notdef glyphs. The regular face is
    // always live; another file's face decides once its init succeeds.
    Face* probe = src == owner->faces_[0].srcIndex ? &owner->faces_[0] : f;
    if (!probe->inited || (owner->master_ && !owner->master_->faces_[probe - owner->faces_].ready))
      owner->initFace(*probe);
    if (!probe->ready) return false;
    const bool drawsIndic = std::any_of(std::begin(indic::SCRIPTS), std::end(indic::SCRIPTS),
                                        [probe](const indic::ScriptInfo& s) { return probe->ft->hasGlyph(s.probe); });
    owner->shapingCoverage_[src] = drawsIndic ? 1 : 2;
  }
  if (owner->shapingCoverage_[src] != 1) return false;
  // A failed init frees memory, which releases shaping state: never inside shape().
  if (!f->inited || (owner->master_ && !owner->master_->faces_[f - owner->faces_].ready)) owner->initFace(*f);
  return owner->shapers_[f - owner->faces_].shape(utf8, *out);
}

int32_t TtfEpdFont::advanceThunk(void* ctx, const uint32_t glyph) {
  Face* f = static_cast<Face*>(ctx);
  // Called inside shape(): shapeThunk already initialized this face.
  freeink::font::FtFont::GlyphMetrics metrics;
  return f->ready && f->ft->metricsGlyph26_6(glyph, f->owner->size26_6_, metrics) ? metrics.advance26_6 : -1;
}

bool TtfEpdFont::readSource(const Source& src, const uint32_t offset, uint8_t* buffer, const uint32_t count,
                            const bool noteFailure) {
  if (!src.streamed) {
    if (offset > src.len || count > src.len - offset) return false;
    std::memcpy(buffer, src.data + offset, count);
    return true;
  }
  if (offset > src.fileSize || count > src.fileSize - offset) return false;
  if (src.read(src.ctx, offset, buffer, count) == count) return true;
  if (noteFailure) ComplexShaper::noteSourceUnavailable();
  return false;
}

bool TtfEpdFont::readSfntHeader(const Source& src, const bool noteFailure, uint32_t* base, uint8_t (&header)[12]) {
  *base = 0;
  if (!readSource(src, 0, header, sizeof(header), noteFailure)) return false;
  if (ot::Table(header, sizeof(header)).u32(0) != ot::tag("ttcf")) return true;
  uint8_t first[4];
  if (!readSource(src, 12, first, sizeof(first), noteFailure)) return false;
  *base = ot::Table(first, sizeof(first)).u32(0);
  return readSource(src, *base, header, sizeof(header), noteFailure);
}

uint32_t TtfEpdFont::contentKey() const {
  uint32_t hash = fnv1a::OFFSET_BASIS;
  for (const Source& src : sources_) {
    const auto size = static_cast<uint32_t>(src.present ? (src.streamed ? src.fileSize : src.len) : 0);
    hash = fnv1a::hash(&size, sizeof(size), hash);
    uint32_t base;
    uint8_t header[12];
    if (!src.present || !readSfntHeader(src, false, &base, header)) continue;
    hash = fnv1a::hash(header, sizeof(header), hash);
    // Real fonts have a few dozen tables; the cap bounds a corrupt count.
    const uint32_t numTables = std::min<uint32_t>(ot::Table(header, sizeof(header)).u16(4), 256);
    uint8_t records[16 * 16];
    for (uint32_t done = 0; done < numTables;) {
      const uint32_t count = std::min<uint32_t>(numTables - done, sizeof(records) / 16);
      if (!readSource(src, base + sizeof(header) + 16 * done, records, 16 * count, false)) break;
      hash = fnv1a::hash(records, 16 * count, hash);
      done += count;
    }
  }
  return hash | 1u;
}

uint8_t* TtfEpdFont::loadTable(void* ctx, const uint32_t tag, uint32_t* length) {
  const Source* src = static_cast<const Source*>(ctx);
  const auto readAt = [src](const uint32_t offset, uint8_t* buf, const uint32_t count) {
    return readSource(*src, offset, buf, count, true);
  };

  uint32_t base;
  uint8_t header[12];
  if (!readSfntHeader(*src, true, &base, header)) return nullptr;
  const uint16_t numTables = ot::Table(header, sizeof(header)).u16(4);
  for (uint16_t i = 0; i < numTables; ++i) {
    uint8_t record[16];
    if (!readAt(base + 12 + 16u * i, record, sizeof(record))) return nullptr;
    const ot::Table entry(record, sizeof(record));
    if (entry.u32(0) != tag) continue;
    const uint32_t offset = entry.u32(8);
    const uint32_t size = entry.u32(12);
    auto* table = static_cast<uint8_t*>(ComplexShaper::allocate(size ? size : 1));
    if (table == nullptr) return nullptr;
    if (!readAt(offset, table, size)) {
      ComplexShaper::deallocate(table);
      return nullptr;
    }
    *length = size;
    return table;
  }
  return nullptr;
}

const uint8_t* TtfEpdFont::bitmapThunk(void* ctx, const EpdGlyph* glyph) {
  if (glyph == nullptr || glyph->dataLength == 0) return nullptr;
  Face* f = static_cast<Face*>(ctx);
  const EpdGlyph* base = f->glyphs.data();
  const size_t total = f->glyphs.size();
  if (base == nullptr || total == 0) return nullptr;

  const auto glyphAddr = reinterpret_cast<uintptr_t>(glyph);
  const auto baseAddr = reinterpret_cast<uintptr_t>(base);
  const auto endAddr = baseAddr + total * sizeof(EpdGlyph);
  if (glyphAddr < baseAddr || glyphAddr >= endAddr) return nullptr;

  if (glyph >= base + f->coreCount) {
    if (glyph->dataOffset + glyph->dataLength > f->tailBmp.size()) return nullptr;
    return f->tailBmp.data() + glyph->dataOffset;
  }
  if (glyph->dataOffset + glyph->dataLength > f->coreBmp.size()) return nullptr;
  return f->coreBmp.data() + glyph->dataOffset;
}
bool TtfEpdFont::coverageThunk(void* ctx, const uint32_t codepoint) {
  auto& face = *static_cast<Face*>(ctx);
  auto* owner = face.owner;
  if (shaping::isGlyphToken(codepoint)) return true;  // only shapers emit them, from this font's own tables
  // Custom UI fonts fall back one glyph at a time, so coverage must match
  // the actual style. Other callers keep the always-live regular-face probe.
  auto& probe = owner->glyphLoadFailed_ ? face : owner->faces_[0];
  if (owner->glyphLoadFailed_) {
    if (owner->glyphLoadFailed_->load(std::memory_order_relaxed)) return false;
    if (!probe.inited || (owner->master_ && !owner->master_->faces_[&probe - owner->faces_].ready)) {
      owner->initFace(probe);
    }
    if (!probe.ready) {
      owner->glyphLoadFailed_->store(true, std::memory_order_relaxed);
      return false;
    }
  }
  if (probe.ft->hasGlyph(codepoint)) return true;
  // Ligature presentation codepoints resolvable through GSUB despite no cmap
  // entry (some EPUBs carry literal U+FB01/U+FB02 in their text).
  return codepoint >= 0xFB00u && codepoint <= 0xFB04u && probe.ligGid[codepoint - 0xFB00u] != 0;
}

EpdFontFamily TtfEpdFont::family() const {
  return EpdFontFamily(pointSize_, &faces_[0].font, &faces_[1].font, &faces_[2].font, &faces_[3].font);
}

bool TtfEpdFont::build(const char* utf8, const uint8_t style) {
  if (!loaded_ || utf8 == nullptr || style >= 4) return false;
  Face& f = faces_[style];
  if (f.miniMetadataOnly) flushFace(f);
  f.flushed = false;
  f.faultFailed = false;
  const auto* p = reinterpret_cast<const unsigned char*>(utf8);
  while (*p != '\0') {
    const uint32_t cp = utf8NextCodepoint(&p);
    if (!shaping::isPositionToken(cp)) faultGlyph(f, cp, /*allowFlush=*/true);
  }
  // If faultGlyph() flushed the face mid-pass on capacity exhaustion, a second
  // pass faults back the earlier codepoints of this page without flushing again.
  if (f.flushed && !f.miniMetadataOnly && !f.faultFailed) {
    if (addCoverage(utf8, style)) return true;
    if (f.miniMetadataOnly || f.faultFailed) return false;
    flushFace(f);
    return addCoverage(utf8, style);
  }
  return !f.miniMetadataOnly && !f.faultFailed;
}
bool TtfEpdFont::addCoverage(const char* utf8, const uint8_t style) {
  if (!loaded_ || utf8 == nullptr || style >= 4) return false;
  Face& f = faces_[style];
  f.flushed = false;
  f.faultFailed = false;
  const auto* p = reinterpret_cast<const unsigned char*>(utf8);
  while (*p != '\0') {
    const uint32_t cp = utf8NextCodepoint(&p);
    if (!shaping::isPositionToken(cp)) faultGlyph(f, cp, /*allowFlush=*/false);
    if (f.flushed || f.miniMetadataOnly || f.faultFailed) return false;
  }
  return true;
}

#endif  // CROSSPOINT_VECTOR_FONTS
