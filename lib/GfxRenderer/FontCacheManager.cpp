#include "FontCacheManager.h"

#include <ComplexShaper.h>
#include <FontDecompressor.h>
#include <Logging.h>
#include <SdCardFont.h>
#include <ShapingTokens.h>
#include <TtfEpdFont.h>
#include <Utf8.h>

#include <algorithm>
#include <cstring>
#include <string>

namespace {

char* appendUtf8Codepoint(char* output, const uint32_t codepoint) {
  if (codepoint < 0x80) {
    *output++ = static_cast<char>(codepoint);
  } else if (codepoint < 0x800) {
    *output++ = static_cast<char>(0xC0 | (codepoint >> 6));
    *output++ = static_cast<char>(0x80 | (codepoint & 0x3F));
  } else if (codepoint < 0x10000) {
    *output++ = static_cast<char>(0xE0 | (codepoint >> 12));
    *output++ = static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F));
    *output++ = static_cast<char>(0x80 | (codepoint & 0x3F));
  } else {
    *output++ = static_cast<char>(0xF0 | (codepoint >> 18));
    *output++ = static_cast<char>(0x80 | ((codepoint >> 12) & 0x3F));
    *output++ = static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F));
    *output++ = static_cast<char>(0x80 | (codepoint & 0x3F));
  }
  return output;
}

}  // namespace

FontCacheManager::FontCacheManager(const std::map<int, EpdFontFamily>& fontMap,
                                   const std::map<int, SdCardFont*>& sdCardFonts,
                                   const std::map<int, TtfEpdFont*>& ttfFonts)
    : fontMap_(fontMap), sdCardFonts_(sdCardFonts), ttfFonts_(ttfFonts) {}

void FontCacheManager::setFontDecompressor(FontDecompressor* d) { fontDecompressor_ = d; }

// The companion fallback font is held apart from sdCardFonts_ (it is not a reader font id), so every
// release has to reach it separately -- it is what the cover grid loads for CJK titles, and left
// resident it splits the heap the reader's chapter build needs.
SdCardFont* FontCacheManager::unregisteredFallback() const {
  if (!fallbackSdFont_) return nullptr;
  for (const auto& [id, font] : sdCardFonts_) {
    if (font == fallbackSdFont_) return nullptr;
  }
  return fallbackSdFont_;
}

void FontCacheManager::clearCache() {
  if (fontDecompressor_) fontDecompressor_->clearCache();
  for (auto& [id, font] : sdCardFonts_) {
    font->clearCache();
  }
  if (auto* fallback = unregisteredFallback()) fallback->clearCache();
#if CROSSPOINT_VECTOR_FONTS
  for (auto& [id, font] : ttfFonts_) {
    if (font) font->clearCache();
  }
#endif
}

void FontCacheManager::releaseRenderMemory() {
  if (fontDecompressor_) {
    fontDecompressor_->clearCache();
    fontDecompressor_->freeGlyphSlab();
  }
  for (auto& [id, font] : sdCardFonts_) {
    font->releaseRenderCaches();
  }
  if (auto* fallback = unregisteredFallback()) fallback->releaseRenderCaches();
#if CROSSPOINT_VECTOR_FONTS
  for (auto& [id, font] : ttfFonts_) {
    if (font) font->clearCache();
  }
#endif
}

void FontCacheManager::releaseAllFontMemory() {
  if (releaseCb_) releaseCb_(releaseCtx_);
  clearCache();
  // The emergency path also surrenders the persistent advance tables (up to ~6KB per active
  // style per font since the 1536-entry cap): they are pure measurement caches that rebuild
  // from SD on the next ensureSdCardFontReady, and on the tight X3 heap their residency is
  // exactly the margin the caller is trying to reclaim. Rendering itself never needs them.
  for (auto& [id, font] : sdCardFonts_) {
    font->clearPersistentCache();
  }
  if (auto* fallback = unregisteredFallback()) fallback->clearPersistentCache();
  // Shaping state is shared by every font (faces, run cache, glyph buffer).
  ComplexShaper::releaseAll();
#if CROSSPOINT_VECTOR_FONTS
  // TTF faces too: byte arenas, glyph tables and the lazy bold/italic FreeType faces all
  // rebuild on demand, so the emergency path surrenders them like the .cpfont caches.
  for (auto& [id, font] : ttfFonts_) {
    if (font) font->releaseResidentCaches();
  }
#endif
  if (fontDecompressor_) fontDecompressor_->freeGlyphSlab();
}

