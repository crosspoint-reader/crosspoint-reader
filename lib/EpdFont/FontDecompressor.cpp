#include "FontDecompressor.h"

#include <Arduino.h>
#include <FontAlloc.h>  // PSRAM-preferring font allocator (fiFontMalloc/Free)
#include <Logging.h>
#include <Utf8.h>

#include <cstdlib>
#include <cstring>

// Decompressed-glyph page slots and the hot-group buffers are placed in PSRAM
// when the board has it (fiFontMalloc), falling back to the internal heap
// otherwise — so the built-in compressed fonts get the same lift as the SD and
// vector paths. fiFontFree releases either region.

FontDecompressor::~FontDecompressor() { deinit(); }

bool FontDecompressor::init() {
  clearCache();
  return true;
}

void FontDecompressor::deinit() { freeGlyphSlab(); }

void FontDecompressor::clearCache() {
  freePageBuffer();
  freeHotGroup();
}

void FontDecompressor::freeGlyphSlab() {
  clearCache();
  free(slabBuf);
  free(slabEntries);
  slabBuf = nullptr;
  slabEntries = nullptr;
  slabEntryCount = 0;
  slabUsed = 0;
}

const uint8_t* FontDecompressor::slabLookup(const EpdFontData* fontData, const uint32_t glyphIndex) const {
  if (!slabBuf) return nullptr;
  for (uint16_t i = 0; i < slabEntryCount; i++) {
    if (slabEntries[i].fontData == fontData && slabEntries[i].glyphIndex == glyphIndex) {
      return &slabBuf[slabEntries[i].offset];
    }
  }
  return nullptr;
}

void FontDecompressor::setSlabEnabled(const bool enabled) {
  slabEnabled_ = enabled;
  if (enabled || !slabBuf) return;
  // Free the slab itself only -- NOT via freeGlyphSlab(), which also clearCache()s the page
  // buffers and hot group a render in flight may be drawing from.
  free(slabBuf);
  free(slabEntries);
  slabBuf = nullptr;
  slabEntries = nullptr;
  slabEntryCount = 0;
  slabUsed = 0;
}

const uint8_t* FontDecompressor::slabInsert(const EpdFontData* fontData, const uint32_t glyphIndex, const uint8_t* data,
                                            const uint32_t len) {
  if (!slabEnabled_) return nullptr;
  if (len == 0 || len > SLAB_BYTES) return nullptr;
  if (!slabBuf) {
    // Lazy allocation: the slab only costs RAM once non-prewarmed compressed-font glyphs are
    // actually drawn (i.e. non-Latin text outside a prewarm). malloc, not new: this class
    // already manages raw buffers with explicit free(), and a failed allocation here must
    // degrade (no caching) rather than abort.
    slabBuf = static_cast<uint8_t*>(malloc(SLAB_BYTES));
    slabEntries = static_cast<SlabEntry*>(malloc(sizeof(SlabEntry) * SLAB_MAX_ENTRIES));
    if (!slabBuf || !slabEntries) {
      free(slabBuf);
      free(slabEntries);
      slabBuf = nullptr;
      slabEntries = nullptr;
      return nullptr;
    }
    slabEntryCount = 0;
    slabUsed = 0;
  }
  if (slabUsed + len > SLAB_BYTES || slabEntryCount >= SLAB_MAX_ENTRIES) {
    // Generational reset: drop everything and refill with the current working set. Simpler and
    // fragmentation-free compared to per-entry eviction inside a bump-allocated slab.
    slabEntryCount = 0;
    slabUsed = 0;
  }
  memcpy(&slabBuf[slabUsed], data, len);
  slabEntries[slabEntryCount] = {fontData, glyphIndex, slabUsed};
  slabEntryCount++;
  slabUsed += len;
  return &slabBuf[slabUsed - len];
}

void FontDecompressor::freePageBuffer() {
  for (uint8_t s = 0; s < pageSlotCount; s++) {
    fiFontFree(pageSlots[s].buffer);
    fiFontFree(pageSlots[s].glyphs);
    pageSlots[s] = {};
  }
  pageSlotCount = 0;
}

