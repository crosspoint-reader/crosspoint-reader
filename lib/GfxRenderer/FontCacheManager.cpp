#include "FontCacheManager.h"

#include <BuiltinFonts.h>
#include <InkFont.h>
#include <Logging.h>
#include <SdCardFont.h>
#include <ShapingTokens.h>
#include <TtfEpdFont.h>
#include <Utf8.h>

#include <algorithm>
#include <cstring>

FontCacheManager::FontCacheManager(const std::map<int, EpdFontFamily>& fontMap, const SdCardFontMap& sdCardFonts,
                                   const std::map<int, TtfEpdFont*>& ttfFonts)
    : fontMap_(fontMap), sdCardFonts_(sdCardFonts), ttfFonts_(ttfFonts) {}

void FontCacheManager::clearCache() {
  builtinFonts::endPage();
  clearOtherCaches();
}

void FontCacheManager::clearOtherCaches() {
#if CROSSPOINT_CPFONT
  for (auto& [id, font] : sdCardFonts_) {
    font->clearCache();
  }
#endif
#if CROSSPOINT_VECTOR_FONTS
  for (auto& [id, font] : ttfFonts_) {
    if (font) font->clearCache();
  }
#endif
}

void FontCacheManager::releaseSdFontCaches() {
  if (releaseCb_) releaseCb_(releaseCtx_);
  builtinFonts::endPage();
  builtinFonts::releaseLetters();
  InkFont::releaseCaches();
  nextPage_.clear();
#if CROSSPOINT_CPFONT
  for (auto& [id, font] : sdCardFonts_) {
    font->releaseResidentCaches();
  }
#endif
#if CROSSPOINT_VECTOR_FONTS
  for (auto& [id, font] : ttfFonts_) {
    if (font) font->releaseResidentCaches();
  }
#endif
}

bool FontCacheManager::prewarmCache(int fontId, const char* utf8Text, uint8_t styleMask, bool accumulate) {
  // TTF (vector) font prewarm path. This is the single dispatch every draw path
  // funnels through (reader endScanAndPrewarm, the settings preview, UI text),
  // so building here covers them all. For TTF, build() maintains an accumulating
  // cache across render scopes, flushing only on capacity exhaustion or degradation;
  // addCoverage() faults incremental codepoints without evicting nearer pages.
#if CROSSPOINT_VECTOR_FONTS
  auto tit = ttfFonts_.find(fontId);
  if (tit != ttfFonts_.end() && tit->second) {
    bool ok = true;
    for (uint8_t i = 0; i < 4; ++i) {
      if (styleMask & (1 << i)) {
        const bool stepOk = accumulate ? tit->second->addCoverage(utf8Text, i) : tit->second->build(utf8Text, i);
        ok = ok && stepOk;
      }
    }
    return ok;
  }
#endif

#if CROSSPOINT_CPFONT
  // SD card font prewarm path: prewarm all requested styles in one call
  auto it = sdCardFonts_.find(fontId);
  if (it != sdCardFonts_.end()) {
    int missed = it->second->prewarm(utf8Text, styleMask, /*metadataOnly=*/false, /*loadKernLig=*/true, accumulate);
    if (missed > 0) {
      LOG_DBG("FCM", "prewarmCache(SD): %d glyph(s) not found (styleMask=0x%02X)", missed, styleMask);
    }
    return true;
  }
#endif

  // Built-in fonts draw on demand. Only the page cache needs preparing.
  const auto builtin = fontMap_.find(fontId);
  if (builtin == fontMap_.end()) return true;
  const auto* data = builtin->second.getData(EpdFontFamily::REGULAR);
  if (!data || !data->metricsHandler) return true;
  builtinFonts::beginPage();
  if (data->prewarmHandler) {
    for (uint8_t style = 0; style < 4; ++style) {
      if (!(styleMask & 1 << style)) continue;
      const auto* face = builtin->second.getData(static_cast<EpdFontFamily::Style>(style));
      face->prewarmHandler(face->glyphMissCtx, utf8Text);
    }
    return true;
  }
  if (!accumulate && styleMask == 1 && builtinFonts::isBuiltin(data)) builtinFonts::reservePage(data, utf8Text);
  return true;
}

int FontCacheManager::getIdleLookaheadPages(const int fontId) const {
#if CROSSPOINT_VECTOR_FONTS
  return ttfFonts_.count(fontId) > 0 ? 5 : 1;
#else
  (void)fontId;
  return 1;
#endif
}

bool FontCacheManager::isScanning() const { return scratch_.scanning(); }

uint8_t FontCacheManager::resolveScanStyle(int fontId, EpdFontFamily::Style style) const {
  const uint8_t baseStyle = static_cast<uint8_t>(style) & 0x03;

#if CROSSPOINT_CPFONT
  const auto sdFont = sdCardFonts_.find(fontId);
  if (sdFont != sdCardFonts_.end()) return sdFont->second->resolveStyle(baseStyle);
#endif

  const auto font = fontMap_.find(fontId);
  if (font == fontMap_.end()) return baseStyle;

  const EpdFontData* resolvedData = font->second.getData(static_cast<EpdFontFamily::Style>(baseStyle));
  for (uint8_t candidate = 0; candidate < 4; candidate++) {
    if (font->second.getData(static_cast<EpdFontFamily::Style>(candidate)) == resolvedData) return candidate;
  }
  return baseStyle;
}