namespace {
void appendUtf8(std::string& out, const uint32_t cp) {
  if (cp < 0x80) {
    out.push_back(static_cast<char>(cp));
  } else if (cp < 0x800) {
    out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else if (cp < 0x10000) {
    out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else {
    out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  }
}
}  // namespace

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

  // SD card font prewarm path: prewarm all requested styles in one call
  auto it = sdCardFonts_.find(fontId);
  if (it != sdCardFonts_.end()) {
    int missed = it->second->prewarm(utf8Text, styleMask, /*metadataOnly=*/false, /*loadKernLig=*/true, accumulate);
    if (missed > 0) {
      LOG_DBG("FCM", "prewarmCache(SD): %d glyph(s) not found (styleMask=0x%02X)", missed, styleMask);
      // Warm the companion with exactly the codepoints this font lacks (a CJK-only reader
      // font showing Latin text, or vice versa) -- otherwise every one of them is loaded
      // through the on-demand SD miss handler again on EVERY page render.
      if (fallbackSdFont_ && fallbackSdFont_ != it->second) {
        std::string missing;
        const auto* p = reinterpret_cast<const unsigned char*>(utf8Text);
        uint32_t cp;
        while ((cp = utf8NextCodepoint(&p)) != 0) {
          if (!it->second->coversCodepoint(cp)) appendUtf8(missing, cp);
        }
        if (!missing.empty()) fallbackSdFont_->prewarm(missing.c_str(), styleMask);
      }
    }
    return true;
  }

  // Standard compressed font prewarm path: loop over all requested styles
  if (!fontDecompressor_ || fontMap_.count(fontId) == 0) return true;

  const auto& family = fontMap_.at(fontId);
  for (uint8_t i = 0; i < 4; i++) {
    if (!(styleMask & (1 << i))) continue;
    auto style = static_cast<EpdFontFamily::Style>(i);
    const EpdFontData* data = family.getData(style);
    if (data && data->groups) {
      int missed = fontDecompressor_->prewarmCache(data, utf8Text);
      if (missed > 0) {
        LOG_DBG("FCM", "prewarmCache: %d glyph(s) not cached for style %d", missed, i);
      }
    }
    if (family.getFallback()) {
      const EpdFontData* fbData = family.getFallback()->getData(style);
      if (fbData && fbData != data && fbData->groups) {
        fontDecompressor_->prewarmCache(fbData, utf8Text);
      }
    }
  }

  // Codepoints no built-in font in the chain covers (e.g. every kanji when the reader font is
  // built-in and the JP companion provides the glyphs): warm the companion SD font once here
  // instead of per-glyph on-demand loads on every page render.
  if (fallbackSdFont_) {
    std::string missing;
    const auto* p = reinterpret_cast<const unsigned char*>(utf8Text);
    uint32_t cp;
    EpdGlyph scratch;
    while ((cp = utf8NextCodepoint(&p)) != 0) {
      if (!family.getGlyphResident(cp, scratch)) appendUtf8(missing, cp);
    }
    if (!missing.empty()) fallbackSdFont_->prewarm(missing.c_str(), styleMask);
  }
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

void FontCacheManager::resetStats() {
  if (fontDecompressor_) fontDecompressor_->resetStats();
  for (auto& [id, font] : sdCardFonts_) {
    font->resetStats();
  }
}

bool FontCacheManager::isScanning() const { return scanMode_ == ScanMode::Scanning; }

uint8_t FontCacheManager::resolveScanStyle(int fontId, EpdFontFamily::Style style) const {
  const uint8_t baseStyle = static_cast<uint8_t>(style) & 0x03;

  const auto sdFont = sdCardFonts_.find(fontId);
  if (sdFont != sdCardFonts_.end()) return sdFont->second->resolveStyle(baseStyle);

  const auto font = fontMap_.find(fontId);
  if (font == fontMap_.end()) return baseStyle;

  const EpdFontData* resolvedData = font->second.getData(static_cast<EpdFontFamily::Style>(baseStyle));
  for (uint8_t candidate = 0; candidate < 4; candidate++) {
    if (font->second.getData(static_cast<EpdFontFamily::Style>(candidate)) == resolvedData) return candidate;
  }
  return baseStyle;
}

void FontCacheManager::recordText(const char* text, int fontId, EpdFontFamily::Style style) {
  if (!text || *text == '\0') return;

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
    const uint32_t codepoint = utf8NextCodepoint(&cursor);
    if (codepoint == 0) break;
    if (shaping::isPositionToken(codepoint)) continue;  // modifies the next glyph; has no glyph of its own

    const uint32_t packed = (static_cast<uint32_t>(fontSlot) << SCAN_FONT_SHIFT) |
                            (static_cast<uint32_t>(resolvedStyle) << SCAN_STYLE_SHIFT) | codepoint;
    bool found = false;
    for (uint16_t i = 0; i < scanCodepointCount_; i++) {
      if (scanCodepoints_[i] == packed) {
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

    scanCodepoints_[scanCodepointCount_++] = packed;
    scanGroupCounts_[group]++;
  }
}

// --- PrewarmScope implementation ---

FontCacheManager::PrewarmScope::PrewarmScope(FontCacheManager& manager, const bool accumulate)
    : manager_(&manager), accumulate_(accumulate) {
  manager_->scanMode_ = ScanMode::Scanning;
  if (!accumulate_) {
    manager_->clearCache();
    manager_->resetStats();
  }
  manager_->scanCodepointCount_ = 0;
  manager_->scanFontCount_ = 0;
  manager_->scanOverflowWarned_ = false;
  memset(manager_->scanGroupCounts_, 0, sizeof(manager_->scanGroupCounts_));
}

bool FontCacheManager::PrewarmScope::endScanAndPrewarm() {
  manager_->scanMode_ = ScanMode::None;
  if (manager_->scanCodepointCount_ == 0) return true;

  std::sort(manager_->scanCodepoints_, manager_->scanCodepoints_ + manager_->scanCodepointCount_);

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
    char* const utf8Text = reinterpret_cast<char*>(manager_->scanCodepoints_ + groupStart);
    char* output = utf8Text;
    for (uint16_t i = 0; i < groupCount; i++) {
      const uint32_t codepoint = manager_->scanCodepoints_[groupStart + i] & SCAN_CODEPOINT_MASK;
      output = appendUtf8Codepoint(output, codepoint);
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
  return ok;
}

FontCacheManager::PrewarmScope::~PrewarmScope() {
  if (active_) {
    endScanAndPrewarm();  // no-op if already called
    if (!accumulate_) manager_->clearCache();
  }
}

FontCacheManager::PrewarmScope::PrewarmScope(PrewarmScope&& other) noexcept
    : manager_(other.manager_), active_(other.active_), accumulate_(other.accumulate_) {
  other.active_ = false;
}

FontCacheManager::PrewarmScope FontCacheManager::createPrewarmScope(const bool accumulate) {
  return PrewarmScope(*this, accumulate);
}