void FontDecompressor::freeHotGroup() {
  fiFontFree(hotGroup);
  hotGroup = nullptr;
  hotGroupCapacity = 0;
  hotGroupFont = nullptr;
  hotGroupIndex = UINT16_MAX;
  hotGroupValidBytes = 0;
  fiFontFree(hotGlyphBuf);
  hotGlyphBuf = nullptr;
  hotGlyphBufCapacity = 0;
  // The release itself is the biggest heap improvement there is; never let a stale latch
  // suppress the first retry after it.
  hotGroupFailNeeded = 0;
  hotGroupFailMaxAlloc = 0;
}

bool FontDecompressor::ensureCapacity(uint8_t*& buf, uint32_t& capacity, uint32_t needed) {
  if (capacity >= needed) return true;
  // Grow-only, free-then-malloc: every caller fully rewrites the buffer after a grow, so the
  // old contents are dead -- freeing first gives the allocator its best shot on a tight heap.
  fiFontFree(buf);
  buf = static_cast<uint8_t*>(fiFontMalloc(needed));  // owned by FontDecompressor, freed in freeHotGroup()
  capacity = buf ? needed : 0;
  return buf != nullptr;
}

uint16_t FontDecompressor::getGroupIndex(const EpdFontData* fontData, uint32_t glyphIndex) {
  // O(1) path for frequency-grouped fonts with glyphToGroup mapping
  if (fontData->glyphToGroup != nullptr) {
    return fontData->glyphToGroup[glyphIndex];
  }

  // Contiguous-group fonts: linear scan
  for (uint16_t i = 0; i < fontData->groupCount; i++) {
    uint32_t first = fontData->groups[i].firstGlyphIndex;
    if (glyphIndex >= first && glyphIndex < first + fontData->groups[i].glyphCount) {
      return i;
    }
  }
  return fontData->groupCount;  // sentinel = not found
}

bool FontDecompressor::decompressGroup(const EpdFontData* fontData, uint16_t groupIndex, uint8_t* outBuf,
                                       uint32_t outSize) {
  const EpdFontGroup& group = fontData->groups[groupIndex];

  const uint32_t tDecomp = millis();
  inflateReader.init(false);
  inflateReader.setSource(&fontData->bitmap[group.compressedOffset], group.compressedSize);
  if (!inflateReader.read(outBuf, outSize)) {
    stats.decompressTimeMs += millis() - tDecomp;
    LOG_ERR("FDC", "Decompression failed for group %u", groupIndex);
    return false;
  }
  stats.decompressTimeMs += millis() - tDecomp;
  return true;
}

// --- Byte-aligned helpers ---

uint32_t FontDecompressor::getAlignedOffset(const EpdFontData* fontData, uint16_t groupIndex, uint32_t glyphIndex) {
  uint32_t offset = 0;

  EpdGlyph scratch;
  auto accumGlyph = [&](const EpdGlyph& g) {
    if (g.width > 0 && g.height > 0) {
      offset += ((g.width + 3) / 4) * g.height;
    }
  };

  if (fontData->glyphToGroup) {
    // Frequency-grouped: scan glyphs before glyphIndex that belong to this group
    for (uint32_t i = 0; i < glyphIndex; i++) {
      if (fontData->glyphToGroup[i] == groupIndex) {
        accumGlyph(fontData->glyphAt(i, scratch));
      }
    }
  } else {
    // Contiguous-group: sum aligned sizes of preceding glyphs in the group
    const EpdFontGroup& group = fontData->groups[groupIndex];
    for (uint32_t i = group.firstGlyphIndex; i < glyphIndex; i++) {
      accumGlyph(fontData->glyphAt(i, scratch));
    }
  }

  return offset;
}

void FontDecompressor::compactSingleGlyph(const uint8_t* alignedSrc, uint8_t* packedDst, uint8_t width,
                                          uint8_t height) {
  if (width == 0 || height == 0) return;
  const uint32_t rowStride = (width + 3) / 4;
  if (width % 4 == 0) {
    memcpy(packedDst, alignedSrc, rowStride * height);
    return;
  }
  uint8_t outByte = 0, outBits = 0;
  uint32_t writeIdx = 0;
  for (uint8_t y = 0; y < height; y++) {
    for (uint8_t x = 0; x < width; x++) {
      outByte = (outByte << 2) | ((alignedSrc[y * rowStride + x / 4] >> ((3 - (x % 4)) * 2)) & 0x3);
      outBits += 2;
      if (outBits == 8) {
        packedDst[writeIdx++] = outByte;
        outByte = 0;
        outBits = 0;
      }
    }
  }
  if (outBits > 0) packedDst[writeIdx] = outByte << (8 - outBits);
}