void FontCacheManager::recordText(const char* text, int fontId, EpdFontFamily::Style style) {
  if (!isScanning() || !text || *text == '\0') return;

  uint8_t fontSlot = scanFontCount_;
  for (uint8_t i = 0; i < scanFontCount_; i++) {
    if (scanFontIds_[i] == fontId) {
      fontSlot = i;
      break;
    }
  }
  if (fontSlot == scanFontCount_) {
    if (scanFontCount_ >= MAX_SCAN_FONTS) return;
    scanFontIds_[scanFontCount_++] = fontId;
  }

  const uint8_t resolvedStyle = resolveScanStyle(fontId, style);
  const uint8_t group = fontSlot * 4 + resolvedStyle;
  const unsigned char* cursor = reinterpret_cast<const unsigned char*>(text);
  while (*cursor) {
    uint32_t codepoint = utf8NextCodepoint(&cursor);
    if (codepoint == 0) break;
    if (shaping::isPositionToken(codepoint)) continue;  // modifies the next glyph; has no glyph of its own
    // Small caps draw lowercase letters with their uppercase glyphs.
    if (style & EpdFontFamily::SMALL_CAPS) codepoint = utf8SmallCapsUpper(codepoint);

    const uint32_t packed = (static_cast<uint32_t>(fontSlot) << SCAN_FONT_SHIFT) |
                            (static_cast<uint32_t>(resolvedStyle) << SCAN_STYLE_SHIFT) | codepoint;
    bool found = false;
    for (uint16_t i = 0; i < scanCodepointCount_; i++) {
      if (scratch_.codes()[i] == packed) {
        found = true;
        break;
      }
    }
    if (found) continue;

    if (scanCodepointCount_ >= MAX_SCAN_CODEPOINTS) {
      if (!scanOverflowWarned_) {
        LOG_DBG("FCM", "Scan codepoint cap (%u) reached; excess glyphs will load on demand",
                static_cast<unsigned>(MAX_SCAN_CODEPOINTS));
        scanOverflowWarned_ = true;
      }
      continue;
    }

    scratch_.codes()[scanCodepointCount_++] = packed;
    scanGroupCounts_[group]++;
  }
}

// --- PrewarmScope implementation ---

FontCacheManager::PrewarmScope::PrewarmScope(FontCacheManager& manager, const bool accumulate)
    : manager_(&manager), accumulate_(accumulate) {
  manager_->scratch_.beginScan();
  if (!accumulate_) {
    builtinFonts::enterPage();
    manager_->clearOtherCaches();
  }
  manager_->scanCodepointCount_ = 0;
  manager_->scanFontCount_ = 0;
  manager_->scanOverflowWarned_ = false;
  memset(manager_->scanGroupCounts_, 0, sizeof(manager_->scanGroupCounts_));
}

bool FontCacheManager::PrewarmScope::endScanAndPrewarm() {
  if (!active_ || !manager_->scratch_.scanning()) return true;
  manager_->scratch_.beginPrewarm();

  std::sort(manager_->scratch_.codes(), manager_->scratch_.codes() + manager_->scanCodepointCount_);

  uint16_t groupStarts[SCAN_GROUP_COUNT] = {};
  for (uint8_t group = 1; group < SCAN_GROUP_COUNT; group++) {
    groupStarts[group] = groupStarts[group - 1] + manager_->scanGroupCounts_[group - 1];
  }

  // Each packed entry provides four bytes, enough for one UTF-8 codepoint.
  // Encoding high groups first means a terminator can overwrite only a group
  // that has already been prewarmed; unread lower groups remain intact.
  bool ok = true;
  for (int group = SCAN_GROUP_COUNT - 1; group >= 0; group--) {
    const uint16_t groupCount = manager_->scanGroupCounts_[group];
    if (groupCount == 0) continue;

    const uint16_t groupStart = groupStarts[group];
    char* const utf8Text = reinterpret_cast<char*>(manager_->scratch_.codes() + groupStart);
    char* output = utf8Text;
    for (uint16_t i = 0; i < groupCount; i++) {
      const uint32_t codepoint = manager_->scratch_.codes()[groupStart + i] & SCAN_CODEPOINT_MASK;
      output = utf8AppendCodepoint(output, codepoint);
    }
    *output = '\0';

    const uint8_t fontSlot = static_cast<uint8_t>(group) / 4;
    const uint8_t style = static_cast<uint8_t>(group) & 0x03;
    // This group is the complete glyph set for one font/style in this render.
    const bool stepOk = manager_->prewarmCache(manager_->scanFontIds_[fontSlot], utf8Text, 1 << style, accumulate_);
    ok = ok && stepOk;
  }

  manager_->scanCodepointCount_ = 0;
  manager_->scanFontCount_ = 0;
  memset(manager_->scanGroupCounts_, 0, sizeof(manager_->scanGroupCounts_));
  manager_->scratch_.finish();
  InkFont::drawPending();
  return ok;
}

FontCacheManager::PrewarmScope::~PrewarmScope() {
  if (active_) {
    endScanAndPrewarm();  // no-op if already called
    if (!accumulate_) {
      builtinFonts::leavePage();
      manager_->clearOtherCaches();
    }
  }
}

FontCacheManager::PrewarmScope::PrewarmScope(PrewarmScope&& other) noexcept
    : manager_(other.manager_), active_(other.active_), accumulate_(other.accumulate_) {
  other.active_ = false;
}

FontCacheManager::PrewarmScope FontCacheManager::createPrewarmScope(const bool accumulate) {
  return PrewarmScope(*this, accumulate);
}