// --- getBitmap: page buffer → hot group → decompress ---

const uint8_t* FontDecompressor::getBitmap(const EpdFontData* fontData, const EpdGlyph* glyph, uint32_t glyphIndex) {
  const uint32_t tStart = micros();
  stats.getBitmapCalls++;

  if (!fontData->groups || fontData->groupCount == 0) {
    stats.getBitmapTimeUs += micros() - tStart;
    return &fontData->bitmap[glyph->dataOffset];
  }
  // An empty glyph (a space) has nothing to draw; do not inflate a group for it.
  if (glyph->dataLength == 0) {
    stats.getBitmapTimeUs += micros() - tStart;
    return nullptr;
  }

  // Check page buffer slots (populated by prewarmCache — one slot per font style)
  for (uint8_t s = 0; s < pageSlotCount; s++) {
    const auto& slot = pageSlots[s];
    if (slot.fontData != fontData || slot.glyphCount == 0) continue;

    int left = 0, right = slot.glyphCount - 1;
    while (left <= right) {
      int mid = left + (right - left) / 2;
      if (slot.glyphs[mid].glyphIndex == glyphIndex) {
        if (slot.glyphs[mid].bufferOffset != UINT32_MAX) {
          stats.cacheHits++;
          stats.getBitmapTimeUs += micros() - tStart;
          return &slot.buffer[slot.glyphs[mid].bufferOffset];
        }
        break;  // Not extracted during prewarm; fall through to hot-group path
      }
      if (slot.glyphs[mid].glyphIndex < glyphIndex)
        left = mid + 1;
      else
        right = mid - 1;
    }
    break;  // Found the right slot but glyph wasn't in it; don't check other slots
  }

  // Persistent slab: glyphs drawn on a previous render without a prewarm (non-Latin UI labels).
  if (const uint8_t* cached = slabLookup(fontData, glyphIndex)) {
    stats.cacheHits++;
    stats.getBitmapTimeUs += micros() - tStart;
    return cached;
  }

  // Fallback: hot group slot
  uint16_t groupIndex = getGroupIndex(fontData, glyphIndex);
  if (groupIndex >= fontData->groupCount) {
    LOG_ERR("FDC", "Glyph %u not found in any group", glyphIndex);
    stats.getBitmapTimeUs += micros() - tStart;
    return nullptr;
  }

  // The group is inflated sequentially, so a glyph's data is complete once the inflate has written
  // past the end of that glyph. Everything the caller needs therefore sits in the first
  // `neededBytes`, which lets a heap too small for a whole 16KB group still serve a glyph near its
  // start -- the difference between a dictionary entry that renders and one with holes in it.
  // 2-bit groups pad each row to a byte; 1-bit groups hold the packed glyphs at their dataOffset.
  uint32_t alignedOff = glyph->dataOffset;
  uint32_t glyphAlignedBytes = glyph->dataLength;
  if (fontData->is2Bit) {
    alignedOff = getAlignedOffset(fontData, groupIndex, glyphIndex);
    glyphAlignedBytes = (glyph->width > 0 && glyph->height > 0) ? ((glyph->width + 3) / 4) * glyph->height : 0;
  }
  const uint32_t neededBytes = alignedOff + glyphAlignedBytes;

  // Check if hot group already has this glyph's data decompressed — if not, decompress it
  if (!(hotGroup != nullptr && hotGroupFont == fontData && hotGroupIndex == groupIndex &&
        neededBytes <= hotGroupValidBytes)) {
    stats.cacheMisses++;
    const EpdFontGroup& group = fontData->groups[groupIndex];

    // Skip an allocation that already failed on a heap no larger than this one. Checked BEFORE
    // ensureCapacity, which frees the existing buffer first: without the latch a doomed retry also
    // destroys a hot group that later glyphs would have hit, turning one shortage into a cascade.
    // Keyed on what this glyph actually needs, so a glyph served by a short read is still tried.
    if (hotGroupFailNeeded != 0 && neededBytes >= hotGroupFailNeeded && ESP.getMaxAllocHeap() <= hotGroupFailMaxAlloc) {
      starvedGlyphs++;
      stats.getBitmapTimeUs += micros() - tStart;
      return nullptr;
    }

    // ensureCapacity may free the buffer, so the cached-group identity dies with it either way.
    hotGroupFont = nullptr;
    hotGroupIndex = UINT16_MAX;
    hotGroupValidBytes = 0;
    uint32_t wantBytes = group.uncompressedSize;
    if (!ensureCapacity(hotGroup, hotGroupCapacity, wantBytes)) {
      // Last resort before dropping the glyph. The persistent glyph slab is SLAB_BYTES of pure
      // cache -- a repeat-render accelerator for stray fallback glyphs -- and nothing in drawing
      // THIS glyph needs it, so handing it back usually clears room for the group. Dropping the
      // glyph instead punches a hole in the rendered text (a dictionary entry that looks
      // half-loaded), and the back-off latch below then keeps every later glyph of the same group
      // out as well, so one shortage costs a whole run of characters. Freed directly rather than
      // via freeGlyphSlab(), which also clears the page buffers this render is drawing from.
      if (slabBuf) {
        free(slabBuf);
        free(slabEntries);
        slabBuf = nullptr;
        slabEntries = nullptr;
        slabEntryCount = 0;
        slabUsed = 0;
        LOG_INF("FDC", "Released glyph slab to fit hot group %u (maxAlloc=%u)", groupIndex, ESP.getMaxAllocHeap());
      }
      if (!ensureCapacity(hotGroup, hotGroupCapacity, wantBytes)) {
        // Short read: inflate only as far as this glyph. Costs a re-inflate for any later glyph
        // that sits past the mark, which beats dropping the character outright.
        //
        // neededBytes > 0 is load-bearing: a zero-ink glyph (a space) needs nothing, ensureCapacity
        // treats a zero request as already satisfied and leaves the buffer null, and uzlib's
        // do/while writes its first byte before testing dest against dest_limit -- a store to
        // address 0 (device: Store access fault in tinf_inflate_uncompressed_block).
        if (neededBytes > 0 && neededBytes < wantBytes && ensureCapacity(hotGroup, hotGroupCapacity, neededBytes)) {
          // Only what this glyph needs. Inflating up to hotGroupCapacity was tried, to cache
          // neighbouring glyphs and cut reallocation churn, and reverted: it holds a much larger
          // buffer for the rest of the render, and during a vertical build that competes with the
          // layout for the same heap.
          wantBytes = neededBytes;
        } else {
          // 0 means "no latch", so a zero-ink glyph records the full group instead of disabling
          // the back-off for every glyph that follows it.
          hotGroupFailNeeded = neededBytes > 0 ? neededBytes : group.uncompressedSize;
          hotGroupFailMaxAlloc = ESP.getMaxAllocHeap();
          starvedGlyphs++;
          LOG_ERR("FDC", "Failed to allocate %u bytes for hot group %u (backing off until heap > %u)",
                  hotGroupFailNeeded, groupIndex, hotGroupFailMaxAlloc);
          stats.getBitmapTimeUs += micros() - tStart;
          return nullptr;
        }
      }
    }
    hotGroupFailNeeded = 0;  // a success proves the heap recovered

    if (!decompressGroup(fontData, groupIndex, hotGroup, wantBytes)) {
      free(hotGroup);
      hotGroup = nullptr;
      hotGroupCapacity = 0;
      hotGroupFont = nullptr;
      hotGroupIndex = UINT16_MAX;
      stats.getBitmapTimeUs += micros() - tStart;
      return nullptr;
    }

    hotGroupFont = fontData;
    hotGroupIndex = groupIndex;
    hotGroupValidBytes = wantBytes;
    stats.hotGroupBytes = wantBytes;
  } else {
    stats.cacheHits++;
  }

  // Compact just the requested glyph from byte-aligned data into scratch buffer
  if (fontData->is2Bit && !ensureCapacity(hotGlyphBuf, hotGlyphBufCapacity, glyph->dataLength)) {
    LOG_ERR("FDC", "Failed to allocate %u bytes for glyph scratch", (unsigned)glyph->dataLength);
    stats.getBitmapTimeUs += micros() - tStart;
    return nullptr;
  }

  // Re-checked here, not just at the cache test above: the font caches are released from other
  // tasks (their callers take the render lock for exactly this reason), so the buffer this glyph
  // was resolved against can be gone by now -- a null hotGroup then made alignedOff itself the
  // address read (device: Load access fault at 0x3cf7). A dropped glyph beats a panic.
  if (hotGroup == nullptr || alignedOff + glyphAlignedBytes > hotGroupValidBytes) {
    LOG_ERR("FDC", "Hot group unusable for glyph %u (need %u of %u bytes); dropping", (unsigned)glyphIndex,
            (unsigned)(alignedOff + glyphAlignedBytes), hotGroupValidBytes);
    stats.getBitmapTimeUs += micros() - tStart;
    return nullptr;
  }

  // 1-bit groups already contain packed glyphs; no compaction scratch is needed.
  if (!fontData->is2Bit) {
    stats.getBitmapTimeUs += micros() - tStart;
    return &hotGroup[alignedOff];
  }

  compactSingleGlyph(&hotGroup[alignedOff], hotGlyphBuf, glyph->width, glyph->height);
  stats.getBitmapTimeUs += micros() - tStart;
  // Remember the compacted glyph so the NEXT render of this label costs a RAM lookup instead of
  // a group decompression. Falls back to the scratch buffer if the slab can't take it.
  if (const uint8_t* cached = slabInsert(fontData, glyphIndex, hotGlyphBuf, glyph->dataLength)) {
    return cached;
  }
  return hotGlyphBuf;
}

// --- Prewarm: pre-decompress glyph bitmaps for a page of text ---

int32_t FontDecompressor::findGlyphIndex(const EpdFontData* fontData, uint32_t codepoint) {
  return epdGlyphIndex(fontData, codepoint);
}

int FontDecompressor::prewarmCache(const EpdFontData* fontData, const char* utf8Text) {
  if (!fontData || !fontData->groups || !utf8Text) return 0;
  // Packed UI fonts use the bounded hot group, preserving page slots for reader styles.
  if (!fontData->is2Bit) return 0;

  // One slot per font, enforced here: getBitmap() consults only the FIRST slot whose fontData
  // matches and stops there ("don't check other slots"), so a second slot for the same font is
  // never read -- its decompressed glyphs are dead memory, and it costs a slot that a DIFFERENT
  // font then cannot have. That is the whole failure mode this guard removes: measured on device,
  // one screen claimed six slots for four distinct fonts (a font reached through two ids, plus a
  // fallback family shared by two others) and the last two fonts were refused.
  //
  // Returning here leaves any glyph this call needed but the existing slot lacks to the
  // hot-group path -- exactly where a second slot would have left it anyway, since it could
  // never be read.
  for (uint8_t i = 0; i < pageSlotCount; i++) {
    if (pageSlots[i].fontData == fontData && pageSlots[i].glyphCount > 0) return 0;
  }

  // Allocate the next available slot (caller must call freePageBuffer/clearCache to reset)
  if (pageSlotCount >= MAX_PAGE_SLOTS) {
    LOG_ERR("FDC", "All %u page buffer slots full, cannot prewarm fontData=%p", MAX_PAGE_SLOTS, (void*)fontData);
    return -1;
  }
  PageSlot& slot = pageSlots[pageSlotCount];

  // Step 1: Collect unique glyph indices needed for this page
  uint32_t neededGlyphs[MAX_PAGE_GLYPHS];
  uint16_t glyphCount = 0;
  bool glyphCapWarned = false;

  const unsigned char* p = reinterpret_cast<const unsigned char*>(utf8Text);
  while (*p) {
    uint32_t cp = utf8NextCodepoint(&p);
    if (cp == 0) break;

    int32_t glyphIdx = findGlyphIndex(fontData, cp);
    if (glyphIdx < 0) continue;

    // Already in the persistent slab from an earlier render -- getBitmap() serves it from RAM,
    // so don't spend a group decompression (or a page-slot byte) on it. When a screen's whole
    // text is slab-cached, the prewarm becomes a no-op and repeat renders cost nothing.
    if (slabLookup(fontData, static_cast<uint32_t>(glyphIdx)) != nullptr) continue;

    // Deduplicate
    bool found = false;
    for (uint16_t i = 0; i < glyphCount; i++) {
      if (neededGlyphs[i] == static_cast<uint32_t>(glyphIdx)) {
        found = true;
        break;
      }
    }
    if (!found) {
      if (glyphCount < MAX_PAGE_GLYPHS) {
        neededGlyphs[glyphCount++] = static_cast<uint32_t>(glyphIdx);
      } else if (!glyphCapWarned) {
        LOG_DBG("FDC", "Glyph cap (%u) reached during prewarm; excess glyphs will use hot-group fallback",
                MAX_PAGE_GLYPHS);
        glyphCapWarned = true;
      }
    }
  }

  // Add ligature output glyphs: if both input codepoints of a ligature pair are
  // in the needed set, the output glyph will be queried during rendering.
  if (fontData->ligaturePairs && fontData->ligaturePairCount > 0) {
    for (uint32_t li = 0; li < fontData->ligaturePairCount && glyphCount < MAX_PAGE_GLYPHS; li++) {
      uint32_t leftCp = fontData->ligaturePairs[li].pair >> 16;
      uint32_t rightCp = fontData->ligaturePairs[li].pair & 0xFFFF;

      int32_t leftIdx = findGlyphIndex(fontData, leftCp);
      int32_t rightIdx = findGlyphIndex(fontData, rightCp);
      if (leftIdx < 0 || rightIdx < 0) continue;

      // Check if both inputs are in neededGlyphs
      bool hasLeft = false, hasRight = false;
      for (uint16_t i = 0; i < glyphCount; i++) {
        if (neededGlyphs[i] == static_cast<uint32_t>(leftIdx)) hasLeft = true;
        if (neededGlyphs[i] == static_cast<uint32_t>(rightIdx)) hasRight = true;
        if (hasLeft && hasRight) break;
      }
      if (!hasLeft || !hasRight) continue;

      int32_t outIdx = findGlyphIndex(fontData, fontData->ligaturePairs[li].ligatureCp);
      if (outIdx < 0) continue;

      // Deduplicate
      bool found = false;
      for (uint16_t i = 0; i < glyphCount; i++) {
        if (neededGlyphs[i] == static_cast<uint32_t>(outIdx)) {
          found = true;
          break;
        }
      }
      if (!found) {
        neededGlyphs[glyphCount++] = static_cast<uint32_t>(outIdx);
      }
    }
  }

  if (glyphCount == 0) return 0;

  // Step 2: Compute total buffer size and collect unique groups
  EpdGlyph scratch;
  uint32_t totalBytes = 0;
  uint16_t neededGroups[128];
  uint8_t groupCount = 0;
  bool groupCapWarned = false;

  for (uint16_t i = 0; i < glyphCount; i++) {
    totalBytes += fontData->glyphAt(neededGlyphs[i], scratch).dataLength;
    uint16_t gi = getGroupIndex(fontData, neededGlyphs[i]);
    bool found = false;
    for (uint8_t j = 0; j < groupCount; j++) {
      if (neededGroups[j] == gi) {
        found = true;
        break;
      }
    }
    if (!found) {
      if (groupCount < 128) {
        neededGroups[groupCount++] = gi;
      } else if (!groupCapWarned) {
        LOG_DBG("FDC", "Group cap (128) reached during prewarm; some groups will use hot-group fallback");
        groupCapWarned = true;
      }
    }
  }

  stats.uniqueGroupsAccessed = groupCount;

  // Every needed glyph carries an empty bitmap -- a page of nothing but spaces is the ordinary
  // case. There is nothing to extract, and malloc(0) returns nullptr here, so the check below
  // reported a heap failure that never happened and told the caller the glyph could not be
  // loaded (device log: "Failed to allocate page buffer (0 bytes, 1 glyphs)" on a healthy heap).
  if (totalBytes == 0) return 0;

  // Step 3: Allocate page buffer and lookup table for this slot
  slot.buffer = static_cast<uint8_t*>(fiFontMalloc(totalBytes));
  slot.glyphs = static_cast<PageGlyphEntry*>(fiFontMalloc(glyphCount * sizeof(PageGlyphEntry)));
  if (!slot.buffer || !slot.glyphs) {
    LOG_ERR("FDC", "Failed to allocate page buffer (%u bytes, %u glyphs)", totalBytes, glyphCount);
    fiFontFree(slot.buffer);
    fiFontFree(slot.glyphs);
    slot = {};
    return glyphCount;
  }
  stats.pageBufferBytes += totalBytes;
  stats.pageGlyphsBytes += glyphCount * sizeof(PageGlyphEntry);

  slot.fontData = fontData;
  slot.glyphCount = glyphCount;
  pageSlotCount++;

  // Initialize lookup entries (bufferOffset = UINT32_MAX means not yet extracted)
  for (uint16_t i = 0; i < glyphCount; i++) {
    slot.glyphs[i] = {neededGlyphs[i], UINT32_MAX, 0};
  }

  // Sort by glyphIndex for binary search in getBitmap()
  for (uint16_t i = 1; i < glyphCount; i++) {
    PageGlyphEntry key = slot.glyphs[i];
    int j = i - 1;
    while (j >= 0 && slot.glyphs[j].glyphIndex > key.glyphIndex) {
      slot.glyphs[j + 1] = slot.glyphs[j];
      j--;
    }
    slot.glyphs[j + 1] = key;
  }

  // Step 3b: Pre-scan to compute each needed glyph's byte-aligned offset within its group.
  // This avoids recomputing aligned offsets per group during extraction in step 4.
  uint32_t groupAlignedTracker[128] = {};  // running byte-aligned offset for each needed group

  if (fontData->glyphToGroup) {
    // Frequency-grouped: single O(totalGlyphs) pass through glyphToGroup
    const auto& lastInterval = fontData->intervals[fontData->intervalCount - 1];
    const uint32_t totalGlyphs = lastInterval.offset + (lastInterval.last - lastInterval.first + 1);

    for (uint32_t i = 0; i < totalGlyphs; i++) {
      const uint16_t gi = fontData->glyphToGroup[i];
      // Find this glyph's group position in neededGroups
      uint8_t gpPos = groupCount;
      for (uint8_t j = 0; j < groupCount; j++) {
        if (neededGroups[j] == gi) {
          gpPos = j;
          break;
        }
      }
      if (gpPos == groupCount) continue;  // not a needed group

      const EpdGlyph& glyph = fontData->glyphAt(i, scratch);

      // Binary search in sorted slot.glyphs to find if glyph i is needed
      int left = 0, right = (int)slot.glyphCount - 1;
      while (left <= right) {
        const int mid = left + (right - left) / 2;
        if (slot.glyphs[mid].glyphIndex == i) {
          slot.glyphs[mid].alignedOffset = groupAlignedTracker[gpPos];
          break;
        }
        if (slot.glyphs[mid].glyphIndex < i)
          left = mid + 1;
        else
          right = mid - 1;
      }

      if (glyph.width > 0 && glyph.height > 0) {
        groupAlignedTracker[gpPos] += ((glyph.width + 3) / 4) * glyph.height;
      }
    }
  } else {
    // Contiguous-group: iterate each needed group's glyphs directly
    for (uint8_t g = 0; g < groupCount; g++) {
      const EpdFontGroup& group = fontData->groups[neededGroups[g]];
      uint32_t alignedOff = 0;
      for (uint16_t j = 0; j < group.glyphCount; j++) {
        const uint32_t glyphI = group.firstGlyphIndex + j;
        const EpdGlyph& glyph = fontData->glyphAt(glyphI, scratch);

        int left = 0, right = (int)slot.glyphCount - 1;
        while (left <= right) {
          const int mid = left + (right - left) / 2;
          if (slot.glyphs[mid].glyphIndex == glyphI) {
            slot.glyphs[mid].alignedOffset = alignedOff;
            break;
          }
          if (slot.glyphs[mid].glyphIndex < glyphI)
            left = mid + 1;
          else
            right = mid - 1;
        }

        if (glyph.width > 0 && glyph.height > 0) {
          alignedOff += ((glyph.width + 3) / 4) * glyph.height;
        }
      }
    }
  }

  // Step 4: For each unique group, decompress to temp buffer and extract needed glyphs.
  //
  // ONE buffer, sized to the largest needed group, serves every group. Do not go back to a
  // per-group malloc/free: a reading page needs up to 128 groups, so that churned ~16KB blocks
  // 128x per page turn (a measurable fragmentation source), and on a tight heap it failed once
  // per group rather than once per page.
  //
  // A failed allocation ends the loop instead of continuing: every group needs its own full
  // uncompressedSize, so there is nothing smaller left to try. Unextracted glyphs keep
  // bufferOffset == UINT32_MAX and fall through to the hot-group path in getBitmap().
  uint32_t writeOffset = 0;
  int missed = 0;

  uint32_t maxGroupBytes = 0;
  for (uint8_t g = 0; g < groupCount; g++) {
    const uint32_t sz = fontData->groups[neededGroups[g]].uncompressedSize;
    if (sz > maxGroupBytes) maxGroupBytes = sz;
  }

  // When the largest group will not fit, step down to the largest group size that does and skip
  // the groups too big for it: extracting the glyphs that fit beats abandoning the page. A
  // 16359-byte buffer refused at maxAlloc=7156 dropped every glyph of a dictionary entry whose
  // groups were 6973 bytes and smaller.
  uint32_t tempBytes = maxGroupBytes;
  uint8_t* tempBuf = static_cast<uint8_t*>(fiFontMalloc(tempBytes));
  while (!tempBuf && tempBytes > 0) {
    uint32_t next = 0;
    for (uint8_t g = 0; g < groupCount; g++) {
      const uint32_t sz = fontData->groups[neededGroups[g]].uncompressedSize;
      if (sz < tempBytes && sz > next) next = sz;
    }
    if (next == 0) break;
    tempBytes = next;
    tempBuf = static_cast<uint8_t*>(fiFontMalloc(tempBytes));
  }
  if (!tempBuf) {
    LOG_ERR("FDC", "Failed to allocate temp buffer (%u bytes) for %u groups", maxGroupBytes, groupCount);
    return glyphCount;
  }
  if (tempBytes < maxGroupBytes) {
    LOG_DBG("FDC", "Temp buffer reduced to %u bytes (largest group %u); oversized groups skipped", tempBytes,
            maxGroupBytes);
  }
  if (tempBytes > stats.peakTempBytes) {
    stats.peakTempBytes = tempBytes;
  }

  for (uint8_t g = 0; g < groupCount; g++) {
    uint16_t groupIdx = neededGroups[g];
    const EpdFontGroup& group = fontData->groups[groupIdx];

    if (group.uncompressedSize > tempBytes) {
      missed++;
      continue;
    }

    if (!decompressGroup(fontData, groupIdx, tempBuf, group.uncompressedSize)) {
      missed++;
      continue;
    }

    // Extract needed glyphs directly from the byte-aligned temp buffer, compacting on the fly.
    // alignedOffset was pre-computed in step 3b — no full-group compact scan needed.
    // UI-sized batches (menus, list rows -- not whole reading pages, which would generationally
    // churn the slab every page turn) are ALSO copied into the persistent slab, so the NEXT
    // render of this screen skips the prewarm's group decompressions entirely.
    constexpr uint16_t SLAB_PREWARM_MAX_GLYPHS = 64;
    const bool alsoSlab = glyphCount <= SLAB_PREWARM_MAX_GLYPHS;
    for (uint16_t i = 0; i < slot.glyphCount; i++) {
      if (slot.glyphs[i].bufferOffset != UINT32_MAX) continue;  // already extracted
      if (getGroupIndex(fontData, slot.glyphs[i].glyphIndex) != groupIdx) continue;

      const EpdGlyph& glyph = fontData->glyphAt(slot.glyphs[i].glyphIndex, scratch);
      compactSingleGlyph(&tempBuf[slot.glyphs[i].alignedOffset], &slot.buffer[writeOffset], glyph.width, glyph.height);
      slot.glyphs[i].bufferOffset = writeOffset;
      if (alsoSlab) {
        slabInsert(fontData, slot.glyphs[i].glyphIndex, &slot.buffer[writeOffset], glyph.dataLength);
      }
      writeOffset += glyph.dataLength;
    }
  }

  fiFontFree(tempBuf);

  LOG_DBG("FDC", "Prewarm: %u glyphs in %u bytes from %u groups (%d missed)", glyphCount, writeOffset, groupCount,
          missed);

  return missed;
}

// --- Stats ---

void FontDecompressor::resetStats() { stats = Stats{}; }

void FontDecompressor::logStats(const char* label) {
  const uint32_t total = stats.cacheHits + stats.cacheMisses;
  LOG_DBG("FDC", "[%s] hits=%lu misses=%lu (%.1f%% hit rate)", label, stats.cacheHits, stats.cacheMisses,
          total > 0 ? 100.0f * stats.cacheHits / total : 0.0f);
  LOG_DBG("FDC", "[%s] decompress=%lums groups_accessed=%u", label, stats.decompressTimeMs, stats.uniqueGroupsAccessed);
  LOG_DBG("FDC", "[%s] mem: pageBuf=%lu pageGlyphs=%lu hotGroup=%lu peakTemp=%lu", label, stats.pageBufferBytes,
          stats.pageGlyphsBytes, stats.hotGroupBytes, stats.peakTempBytes);
  if (stats.getBitmapCalls > 0) {
    LOG_DBG("FDC", "[%s] getBitmap: %lu calls, %luus total, %luus/call avg", label, stats.getBitmapCalls,
            stats.getBitmapTimeUs, stats.getBitmapTimeUs / stats.getBitmapCalls);
  }
  resetStats();
}
