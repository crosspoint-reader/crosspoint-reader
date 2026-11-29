#include "EpubReaderWordLookupActivity.h"

#include <Arduino.h>
#include <CounterReading.h>
#include <DictIndex.h>
#include <Epub/RubyGlossary.h>
#include <FontCacheManager.h>
#include <FontDecompressor.h>
#include <Furigana.h>
#include <GfxRenderer.h>
#include <HalStorage.h>
#include <I18n.h>
#include <Logging.h>
#include <Memory.h>
#include <SdCardFontSystem.h>
#include <Utf8.h>
#include <WordLookup.h>

#include <algorithm>
#include <cassert>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <string_view>

#include "BookStats.h"
#include "CrossPointSettings.h"
#include "DefinitionTextRenderer.h"
#include "DictSourceNames.h"
#include "DictionaryDefinitionActivity.h"
#include "Epub/Page.h"
#include "HapticFeedback.h"
#include "JapaneseNestedLookup.h"
#include "KanjiPages.h"
#include "MappedInputManager.h"
#include "PanelInput.h"
#include "ReaderUtils.h"
#include "components/DictionaryPanel.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "util/SentenceMining.h"

EpubReaderWordLookupActivity::EpubReaderWordLookupActivity(GfxRenderer& renderer, MappedInputManager& mappedInput,
                                                           const VerticalPage& page, std::string scanCachePath,
                                                           const uint16_t spineIndex, const uint16_t pageIndex,
                                                           const WordSelectContext& selectContext,
                                                           const std::string& lookupContext,
                                                           const uint32_t lookupContextParagraph)
    : Activity("WordLookup", renderer, mappedInput),
      selectCtx(selectContext),
      scanCachePath(std::move(scanCachePath)),
      scanSpine(spineIndex),
      scanPage(pageIndex) {
  const size_t slash = this->scanCachePath.find_last_of('/');
  if (slash != std::string::npos) bookCachePath = this->scanCachePath.substr(0, slash);
  beginSelectMode();
  reclaimFontHeap();  // BEFORE building the scan -- see reclaimFontHeap()
  scan.initFromVerticalPage(page, selectCtx.cellPx);
  if (!lookupContext.empty()) scan.appendLookupContext(lookupContext, lookupContextParagraph);
  initScanFromCacheOrBurst("vertical");
}

EpubReaderWordLookupActivity::EpubReaderWordLookupActivity(GfxRenderer& renderer, MappedInputManager& mappedInput,
                                                           const Page& page, std::string scanCachePath,
                                                           const uint16_t spineIndex, const uint16_t pageIndex,
                                                           const std::string& lookupContext,
                                                           const WordSelectContext& selectContext,
                                                           const WordSelectionScan::LineGeometry* geometry)
    : Activity("WordLookup", renderer, mappedInput),
      selectCtx(selectContext),
      scanCachePath(std::move(scanCachePath)),
      scanSpine(spineIndex),
      scanPage(pageIndex) {
  const size_t slash = this->scanCachePath.find_last_of('/');
  if (slash != std::string::npos) bookCachePath = this->scanCachePath.substr(0, slash);
  beginSelectMode();
  reclaimFontHeap();  // BEFORE building the scan -- see reclaimFontHeap()
  scan.initFromPage(page, selectCtx.valid() ? geometry : nullptr);
  // Horizontal glyphs all carry paragraphIndex 0, so the context matches by construction.
  if (!lookupContext.empty()) scan.appendLookupContext(lookupContext, 0);
  initScanFromCacheOrBurst("horizontal");
}

void EpubReaderWordLookupActivity::beginSelectMode() {
  if (!selectCtx.valid()) return;
  mode = Mode::Select;
  // Nothing has to be painted for the first frame when the reader's page is still on screen:
  // the cursor is two XOR-ed rectangles over pixels that are already there.
  selectPageDrawn = selectCtx.pageOnScreen;
  pageBehindCard = selectCtx.pageOnScreen;
}

// Self-heal fragmentation BEFORE the scan builds its glyph vectors. Two reasons this must run
// first, not after initFrom*():
//   1) Building allGlyphs on a fragmented heap truncates it (pushGlyphSafe can't grow), so the
//      scan finds too few/zero selectable words. Coalescing first gives it room to complete.
//   2) Device telemetry showed maxAlloc degrading monotonically across open/close cycles
//      (28.7K -> 22.5K -> 19.4K ...) while total free fully recovered: font hot-group/slab
//      buffers regrown while RENDERING definitions persist past onExit and split the large
//      block the dict caches vacate. Left unchecked this ends in an allocation abort() a few
//      pages later (confirmed crash_report).
// Threshold is 40K (not the historical 28K): on the X3 (wider 528px viewport) the reader's
// resident font slab is larger, so the dict caches can fail to find contiguous space even above
// the old floor, surfacing as an empty scan ("no matches found"). Matches EpubReaderActivity's
// RESUME_HEAP_FLOOR so the tight X3-resume path (huge CSS book, maxAlloc bottoming near 7K)
// reliably reclaims before the scan runs. Fonts reload lazily; the reader re-warms on return.
void EpubReaderWordLookupActivity::reclaimFontHeap() {
  const uint32_t before = ESP.getMaxAllocHeap();
  if (before >= 40 * 1024) return;
  // Releasing the font caches only helps when THEY are what caps the largest block. When the cap
  // comes from fragmentation elsewhere, the release frees nothing contiguous and the fonts simply
  // reload from SD -- kern classes, the mini-kern matrix and the advance table, hundreds of
  // milliseconds -- on every single open. Device evidence: maxAlloc sat at 40948, twelve bytes
  // under this threshold, so the reclaim ran every time and reported "40948 -> 40948".
  //
  // So: try it once, and if it buys nothing, stop trying for the rest of THIS panel session. A
  // member, not a function-local static: the latter would latch until reboot and carry a verdict
  // from one book or heap state into every later Word Lookup open. A later genuine shortage still
  // gets one attempt per open, which is what the crash this guard was added for actually needed.
  if (reclaimIsFutile) return;
  LOG_INF("WLA", "Low contiguous heap (maxAlloc=%u); releasing font caches", before);
  auto* fcm = renderer.getFontCacheManager();
  if (!fcm) return;
  {
    // This runs on the main task; the render task may be mid-render with glyph
    // pointers into the font cache (it holds the render lock for the whole
    // render()). Freeing under the lock waits that render out -- releasing
    // without it is a cross-task use-after-free (confirmed crash_report:
    // renderCharImpl faulted while this path freed the cache).
    RenderLock lock;
    fcm->releaseAllFontMemory();
  }
  const uint32_t after = ESP.getMaxAllocHeap();
  // A few hundred bytes is noise, not a reclaim. Require something worth the reload.
  if (after <= before + 2048) {
    reclaimIsFutile = true;
    LOG_INF("WLA", "Font release freed nothing contiguous (%u -> %u); not retrying this session", before, after);
  } else {
    LOG_INF("WLA", "After font release: maxAlloc=%u", after);
  }
}

// A persisted scan for this exact page skips all scanning; otherwise start progressively.
void EpubReaderWordLookupActivity::initScanFromCacheOrBurst(const char* label) {
  scan.setBookGlossary(bookCachePath);
  if (!scanCachePath.empty() && scan.tryLoadCache(scanCachePath, scanSpine, scanPage)) {
    return;
  }
  runInitialBurst(label);
}

// Progressive open: scan only far enough to find the FIRST selectable word so the panel can show
// a definition within a few hundred ms. The rest of the page is mapped incrementally from loop()
// while the user reads (see there); moveCursor() scans further on demand if the user outruns it.
// The cap bounds the open even on a pathological page with no early match.
void EpubReaderWordLookupActivity::runInitialBurst(const char* label) {
  const uint32_t scanStart = millis();
  LOG_INF("WLA", "progressive scan (%s): %u characters", label, static_cast<unsigned>(scan.allGlyphs.size()));
  // Tategaki select mode opens its cursor mid-page, so segment the half the reader is looking at
  // FIRST: the walk starts at the middle column and wraps to the head region afterwards. The
  // burst below then stops at the first word as usual -- and that word is already a middle one,
  // so the cursor lands in place with no hop and no extra work at open.
  if (mode == Mode::Select) {
    uint16_t midColumn = 0;
    uint16_t midRow = 0;
    size_t firstGlyph = 0;
    // A hold names its word: aim there, not at the middle. The walk from the middle round to the
    // held cell can be most of the page, and on a slow card that is seconds of SD reads before
    // the definition can open (X4 Pro report: 5 s on the stock card).
    if (selectCtx.lookupAtX >= 0 && selectCtx.lookupAtY >= 0 &&
        nearestGlyphToPoint(selectCtx.lookupAtX, selectCtx.lookupAtY, firstGlyph)) {
      openAimGlyph = firstGlyph;
      scan.aimAtGlyph(firstGlyph);
    } else if (middleTarget(midColumn, midRow, firstGlyph)) {
      scan.aimAtGlyph(firstGlyph);
    }
  }
  while (!scan.isDone() && scan.selectableGlyphs.empty() && millis() - scanStart < 1500) {
    stepScan(50);
  }
  // Walk POSITION, not a processed count: a wrapped walk starts mid-page, so this is where the
  // frontier sits in allGlyphs, not how much of the page has been segmented.
  LOG_INF("WLA", "progressive scan (%s): ready after %u ms (walk at %u/%u)", label, millis() - scanStart,
          static_cast<unsigned>(scan.scannedGlyphs()), static_cast<unsigned>(scan.allGlyphs.size()));
}

// See the header: heal a low-heap-truncated scan once by freeing fonts and re-walking the intact
// glyph list. cursorIndex is intentionally left alone -- the rebuilt selectable list only grows,
// and every caller already guards against an out-of-range cursor while it refills, so the user's
// position resumes naturally once the rescan passes it again.
bool EpubReaderWordLookupActivity::stepScan(uint32_t budgetMs) {
  // Definition rendering leaves compressed-font groups resident. Reclaim before the next scan
  // slice needs to grow a vector; waiting until that growth fails discards progress and rescans
  // the whole page. This is the same recovery used below, just before damage instead of after it.
  //
  // Honours reclaimIsFutile for the same reason reclaimFontHeap() does, and sets it: stepScan runs
  // once per loop slice, so on a heap where the release frees nothing this fired ~40 times in two
  // seconds, each time discarding advance tables, kern matrices and mini bitmaps that were then
  // re-read from SD, with maxAlloc unchanged at 10228 throughout.
  if (!reclaimIsFutile && ESP.getMaxAllocHeap() < 20 * 1024) {
    RenderLock lock;
    if (auto* fcm = renderer.getFontCacheManager()) {
      const uint32_t before = ESP.getMaxAllocHeap();
      fcm->releaseAllFontMemory();
      const uint32_t after = ESP.getMaxAllocHeap();
      if (after <= before + 2048) {
        reclaimIsFutile = true;
        LOG_INF("WLA", "Reclaim before scan freed nothing contiguous (%u -> %u); not retrying this session", before,
                after);
      } else {
        LOG_INF("WLA", "Reclaimed fonts before scan: maxAlloc=%u", after);
      }
    }
  }
  const bool done = scan.step(budgetMs);
  if (scan.wasTruncated() && !scanHealAttempted && !scan.allGlyphs.empty()) {
    scanHealAttempted = true;
    LOG_INF("WLA", "Scan truncated by low heap; releasing fonts and rescanning (maxAlloc=%u)", ESP.getMaxAllocHeap());
    // Heal under the render lock: this runs on the main task (loop()), and the
    // render task may be mid-render, drawing definition text from font-cache
    // glyphs and reading scan.selectableGlyphs. Freeing the cache / resetting the
    // scan without the lock is a cross-task use-after-free (confirmed
    // crash_report: renderCharImpl faulted at this exact moment).
    RenderLock lock;
    if (auto* fcm = renderer.getFontCacheManager()) {
      fcm->releaseAllFontMemory();
      LOG_INF("WLA", "After font release: maxAlloc=%u", ESP.getMaxAllocHeap());
    }
    scan.restartStepScan();
    resetMarks();
    return false;  // not done -- caller keeps stepping over the freshly-reset scan
  }
  return done;
}

void EpubReaderWordLookupActivity::onEnter() {
  Activity::onEnter();
  // Heap telemetry for the word-lookup OOM crash hunt (crash_report showed abort() on a tiny
  // string allocation inside performLookupImpl -- heap exhausted, cause unknown). Logged at
  // enter AND exit so a leak per open/close cycle shows as a declining series.
  LOG_INF("WLA", "onEnter heap: free=%u maxAlloc=%u", ESP.getFreeHeap(), ESP.getMaxAllocHeap());
  // A scan-cache hit remembers the position the user was last at on this exact page -- resume
  // there instead of making them click back through every entry they've already seen.
  const bool restored = scan.restoredCursorIndex != WordSelectionScan::kNoRestoredCursor &&
                        scan.restoredCursorIndex < scan.selectableGlyphs.size();
  if (restored) cursorIndex = scan.restoredCursorIndex;
  refreshMarks();
  marksRequested = marksBuilt;  // the first frame draws them

  // Select mode shows the page, not a definition, so opening it reads no dictionary entry at
  // all: the constructor's burst already stopped at the first selectable word, and the cursor is
  // drawn over pixels that are on screen. The definition read waits for Confirm.
  if (mode == Mode::Select) {
    // A long press names its own word, so it beats both the restored position and the
    // middle-of-page default: the user pointed at something.
    if (selectCtx.lookupAtX >= 0 && selectCtx.lookupAtY >= 0) {
      openAtX = selectCtx.lookupAtX;
      openAtY = selectCtx.lookupAtY;
      if (resolveOpenPoint()) return;
    }
    // Still waiting on the scan to reach the held word (a cold page maps ~a third of itself in the
    // opening burst). Draw NO cursor until it does: a box on the remembered word, or on the first
    // one, is a box on a word the reader did not point at -- and the definition that opens a
    // moment later covers only part of the page, so that box stays visible beside the right entry.
    // resolvePendingMove()/loop() place the cursor once the point resolves, or when it gives up.
    if (openAtX >= 0) {
      requestUpdate();
      return;
    }
    // A restored position wins: it is where this reader actually was on this page.
    if (!restored) {
      cursorIndex = 0;
      selectMiddleOfPage();
    }
    refreshCursorBoxes();
    requestUpdate();
    return;
  }

  if (restored) {
    performLookup();
    requestUpdate();
    return;
  }
  // Find first position with a match
  const int maxIdx = static_cast<int>(scan.selectableGlyphs.size()) - 1;
  for (cursorIndex = 0; cursorIndex <= maxIdx; cursorIndex++) {
    performLookup();
    if (hasResult) break;
  }
  if (cursorIndex > maxIdx) cursorIndex = 0;
  requestUpdate();
}

void EpubReaderWordLookupActivity::onExit() {
  DictionaryPanel::setAvoid(Rect{});
  LOG_INF("WLA", "onExit heap: free=%u maxAlloc=%u", ESP.getFreeHeap(), ESP.getMaxAllocHeap());
  // Persist the current cursor position (a no-op if the scan never finished, or the cache path
  // is unset) so the next open of this exact page resumes here instead of at word one.
  if (!scanCachePath.empty()) {
    scan.saveCache(scanCachePath, scanSpine, scanPage, static_cast<uint16_t>(cursorIndex));
  }
  // Return the dictionary cache memory (~30KB) to the pool -- the reader needs it for heavy
  // operations like re-pagination (zip inflate wants one contiguous 32KB block).
  DictIndex::releaseCaches();
  {
    // The panel's SD font was loaded mid-session, on top of the heap; see the declaration.
    RenderLock lock;
    sdFontSystem.releaseWordLookupFallback(renderer);
  }
  lookupCounter.flush(mining_.bookPath);
  Activity::onExit();
}

void EpubReaderWordLookupActivity::moveCursor(int delta) {
  // Moving past the last already-discovered word while the background scan is still running:
  // scan forward just enough to reveal the next one (typically a few hundred ms), so early
  // rapid navigation works instead of clamping at a stale end.
  if (delta > 0 && !scan.isDone() && cursorIndex + delta >= static_cast<int>(scan.selectableGlyphs.size())) {
    const size_t want = static_cast<size_t>(cursorIndex + delta) + 1;
    while (!scan.isDone() && scan.selectableGlyphs.size() < want) {
      stepScan(50);
    }
  }
  if (scan.selectableGlyphs.empty()) return;
  const int maxIdx = static_cast<int>(scan.selectableGlyphs.size()) - 1;
  // scan.selectableGlyphs is already the pre-filtered list of positions buildSelectableGlyphs()
  // confirmed have a dictionary match -- every index in it is valid by construction, so this just
  // moves one step and shows whatever's there. The previous version re-validated via
  // performLookup() and kept advancing past any position where that didn't independently agree
  // with the scan, silently skipping entries end-users could never reach -- confirmed on a real
  // device as "every second entry is skipped" during navigation (1, 3, 5, 7, ...).
  int newIndex = cursorIndex + delta;
  if (scan.isDone()) {
    // The full page is mapped, so "the end" is real -- cycle past it instead of dead-ending,
    // matching how e-reader dictionaries commonly let you loop through a page's word list.
    if (newIndex < 0)
      newIndex = maxIdx;
    else if (newIndex > maxIdx)
      newIndex = 0;
  } else {
    // Background scan still running: "the end" isn't final yet, so clamp instead of cycling --
    // wrapping to word one here would be surprising and skip words not yet discovered.
    if (newIndex < 0) newIndex = 0;
    if (newIndex > maxIdx) newIndex = maxIdx;
  }
  cursorIndex = newIndex;
  performLookup();
}

// --- Select mode ----------------------------------------------------------------------------

// Index math for a reading-order step, without moveCursor()'s dictionary read: select mode shows
// no definition, so a step costs two rectangle inverts and one fast refresh. Returns false when
// the step would land past the scan frontier -- the word is probably there, it just has not been
// segmented yet, and the caller parks the move rather than blocking on it.
bool EpubReaderWordLookupActivity::stepCursor(const int delta, int& outIndex) {
  outIndex = cursorIndex;
  if (scan.selectableGlyphs.empty()) return scan.isDone();
  if (cursorIndex < 0 || cursorIndex >= static_cast<int>(scan.selectToAllIdx.size())) return scan.isDone();

  // selectableGlyphs is in DISCOVERY order, which the wrapped vertical walk makes different from
  // reading order (see WordSelectionScan::startAtGlyph). A reading-order step is therefore the
  // entry with the nearest page position on the requested side, not index +/- 1.
  const size_t here = scan.selectToAllIdx[static_cast<size_t>(cursorIndex)];
  int best = -1;
  size_t bestPos = 0;
  int firstIdx = -1;
  size_t firstPos = 0;
  int lastIdx = -1;
  size_t lastPos = 0;
  for (size_t i = 0; i < scan.selectToAllIdx.size(); i++) {
    const size_t pos = scan.selectToAllIdx[i];
    if (firstIdx < 0 || pos < firstPos) {
      firstIdx = static_cast<int>(i);
      firstPos = pos;
    }
    if (lastIdx < 0 || pos > lastPos) {
      lastIdx = static_cast<int>(i);
      lastPos = pos;
    }
    if (delta > 0 ? pos > here : pos < here) {
      const bool better = best < 0 || (delta > 0 ? pos < bestPos : pos > bestPos);
      if (better) {
        best = static_cast<int>(i);
        bestPos = pos;
      }
    }
  }

  if (best >= 0) {
    outIndex = best;
    return true;
  }
  // No neighbour on that side. Forward: the page may simply not be segmented that far yet, so
  // park rather than pretend it ends here. Backward needs no wait -- with the wrapped walk the
  // head region is segmented last, so "nothing before me" can also mean "not yet", and the same
  // park applies.
  if (!scan.isDone()) return false;
  // Walk complete, so the end is real, and what to do there depends on how the move got its size.
  // A single step cycles round, as the definition view does. An accumulated multi-step move
  // (presses that piled up while the walk caught up) stops at the end instead: wrapping would
  // land on a word at the opposite end of the page, which is never where those presses aimed.
  const bool singleStep = delta == 1 || delta == -1;
  if (singleStep) {
    outIndex = delta > 0 ? firstIdx : lastIdx;
  } else {
    outIndex = delta > 0 ? lastIdx : firstIdx;
  }
  if (outIndex < 0) outIndex = cursorIndex;
  return true;
}

void EpubReaderWordLookupActivity::moveSelection(const int delta) {
  if (provisionalGlyph < scan.onPageGlyphCount()) {
    const auto& current = scan.allGlyphs[provisionalGlyph];
    size_t target = SIZE_MAX;
    int bestDistance = INT_MAX;
    // Off the end of the column the cursor reads on into the nearest column with text, at its
    // start going forward or its end going back; only at the edge of the page does it cycle round.
    size_t onward = SIZE_MAX;
    int onwardGap = INT_MAX;
    uint16_t onwardRow = delta > 0 ? UINT16_MAX : 0;
    size_t wrapped = SIZE_MAX;
    uint16_t wrappedRow = delta > 0 ? UINT16_MAX : 0;
    for (size_t i = 0; i < scan.onPageGlyphCount(); i++) {
      const auto& glyph = scan.allGlyphs[i];
      if (!WordSelectionScan::isLookupableChar(glyph.codepoint)) continue;
      const int gap = (static_cast<int>(glyph.column) - static_cast<int>(current.column)) * delta;
      if (gap > 0 &&
          (gap < onwardGap || (gap == onwardGap && (delta > 0 ? glyph.row < onwardRow : glyph.row > onwardRow)))) {
        onward = i;
        onwardGap = gap;
        onwardRow = glyph.row;
      }
      if (glyph.column != current.column) continue;
      const int distance = static_cast<int>(glyph.row) - static_cast<int>(current.row);
      if ((delta > 0 ? distance > 0 : distance < 0) && std::abs(distance) < bestDistance) {
        target = i;
        bestDistance = std::abs(distance);
      }
      if ((delta > 0 && glyph.row < wrappedRow) || (delta < 0 && glyph.row > wrappedRow)) {
        wrapped = i;
        wrappedRow = glyph.row;
      }
    }
    if (target == SIZE_MAX) target = onward != SIZE_MAX ? onward : wrapped;
    if (target == SIZE_MAX || target == provisionalGlyph) return;
    provisionalGlyph = target;
    pending.kind = PendingMove::Kind::Column;
    pending.targetColumn = scan.allGlyphs[target].column;
    pending.anchorRow = scan.allGlyphs[target].row;
    scan.aimAtGlyph(target);
    refreshCursorBoxes();
    requestUpdate();
    return;
  }
  int target = cursorIndex;
  if (!stepCursor(delta, target)) {
    // Keep counting presses while the walk catches up, so holding the button past the frontier
    // lands where the user aimed instead of one word short of it.
    if (pending.kind == PendingMove::Kind::Word && (pending.delta > 0) == (delta > 0)) {
      pending.delta += delta;
    } else {
      pending = PendingMove{};
      pending.kind = PendingMove::Kind::Word;
      pending.delta = delta;
    }
    return;
  }
  pending = PendingMove{};
  if (target == cursorIndex) return;
  cursorIndex = target;
  refreshCursorBoxes();
  requestUpdate();
}

// Jump to the neighbouring column. Vertical Japanese runs right to left, so direction +1 (the
// Left button) moves FORWARD in the text. The target is spatial and known immediately -- every
// cell's column comes from the page layout, not from the dictionary walk -- so the move is
// accepted even when that part of the page has not been segmented yet, and completed by
// resolvePendingMove() as the frontier reaches it.
void EpubReaderWordLookupActivity::jumpColumn(const int direction) {
  const size_t currentGlyph = currentAllGlyphIndex();
  if (currentGlyph >= scan.onPageGlyphCount()) return;
  const auto& cur = scan.allGlyphs[currentGlyph];
  uint16_t minColumn = 0;
  uint16_t maxColumn = 0;
  if (!columnBounds(minColumn, maxColumn)) return;
  // Round-trip at the page edges: stepping words already cycles at the ends, and a column jump
  // stopping dead at the last column made the two navigations disagree. Bounds come from the
  // layout, so this is right even before the walk has segmented that column.
  int target = static_cast<int>(cur.column) + direction;
  if (target > static_cast<int>(maxColumn)) {
    target = minColumn;
  } else if (target < static_cast<int>(minColumn)) {
    target = maxColumn;
  }

  pending = PendingMove{};
  pending.kind = PendingMove::Kind::Column;
  pending.delta = direction;
  pending.targetColumn = static_cast<uint16_t>(target);
  pending.anchorRow = cur.row;
  pending.startedAt = millis();
  size_t targetGlyph = 0;
  if (closestGlyphInColumn(static_cast<uint16_t>(target), cur.row, targetGlyph)) {
    provisionalGlyph = targetGlyph;
    refreshCursorBoxes();
    requestUpdate();
  }
  resolvePendingMove();  // usually lands at once: the walk is normally well ahead of the reader
  // Landed: get the next column in this direction ready, so holding the button stays fluid.
  if (pending.kind == PendingMove::Kind::None) {
    prefetchColumn(static_cast<uint16_t>(target), scan.selectableGlyphs[static_cast<size_t>(cursorIndex)].row,
                   direction);
  }
}

bool EpubReaderWordLookupActivity::columnRange(const uint16_t column, size_t& first, size_t& last) const {
  bool found = false;
  for (size_t i = 0; i < scan.onPageGlyphCount(); i++) {
    if (scan.allGlyphs[i].column != column) continue;
    if (!found) {
      first = i;
      found = true;
    }
    last = i;
  }
  return found;
}

bool EpubReaderWordLookupActivity::closestUnmappedInColumn(const uint16_t column, const uint16_t anchorRow,
                                                           size_t& outGlyph, int& outDistance) const {
  bool found = false;
  outDistance = INT_MAX;
  for (size_t i = 0; i < scan.onPageGlyphCount(); i++) {
    const auto& glyph = scan.allGlyphs[i];
    if (glyph.column != column || scan.isGlyphMapped(i)) continue;
    const int distance = std::abs(static_cast<int>(glyph.row) - static_cast<int>(anchorRow));
    if (!found || distance < outDistance) {
      outGlyph = i;
      outDistance = distance;
      found = true;
    }
  }
  return found;
}

bool EpubReaderWordLookupActivity::closestGlyphInColumn(const uint16_t column, const uint16_t anchorRow,
                                                        size_t& outGlyph) const {
  bool found = false;
  int bestDistance = INT_MAX;
  for (size_t i = 0; i < scan.onPageGlyphCount(); i++) {
    const auto& glyph = scan.allGlyphs[i];
    if (glyph.column != column || !WordSelectionScan::isLookupableChar(glyph.codepoint)) continue;
    const int distance = std::abs(static_cast<int>(glyph.row) - static_cast<int>(anchorRow));
    if (!found || distance < bestDistance) {
      outGlyph = i;
      bestDistance = distance;
      found = true;
    }
  }
  return found;
}

bool EpubReaderWordLookupActivity::columnBounds(uint16_t& outMin, uint16_t& outMax) const {
  if (scan.allGlyphs.empty()) return false;
  outMin = UINT16_MAX;
  outMax = 0;
  for (size_t i = 0; i < scan.onPageGlyphCount(); i++) {
    const auto& g = scan.allGlyphs[i];
    outMin = std::min(outMin, g.column);
    outMax = std::max(outMax, g.column);
  }
  return true;
}

void EpubReaderWordLookupActivity::prefetchColumn(const uint16_t fromColumn, const uint16_t anchorRow,
                                                  const int direction) {
  uint16_t minColumn = 0;
  uint16_t maxColumn = 0;
  if (!columnBounds(minColumn, maxColumn)) return;
  int next = static_cast<int>(fromColumn) + direction;
  if (next > static_cast<int>(maxColumn)) next = minColumn;
  if (next < static_cast<int>(minColumn)) next = maxColumn;
  size_t glyph = 0;
  int distance = 0;
  if (closestUnmappedInColumn(static_cast<uint16_t>(next), anchorRow, glyph, distance)) scan.aimAtGlyph(glyph);
}

int EpubReaderWordLookupActivity::selectableInColumn(const uint16_t column, const uint16_t anchorRow) const {
  int best = -1;
  int bestDistance = INT_MAX;
  for (size_t i = 0; i < scan.selectableGlyphs.size(); i++) {
    const auto& g = scan.selectableGlyphs[i];
    if (g.column != column) continue;
    const int distance = std::abs(static_cast<int>(g.row) - static_cast<int>(anchorRow));
    if (distance < bestDistance) {
      bestDistance = distance;
      best = static_cast<int>(i);
    }
  }
  return best;
}

// Column/row come from the layout, so the middle of the page is known the moment it loads --
// even while the dictionary walk is still working through it. Starting there rather than at word
// one halves the worst-case number of presses to any word, the same reasoning as the horizontal
// picker's "middle row nearest mid-screen".
bool EpubReaderWordLookupActivity::middleTarget(uint16_t& outColumn, uint16_t& outRow, size_t& outFirstGlyph) const {
  if (scan.allGlyphs.empty()) return false;

  uint16_t minColumn = UINT16_MAX;
  uint16_t maxColumn = 0;
  uint16_t minRow = UINT16_MAX;
  uint16_t maxRow = 0;
  for (size_t i = 0; i < scan.onPageGlyphCount(); i++) {
    const auto& g = scan.allGlyphs[i];
    minColumn = std::min(minColumn, g.column);
    maxColumn = std::max(maxColumn, g.column);
    minRow = std::min(minRow, g.row);
    maxRow = std::max(maxRow, g.row);
  }
  outColumn = static_cast<uint16_t>((minColumn + maxColumn) / 2);
  outRow = static_cast<uint16_t>((minRow + maxRow) / 2);

  size_t first = 0;
  size_t last = 0;
  outFirstGlyph = columnRange(outColumn, first, last) ? first : 0;
  return true;
}

void EpubReaderWordLookupActivity::selectMiddleOfPage() {
  if (scan.allGlyphs.empty() || scan.selectableGlyphs.empty()) return;

  uint16_t midColumn = 0;
  uint16_t midRow = 0;
  size_t firstGlyph = 0;
  if (!middleTarget(midColumn, midRow, firstGlyph)) return;

  // Already walked that far -- the usual case, since the burst carries the walk to the middle.
  const int target = selectableInColumn(midColumn, midRow);
  if (target >= 0) {
    cursorIndex = target;
    return;
  }
  // Not yet mapped -- hand it to the same wait the user's own column jumps use, so the cursor
  // lands as the walk arrives instead of blocking here. The cursor stays on word one until then,
  // which is a valid position to look up or step away from.
  pending = PendingMove{};
  pending.kind = PendingMove::Kind::Column;
  pending.delta = 1;
  pending.targetColumn = midColumn;
  pending.anchorRow = midRow;
  resolvePendingMove();
}

// Completes a parked move once the scan has mapped what it needs. Called every tick while a move
// is parked. Nothing is drawn for the wait itself: select mode has no hint bar to put it in.
void EpubReaderWordLookupActivity::resolvePendingMove() {
  if (pending.kind == PendingMove::Kind::None) {
    pendingWaitSinceMs = 0;
    return;
  }
  if (pendingWaitSinceMs == 0) pendingWaitSinceMs = millis();
  const uint32_t startedAt = pending.startedAt;

  bool moved = false;

  bool stillWaiting = false;
  if (pending.kind == PendingMove::Kind::Word) {
    int target = cursorIndex;
    if (stepCursor(pending.delta, target)) {
      moved = target != cursorIndex;
      cursorIndex = target;
    } else {
      stillWaiting = true;
    }
  } else {
    // Walk in the jump's direction: a column can legitimately hold no selectable word (all
    // particles, or a run of punctuation), and stopping there would strand the cursor. Running
    // out of columns is a completed move that simply had nowhere to go -- the request is dropped
    // either way, so a jump at the edge of the page can never leave a wait pending forever.
    uint16_t minColumn = 0;
    uint16_t maxColumn = 0;
    const bool haveBounds = columnBounds(minColumn, maxColumn);
    const int columnsOnPage = haveBounds ? (maxColumn - minColumn + 1) : 0;
    int column = pending.targetColumn;
    // At most one lap: a page whose every column is unselectable must end the search, not spin.
    for (int visited = 0; visited < columnsOnPage; visited++, column += pending.delta) {
      if (haveBounds) {
        if (column > static_cast<int>(maxColumn)) column = minColumn;
        if (column < static_cast<int>(minColumn)) column = maxColumn;
      }
      size_t first = 0;
      size_t last = 0;
      if (!columnRange(static_cast<uint16_t>(column), first, last)) continue;  // gap in the page
      const int hit = selectableInColumn(static_cast<uint16_t>(column), pending.anchorRow);
      const int hitDistance = hit >= 0
                                  ? std::abs(static_cast<int>(scan.selectableGlyphs[static_cast<size_t>(hit)].row) -
                                             static_cast<int>(pending.anchorRow))
                                  : INT_MAX;
      size_t closestUnmapped = 0;
      int unmappedDistance = 0;
      const bool hasUnmapped =
          !scan.isDone() &&
          closestUnmappedInColumn(static_cast<uint16_t>(column), pending.anchorRow, closestUnmapped, unmappedDistance);
      if (hit >= 0 && (!hasUnmapped || hitDistance <= unmappedDistance)) {
        moved = hit != cursorIndex;
        cursorIndex = hit;
        provisionalGlyph = SIZE_MAX;
        break;
      }
      if (hasUnmapped) {
        // Search outwards from the row the cursor is leaving. This finds the spatially nearest
        // word without paying to segment the whole cold column first.
        pending.targetColumn = static_cast<uint16_t>(column);
        stillWaiting = true;
        scan.aimAtGlyph(closestUnmapped);
        break;
      }
    }
  }
  // A parked move holds the panel hostage: handleSelectInput() swallows Confirm while one is
  // outstanding, so a wait that cannot complete quickly is indistinguishable from a hang. The
  // column walk above re-aims the scan at its nearest unmapped cell on EVERY tick, and each
  // re-aim rewinds the walk by kMaxLookupChars to re-read context; on a hiragana-dense page,
  // where every position runs the full deinflection probe, the frontier can then sit effectively
  // still (device: scanPos pinned at 36/90 with input dead). Abandon the move instead of waiting
  // for it -- the cursor simply stays where it is, and the reader gets control back.
  if (stillWaiting && millis() - pendingWaitSinceMs > kPendingMoveTimeoutMs) {
    LOG_ERR("WLA", "Column jump abandoned after %u ms; scan frontier too slow", millis() - pendingWaitSinceMs);
    stillWaiting = false;
    moved = false;
  }
  if (!stillWaiting) {
    pending = PendingMove{};
    pendingWaitSinceMs = 0;
  }

  if (pending.kind != PendingMove::Kind::None) {
    return;
  }
  // Only a moved cursor changes what is on screen: select mode paints no hint bar, so a wait
  // starting or ending has nothing to redraw (a repaint here would cost a refresh for nothing).
  if (moved) {
    if (startedAt != 0) LOG_INF("WLA", "Column jump ready after %u ms", millis() - startedAt);
    refreshCursorBoxes();
    requestUpdate();
  }
}

// A provisional cell has not been segmented, and a lookup straight from it takes the longest raw
// match, which can start mid-phrase: な行 out of 奇妙な行動, which the scan splits 奇妙|な|行動.
void EpubReaderWordLookupActivity::settleProvisionalCursor() {
  if (provisionalGlyph >= scan.onPageGlyphCount()) return;
  const size_t glyph = provisionalGlyph;
  // Start up to one window back, so a word that began before the cell is recorded as itself.
  constexpr size_t back = WordSelectionScan::kMaxLookupChars - 1;
  size_t from = glyph > back ? glyph - back : 0;
  while (from < glyph && scan.isGlyphMapped(from)) from++;
  scan.aimAtGlyph(from);
  int word = scan.wordAtOrAfter(glyph);
  while (word < 0 && !scan.isDone()) {
    stepScan(50);
    word = scan.wordAtOrAfter(glyph);
  }
  if (word < 0) return;
  cursorIndex = word;
  provisionalGlyph = SIZE_MAX;
  refreshCursorBoxes();
}

void EpubReaderWordLookupActivity::enterDefinition() {
  settleProvisionalCursor();
  pending = PendingMove{};
  // The definition view paints over the page, so the highlight goes with it. Clearing the record
  // of what is drawn is left to the render task, which owns it: selectPageDrawn = false already
  // routes the next select render through the repaint branch, and that resets it there.
  selectPageDrawn = false;
  initialRenderDone = false;
  // Set BEFORE the mode switch and left alone until performLookup() clears it: render() runs on
  // another task, and a frame landing in the gap would show "No match found" for a word whose
  // lookup has not started yet.
  lookupInFlight = true;
  // Unconditional, deliberately. An earlier version skipped the popup only once scan.isDone(),
  // on the theory that a page still being segmented implies a slow lookup -- it does not. The
  // background scan runs between input polls, never inside the lookup, and a lookup is one
  // dictionary query: ~40ms warm, ~65ms cold including the spx load. So on a freshly opened page
  // every lookup still paid the popup's full refresh for nothing.
  mode = Mode::Definition;
  performLookup();
  // A selection's other words may still match: its walk shows Loading on page 1 until they do.
  const bool selectionPending = !selectCtx.selectionText.empty() && selectionWalk == SelectionWalk::NotStarted;
  if (selectionPending) {
    // Started with the opening lookup, so any later lookup (another word) ends it.
    selectionWalk = SelectionWalk::Running;
    selectionSeen.reserve(MAX_SELECTION_WORDS + 1);
    selectionSpans.reserve(MAX_SELECTION_WORDS);
    // A selection that holds the whole opened word starts after it: page 1 already shows it.
    // One that holds only part of it (バナ of バナナ) is walked from its start.
    if (hasResult) {
      const size_t from = currentAllGlyphIndex();
      std::string surface;
      for (size_t i = from; i < scan.allGlyphs.size() && i < from + static_cast<size_t>(std::max(1, resultMatchLen));
           i++) {
        WordSelectionScan::encodeUtf8(scan.allGlyphs[i].codepoint, surface);
      }
      if (!surface.empty() && selectCtx.selectionText.compare(0, surface.size(), surface) == 0) {
        selectionPos = surface.size();
      }
    }
    if (hasResult) selectionSeen.push_back(resultHeadword);
  }
  if (!hasResult && !selectionPending) {
    mode = Mode::Select;
    noMatchPopupPending.store(true, std::memory_order_release);
    selectPageDrawn = false;
  }
  requestUpdate();
}

void EpubReaderWordLookupActivity::returnToSelect() {
  mode = Mode::Select;
  selectionWalk = SelectionWalk::Done;  // Back or a tap outside ends a selection walk
  selectPageDrawn = false;              // the definition overdrew the page; it has to be painted again
  // The definition view has its own word navigation, so the cursor may have moved while it was up.
  refreshCursorBoxes();
  refreshMarks();
  marksRequested = marksBuilt;  // the repaint draws them
  initialRenderDone = false;
  fastRefreshCount = 0;
  requestUpdate();
}

// Returns false when the activity is finishing or has switched view, so the caller stops touching
// state this tick.
bool EpubReaderWordLookupActivity::handleSelectInput() {
  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    finishCancelled();
    return false;
  }

  // A side button bound to Word Lookup walks the same path as the power-button shortcut: the
  // click that opened this screen looks the highlighted word up, and only the NEXT one, from the
  // definition view, leaves. Two clicks in, one click out -- closing straight from here would
  // make the button that opened word lookup unable to reach a definition at all.
  if (ReaderUtils::wordLookupSideToggle(mappedInput)) {
    // Same parked-move guard as the power click below: looking up the word being left behind
    // would be the wrong entry.
    if (pending.kind == PendingMove::Kind::None || provisionalGlyph != SIZE_MAX) {
      enterDefinition();
      return false;
    }
    return true;
  }
  // Remapped page bindings (side buttons and the power button) step the word cursor here.
  // Returns: the release is theirs, and letting it fall through would let a second binding
  // claim the same press.
  switch (ReaderUtils::lookupPanelStep(mappedInput)) {
    case ReaderUtils::PanelStep::Previous:
      moveSelection(-1);
      return true;
    case ReaderUtils::PanelStep::Next:
      moveSelection(1);
      return true;
    case ReaderUtils::PanelStep::None:
      break;
  }

  // On the page, a short power click SELECTS -- the same thing Look Up does. It is the one button
  // reachable without moving the hand off the side buttons that step words, and this view draws
  // no labels to say so. It only leaves the panel from the definition view (handleDefinitionInput),
  // where a click closes the dictionary outright rather than stepping back to the page.
  if (ReaderUtils::wordLookupPowerClick(mappedInput)) {
    if (pending.kind == PendingMove::Kind::None || provisionalGlyph != SIZE_MAX) {
      enterDefinition();
      return false;
    }
    return true;
  }

  // The panel is entered while Confirm is still held (the reader opens it on a long press), so
  // the release that follows is not a selection -- wait for a fresh press first.
  if (mappedInput.wasPressed(MappedInputManager::Button::Confirm)) confirmPressSeen = true;
  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm) && confirmPressSeen) {
    // Blocked only while a move is parked: the user is waiting to arrive somewhere, and looking
    // up the word they are leaving would be the wrong entry for a wait of a few hundred ms.
    // A page with nothing selectable still opens the definition view, which is where "No match
    // found" (or "Loading..." while the walk runs) lives -- otherwise Confirm would do nothing at
    // all and the page would look broken rather than empty.
    if (pending.kind == PendingMove::Kind::None || provisionalGlyph != SIZE_MAX) {
      enterDefinition();
      return false;
    }
    return true;
  }

  // A tap straight on a word selects it AND looks it up. On a board with no front buttons (X4
  // Pro) the column jumps below are unreachable and Confirm may not exist either, which left the
  // panel openable but not usable (#128). A direct tap needs neither axis: it reaches any word on
  // the page in one gesture. A fingertip is not a stylus: a tap on a particle between two matches
  // or just off a word takes the nearest one within a cell, as the opening hold does
  // (resolveOpenPoint). Further out, or before the page is segmented, the tap is ignored rather
  // than moving the cursor somewhere arbitrary.
  int tapX = 0;
  int tapY = 0;
  if (mappedInput.hasTouch() && mappedInput.wasScreenTapped(tapX, tapY)) {
    int hit = selectableIndexAtPoint(tapX, tapY);
    if (hit < 0 && scan.isDone()) {
      int distance = 0;
      const int nearest = nearestSelectableToPoint(tapX, tapY, distance);
      if (nearest >= 0 && distance <= std::max(1, selectCtx.cellPx)) hit = nearest;
    }
    if (hit >= 0) {
      // Straight to the definition, so the parked-move guard above does not apply: the tap names
      // its own target, so there is no pending arrival whose word would be the wrong entry.
      pending.kind = PendingMove::Kind::None;
      provisionalGlyph = SIZE_MAX;
      cursorIndex = hit;
      refreshCursorBoxes();
      haptic_feedback::touchAction();
      enterDefinition();
      return false;
    }
    return true;
  }

  // Down/Up read on word by word, into the next column (or line) at the end of one, and a hold
  // jumps a whole column. Left/Right press-jump columns on a vertical page and step words on a
  // horizontal one; a hold there jumps too. Every move is reachable from either pair alone, so a
  // board with only side buttons and touch off (Picco) can still reach every word.
  // Columns run right to left, so Left is the next column; lines run top to bottom.
  using Button = MappedInputManager::Button;
  const bool lines = selectCtx.lines;
  const auto read = [this](const Button button, const int delta, const bool pressJumps) {
    switch (ReaderUtils::lookupPress(mappedInput, button)) {
      case ReaderUtils::LookupPress::Press:
        if (pressJumps) {
          jumpColumn(delta);
        } else {
          moveSelection(delta);
        }
        return true;
      case ReaderUtils::LookupPress::Hold:
        jumpColumn(delta);
        return true;
      case ReaderUtils::LookupPress::None:
        break;
    }
    return false;
  };
  // One move per frame, as on the other lookup screens.
  if (read(Button::ScreenDown, 1, false) || read(Button::ScreenUp, -1, false) ||
      read(Button::ScreenLeft, lines ? -1 : 1, !lines)) {
    return true;
  }
  read(Button::ScreenRight, lines ? 1 : -1, !lines);
  return true;
}

int EpubReaderWordLookupActivity::glyphWidth(const WordSelectionScan::GlyphRef& glyph) const {
  return glyph.width != 0 ? glyph.width : selectCtx.cellPx;
}

int EpubReaderWordLookupActivity::buildBoxesFor(const int selectableIndex, HighlightBox* out) const {
  int count = 0;
  if (selectableIndex < 0 || static_cast<size_t>(selectableIndex) >= scan.selectToAllIdx.size()) return 0;

  const size_t start = scan.selectToAllIdx[static_cast<size_t>(selectableIndex)];
  if (start >= scan.onPageGlyphCount()) return 0;

  const size_t span = std::max<size_t>(scan.selectableGlyphs[static_cast<size_t>(selectableIndex)].matchLen, 1);
  // Bounded on the page: a match running into the next page's context has no cells to draw here.
  const size_t end = std::min(start + span, scan.onPageGlyphCount());
  const int cellPx = selectCtx.cellPx;

  size_t i = start;
  while (i < end && count < kMaxHighlightBoxes) {
    const uint16_t column = scan.allGlyphs[i].column;
    size_t j = i + 1;
    while (j < end && scan.allGlyphs[j].column == column) j++;
    const auto& firstCell = scan.allGlyphs[i];
    const auto& lastCell = scan.allGlyphs[j - 1];
    HighlightBox& box = out[count++];
    if (selectCtx.lines) {
      // A run along one line: from its first glyph's left edge to its last one's right edge.
      box.x = static_cast<int16_t>(firstCell.x + selectCtx.marginLeft);
      box.y = static_cast<int16_t>(firstCell.y + selectCtx.marginTop);
      box.w = static_cast<int16_t>(lastCell.x + glyphWidth(lastCell) - firstCell.x);
      box.h = static_cast<int16_t>(cellPx);
      i = j;
      continue;
    }
    const int top = std::min(firstCell.y, lastCell.y) + selectCtx.marginTop;
    const int bottom =
        std::max(firstCell.y + glyphWidth(firstCell), lastCell.y + glyphWidth(lastCell)) + selectCtx.marginTop;
    // Cell-exact, no padding: the cell IS the em box, so the box lands clear of the
    // neighbouring column's ink and of any ruby, which is drawn outside the cell.
    box.x = static_cast<int16_t>(firstCell.x + selectCtx.marginLeft);
    box.y = static_cast<int16_t>(top);
    box.w = static_cast<int16_t>(std::max(glyphWidth(firstCell), glyphWidth(lastCell)));
    box.h = static_cast<int16_t>(bottom - top);
    i = j;
  }
  return count;
}

bool EpubReaderWordLookupActivity::resolveOpenPoint() {
  // A fingertip is not a stylus. Only dictionary-matched spans are selectable here -- unlike
  // English, where every word is -- so a hold that lands on a gutter, on furigana (drawn outside
  // the cell), or on a particle between two matches hits nothing exactly. On the device that was
  // most holds, and they fell back to a cursor in the middle of the page (#278 follow-up).
  int hit = selectableIndexAtPoint(openAtX, openAtY);
  bool openDefinition = hit >= 0;
  if (hit < 0) {
    // Snap only once the cells around the hold are mapped: before that, the word the finger is
    // really on may simply not be segmented yet, and snapping would pick its already-mapped
    // neighbour. The rest of the page can still be cold -- waiting for all of it was the whole
    // hold-to-definition delay on a slow card.
    if (!scan.isDone() && !heldNeighbourhoodMapped()) return false;
    int distance = 0;
    hit = nearestSelectableToPoint(openAtX, openAtY, distance);
    // Nothing selectable on the page at all: leave the panel where the caller put it.
    if (hit < 0) {
      openAtX = -1;
      openAtY = -1;
      return false;
    }
    // Within about a character of a word the intent is unambiguous, so look it up. Further out
    // (a margin, a blank line), put the cursor on the nearest word WITHOUT opening it, so the
    // reader sees where the hold landed and one tap finishes the job -- never the page middle.
    openDefinition = distance <= std::max(1, selectCtx.cellPx);
  }
  openAtX = -1;
  openAtY = -1;
  if (!openDefinition) {
    pending.kind = PendingMove::Kind::None;
    provisionalGlyph = SIZE_MAX;
    cursorIndex = hit;
    refreshCursorBoxes();
    requestUpdate();
    return true;
  }
  // Same as a tap in select mode: the point names its target, so no parked move can be holding
  // a different word that a lookup would wrongly read.
  pending.kind = PendingMove::Kind::None;
  provisionalGlyph = SIZE_MAX;
  cursorIndex = hit;
  refreshCursorBoxes();
  enterDefinition();
  return true;
}

bool EpubReaderWordLookupActivity::nearestGlyphToPoint(const int x, const int y, size_t& outGlyph) const {
  const int cellPx = selectCtx.cellPx;
  int bestDistance = INT_MAX;
  size_t best = SIZE_MAX;
  for (size_t i = 0; i < scan.onPageGlyphCount(); i++) {
    const auto& g = scan.allGlyphs[i];
    const int bx = g.x + selectCtx.marginLeft;
    const int by = g.y + selectCtx.marginTop;
    const int bw = glyphWidth(g);
    const int bh = selectCtx.lines ? cellPx : bw;  // a vertical cell is square at its own size
    const int dx = x < bx ? bx - x : (x >= bx + bw ? x - (bx + bw - 1) : 0);
    const int dy = y < by ? by - y : (y >= by + bh ? y - (by + bh - 1) : 0);
    const int distance = std::max(dx, dy);
    if (distance < bestDistance) {
      bestDistance = distance;
      best = i;
    }
  }
  if (best == SIZE_MAX) return false;
  outGlyph = best;
  return true;
}

bool EpubReaderWordLookupActivity::heldNeighbourhoodMapped() const {
  if (openAimGlyph == SIZE_MAX || openAimGlyph >= scan.onPageGlyphCount()) return false;
  const uint16_t column = scan.allGlyphs[openAimGlyph].column;
  const size_t reach = static_cast<size_t>(WordSelectionScan::kMaxLookupChars);
  const size_t end = std::min(scan.onPageGlyphCount(), openAimGlyph + reach + 1);
  for (size_t i = openAimGlyph; i < end; i++) {
    if (scan.allGlyphs[i].column != column) break;
    if (!scan.isGlyphMapped(i)) return false;
  }
  return true;
}

int EpubReaderWordLookupActivity::nearestSelectableToPoint(const int x, const int y, int& outDistance) const {
  // Same boxes as the hit test and the highlight (buildBoxesFor), measured as the gap from the
  // point to the nearest edge -- 0 inside. Chebyshev rather than Euclidean: the cell grid is
  // square, and "within one cell" should mean the same thing along a column and across one.
  HighlightBox boxes[kMaxHighlightBoxes];
  int best = -1;
  int bestDistance = INT_MAX;
  const int total = static_cast<int>(scan.selectToAllIdx.size());
  for (int idx = 0; idx < total; idx++) {
    const int count = buildBoxesFor(idx, boxes);
    for (int b = 0; b < count; b++) {
      const HighlightBox& box = boxes[b];
      const int dx = x < box.x ? box.x - x : (x >= box.x + box.w ? x - (box.x + box.w - 1) : 0);
      const int dy = y < box.y ? box.y - y : (y >= box.y + box.h ? y - (box.y + box.h - 1) : 0);
      const int distance = std::max(dx, dy);
      if (distance < bestDistance) {
        bestDistance = distance;
        best = idx;
      }
    }
  }
  outDistance = bestDistance;
  return best;
}

int EpubReaderWordLookupActivity::selectableIndexAtPoint(const int x, const int y) const {
  // Linear over the page's selectable words, rebuilding each candidate's boxes through
  // buildBoxesFor so the hit test and the drawn highlight can never disagree. A few hundred
  // iterations of integer compares is nothing against the e-ink refresh a tap triggers.
  HighlightBox boxes[kMaxHighlightBoxes];
  const int total = static_cast<int>(scan.selectToAllIdx.size());
  for (int idx = 0; idx < total; idx++) {
    const int count = buildBoxesFor(idx, boxes);
    for (int b = 0; b < count; b++) {
      const HighlightBox& box = boxes[b];
      if (x >= box.x && x < box.x + box.w && y >= box.y && y < box.y + box.h) return idx;
    }
  }
  return -1;
}

void EpubReaderWordLookupActivity::refreshCursorBoxes() {
  // Built in locals first: the scan reads below are the slow part, and the render task must never
  // observe a half-built set. Only the publish at the end runs with the render task locked out.
  HighlightBox boxes[kMaxHighlightBoxes];
  int count = 0;
  if (provisionalGlyph < scan.onPageGlyphCount()) {
    const auto& glyph = scan.allGlyphs[provisionalGlyph];
    boxes[0] =
        HighlightBox{static_cast<int16_t>(glyph.x + selectCtx.marginLeft),
                     static_cast<int16_t>(glyph.y + selectCtx.marginTop), static_cast<int16_t>(glyphWidth(glyph)),
                     static_cast<int16_t>(selectCtx.lines ? selectCtx.cellPx : glyphWidth(glyph))};
    count = 1;
  } else {
    count = buildBoxesFor(cursorIndex, boxes);
  }

  // Publish as one unit. The critical section spans a ~32-byte copy, which is what it takes to
  // stop the render task from pairing this move's count with the previous move's rectangles.
  portENTER_CRITICAL(&boxMux);
  for (int i = 0; i < count; i++) cursorBoxes[i] = boxes[i];
  cursorBoxCount = count;
  portEXIT_CRITICAL(&boxMux);
  // The definition card steps aside from the word and its handles (touch boards, which have them).
  if (mappedInput.hasTouch() && count > 0) {
    LookupClipHandles handles;
    handles.set(Rect{boxes[0].x, boxes[0].y, boxes[0].w, boxes[0].h},
                Rect{boxes[count - 1].x, boxes[count - 1].y, boxes[count - 1].w, boxes[count - 1].h}, !selectCtx.lines);
    DictionaryPanel::setAvoid(handles.band(renderer));
  }
}

void EpubReaderWordLookupActivity::refreshMarks() {
  if (!SETTINGS.lookupWordMarks || marksUnavailable || mode != Mode::Select || !selectCtx.valid()) return;
  if (!marks) {
    // Every mark covers at least one cell of the page, so the page's cell count bounds them.
    const int capacity = static_cast<int>(std::min<size_t>(scan.onPageGlyphCount(), kMaxMarks));
    if (capacity == 0) return;
    const uint32_t bytes = static_cast<uint32_t>(capacity) * sizeof(HighlightBox);
    if (ESP.getMaxAllocHeap() < bytes + kMarksHeapFloor) {
      LOG_INF("WLA", "Word marks skipped: maxAlloc=%u", ESP.getMaxAllocHeap());
      marksUnavailable = true;
      return;
    }
    marks = makeUniqueNoThrow<HighlightBox[]>(static_cast<size_t>(capacity));
    if (!marks) {
      LOG_ERR("WLA", "OOM: word marks (%u bytes)", bytes);
      marksUnavailable = true;
      return;
    }
    marksCapacity = capacity;
  }
  const int before = marksBuilt;
  HighlightBox boxes[kMaxHighlightBoxes];
  while (markedWords < scan.selectableGlyphs.size() && marksBuilt < marksCapacity) {
    const int n = buildBoxesFor(static_cast<int>(markedWords), boxes);
    for (int i = 0; i < n && marksBuilt < marksCapacity; i++) {
      const HighlightBox& b = boxes[i];
      HighlightBox& mark = marks[marksBuilt++];
      // Inset at both ends, so two words side by side keep a gap between their lines.
      if (selectCtx.lines) {
        const int16_t inset = b.w > 2 * kMarkInset ? kMarkInset : 0;
        mark = HighlightBox{static_cast<int16_t>(b.x + inset), static_cast<int16_t>(b.y + b.h + 1),
                            static_cast<int16_t>(b.w - 2 * inset), 2};
      } else {
        // Left of the column: its furigana sits on the right.
        const int16_t inset = b.h > 2 * kMarkInset ? kMarkInset : 0;
        mark = HighlightBox{static_cast<int16_t>(b.x - 3), static_cast<int16_t>(b.y + inset), 2,
                            static_cast<int16_t>(b.h - 2 * inset)};
      }
    }
    markedWords++;
  }
  if (marksBuilt == before) return;
  portENTER_CRITICAL(&boxMux);
  markCount = marksBuilt;
  portEXIT_CRITICAL(&boxMux);
}

void EpubReaderWordLookupActivity::resetMarks() {
  if (!marks) return;
  const bool hadMarks = marksBuilt > 0;
  markedWords = 0;
  marksBuilt = 0;
  marksRequested = 0;
  portENTER_CRITICAL(&boxMux);
  markCount = 0;
  portEXIT_CRITICAL(&boxMux);
  // Marks for words the rescan may not find again are on the page.
  if (hadMarks) selectPageDrawn = false;
}

void EpubReaderWordLookupActivity::drawMarks() {
  if (!marks) return;
  portENTER_CRITICAL(&boxMux);
  const int count = markCount;
  portEXIT_CRITICAL(&boxMux);
  for (int i = 0; i < count; i++) renderer.fillRect(marks[i].x, marks[i].y, marks[i].w, marks[i].h, true);
}

void EpubReaderWordLookupActivity::invertBoxes(const HighlightBox* boxes, const int count) const {
  for (int i = 0; i < count; i++) renderer.invertRect(boxes[i].x, boxes[i].y, boxes[i].w, boxes[i].h);
}

void EpubReaderWordLookupActivity::renderSelect() {
  const bool repaint = !selectPageDrawn;
  if (repaint) {
    renderer.clearScreen();
    // Only count the page as drawn when it actually was: a failed repaint (slot not re-faultable
    // under low heap) would otherwise stick a blank frame for the rest of the panel's life, with
    // the cursor XOR-ing over emptiness. Leaving the flag clear retries on the next render.
    const bool drew = selectCtx.repaintPage && selectCtx.repaintPage(selectCtx.repaintCtx);
    drawnBoxCount = 0;  // the repaint took the old highlight with it
    selectPageDrawn = drew;
    pageBehindCard = drew;
    if (!drew) {
      // The page could not be drawn. Drawing the cursor now would XOR it onto a cleared screen --
      // the blank frame with a floating highlight this flag exists to avoid. Leave the frame
      // unflushed and retry on the next render, when the slot may be faultable again.
      return;
    }
  } else if (drawnBoxCount > 0) {
    invertBoxes(drawnBoxes, drawnBoxCount);  // erase: inverting again restores what was under it
    drawnBoxCount = 0;
  }
  // With no cursor inverted, so a mark never lands inside a box and gets flipped by its erase.
  drawMarks();

  // No hint bar here. Vertical text is full-bleed -- the reader's page already occupies the
  // bottom band -- so painting hints over it hides the last line of every column. The panel is
  // drawn ON the page precisely so the text stays readable, and a label bar undoes that. The
  // buttons are unchanged and documented in USER_GUIDE 6.2; only the on-screen labels are gone.
  // Hints are still drawn in the definition view, which owns its whole screen.

  // Take the whole set in one go, count included, and draw only from the copy: reading the count
  // a second time could pair it with rectangles this render never copied, XOR-ing a stale box
  // onto the page. drawnBoxes is what the erase above will undo, so it must be exactly this.
  portENTER_CRITICAL(&boxMux);
  const int count = cursorBoxCount;
  for (int i = 0; i < count; i++) drawnBoxes[i] = cursorBoxes[i];
  portEXIT_CRITICAL(&boxMux);
  drawnBoxCount = count;
  invertBoxes(drawnBoxes, drawnBoxCount);

  if (repaint) {
    // Coming back from the definition view. A HALF here scrubs any ghost it left, but it is a
    // 1.7s black flash on every close against the 0.5s FAST that opened it, which reads as the
    // panel breaking rather than closing. Take the FAST and let the interval below scrub.
    renderer.displayBuffer(HalDisplay::FAST_REFRESH);
    fastRefreshCount = 0;
    return;
  }
  fastRefreshCount++;
  if (fastRefreshCount >= kFullRefreshInterval) {
    renderer.displayBuffer(HalDisplay::HALF_REFRESH);
    fastRefreshCount = 0;
  } else {
    renderer.displayBuffer(HalDisplay::FAST_REFRESH);
  }
}

size_t EpubReaderWordLookupActivity::currentAllGlyphIndex() const {
  if (provisionalGlyph < scan.onPageGlyphCount()) return provisionalGlyph;
  if (cursorIndex < 0 || static_cast<size_t>(cursorIndex) >= scan.selectToAllIdx.size()) return SIZE_MAX;
  return scan.selectToAllIdx[static_cast<size_t>(cursorIndex)];
}

std::string EpubReaderWordLookupActivity::miningSentence() const {
  const size_t start = currentAllGlyphIndex();
  const size_t onPage = scan.onPageGlyphCount();
  if (start >= onPage) return {};
  const auto& glyphs = scan.allGlyphs;
  const uint32_t paragraph = glyphs[start].paragraphIndex;
  const size_t cap = sentencemining::MAX_SENTENCE_CODEPOINTS;

  // Back to the start of the paragraph, at most one sentence cap away: sentenceHtml() cuts at
  // the previous sentence end inside what it is given.
  size_t from = start;
  while (from > 0 && start - from < cap && glyphs[from - 1].paragraphIndex == paragraph) --from;
  std::string before;
  before.reserve((start - from) * 3);
  for (size_t i = from; i < start; ++i) WordSelectionScan::encodeUtf8(glyphs[i].codepoint, before);

  // The word as it stands in the text (the match's cells), which the card shows in bold.
  const size_t wordEnd = std::min(onPage, start + static_cast<size_t>(std::max(1, resultMatchLen)));
  std::string word;
  for (size_t i = start; i < wordEnd; ++i) WordSelectionScan::encodeUtf8(glyphs[i].codepoint, word);

  // Forward to the page end or the paragraph end.
  std::string after;
  size_t i = wordEnd;
  bool paragraphEnded = false;
  for (; i < onPage && i - wordEnd < cap; ++i) {
    if (glyphs[i].paragraphIndex != paragraph) {
      paragraphEnded = true;
      break;
    }
    WordSelectionScan::encodeUtf8(glyphs[i].codepoint, after);
  }
  // Ran off the bottom of the page mid-sentence: finish it from the next page's text.
  if (!paragraphEnded && i >= onPage && !sentencemining::hasSentenceEnd(after)) after += mining_.nextPageText;
  return sentencemining::sentenceHtml(before, word, after);
}

std::string EpubReaderWordLookupActivity::buildLookupText() const {
  std::string text;
  const size_t allStart = currentAllGlyphIndex();
  if (allStart >= scan.allGlyphs.size()) return text;
  const uint32_t paraIdx = scan.allGlyphs[allStart].paragraphIndex;
  int charCount = 0;
  // A provisional (not yet scanned) glyph has no word of its own: full window, longest match.
  const int limit = provisionalGlyph < scan.onPageGlyphCount() || cursorIndex < 0
                        ? WordSelectionScan::kMaxLookupChars
                        : scan.lookupCharLimit(static_cast<size_t>(cursorIndex));

  // Leading digits have a budget of their own, so a long number (12345678年) still brings its
  // counter into the window. Run segmentation (Chinese) sizes its window by the span instead.
  static constexpr int kMaxDigits = 16;
  int digits = 0;
  bool inDigits = !scan.usesRunSegmentation();
  for (size_t i = allStart; i < scan.allGlyphs.size() && charCount < limit; i++) {
    const auto& g = scan.allGlyphs[i];
    if (g.paragraphIndex != paraIdx) break;
    const bool digit = (g.codepoint >= '0' && g.codepoint <= '9') || (g.codepoint >= 0xFF10 && g.codepoint <= 0xFF19);
    inDigits = inDigits && digit && digits < kMaxDigits;
    WordSelectionScan::encodeUtf8(g.codepoint, text);
    if (inDigits) {
      digits++;
    } else {
      charCount++;
    }
  }
  return text;
}

void EpubReaderWordLookupActivity::readAsCounter(const std::string& digits, const std::string& counter) {
  // After a number the counter sense is meant (月 がつ, not the noun つき): move the best entry to
  // the front -- one read as the counter (本 ほん, not もと; 年 ねん, not the poetic とせ), else
  // one tagged as a counter, else one tagged as a suffix.
  static constexpr char kEntrySep[] = "\n\n---\n";
  static constexpr char kOpenBracket[] = "\xe3\x80\x90";  // 【
  const char* plain = CounterReading::plainReading(counter);
  const auto rank = [&](const size_t start, const size_t stop) {
    const size_t head = std::min(stop, start + 96);
    const std::string_view tags(resultDefinition.data() + start, head - start);
    if (plain && resultDefinition.compare(start, sizeof(kOpenBracket) - 1, kOpenBracket) == 0) {
      const size_t len = std::strlen(plain);
      const size_t at = start + sizeof(kOpenBracket) - 1;
      if (resultDefinition.compare(at, len, plain) == 0 && resultDefinition.compare(at + len, 3, "\xe3\x80\x91") == 0) {
        return 3;
      }
    }
    if (tags.find("[counter]") != std::string_view::npos) return 2;
    if (tags.find("[suffix]") != std::string_view::npos) return 1;
    return 0;
  };
  size_t bestAt = std::string::npos, bestStart = 0, bestStop = 0;
  int bestRank = rank(0, std::min(resultDefinition.find(kEntrySep), resultDefinition.size()));
  for (size_t at = resultDefinition.find(kEntrySep); at != std::string::npos;) {
    const size_t start = at + sizeof(kEntrySep) - 1;
    const size_t end = resultDefinition.find(kEntrySep, start);
    const size_t stop = end == std::string::npos ? resultDefinition.size() : end;
    const int r = rank(start, stop);
    if (r > bestRank) {
      bestRank = r;
      bestAt = at;
      bestStart = start;
      bestStop = stop;
    }
    at = end;
  }
  if (bestAt != std::string::npos) {
    // Rotated in place: an entry can run to 16 KB, and a copy is an unguarded allocation.
    // [0, at) sep entry -> entry [0, at) sep -> entry sep [0, at).
    const size_t entryLen = bestStop - bestStart;
    const auto begin = resultDefinition.begin();
    std::rotate(begin, begin + bestStart, begin + bestStop);
    std::rotate(begin + entryLen, begin + entryLen + bestAt, begin + bestStop);
  }

  // A counter outside CounterReading's table keeps the dictionary's reading.
  uint64_t number = 0;
  std::string reading;
  if (!CounterReading::parseNumber(digits, number) || !CounterReading::read(number, counter, reading)) return;

  // The entry's own reading is the counter alone (がつ); show the whole number's (ろくがつ).
  static constexpr char kOpen[] = "\xe3\x80\x90";   // 【
  static constexpr char kClose[] = "\xe3\x80\x91";  // 】
  std::string line = kOpen;
  line += reading;
  line += kClose;
  if (resultDefinition.compare(0, sizeof(kOpen) - 1, kOpen) == 0) {
    const size_t close = resultDefinition.find(kClose);
    if (close != std::string::npos) {
      resultDefinition.replace(0, close + sizeof(kClose) - 1, line);
      return;
    }
  }
  line += "\n\n";
  resultDefinition.insert(0, line);
}

namespace {
// Books often put ruby on one kanji of a compound in its own element (罪 of 罪悪感 as ざい), so
// a single-kanji glossary reading says nothing about that kanji on its own.
bool isGlossaryWord(const std::string& surface) {
  int chars = 0;
  for (const char c : surface) {
    if ((static_cast<unsigned char>(c) & 0xC0) != 0x80) chars++;
  }
  return chars >= 2;
}

// Before an honorific the word is a name (満さん), and the book's reading of even a single kanji
// is that name's reading (みつる), not a fragment of a compound.
bool followedByHonorific(const std::string& text, const size_t at) {
  static constexpr const char* kHonorifics[] = {"さん", "くん", "ちゃん", "さま", "様", "氏", "君"};
  for (const char* h : kHonorifics) {
    if (text.compare(at, std::strlen(h), h) == 0) return true;
  }
  return false;
}
}  // namespace

void EpubReaderWordLookupActivity::prependBookReading(const std::string& surface, const bool name) {
  if (bookCachePath.empty() || (!name && !isGlossaryWord(surface))) return;
  std::string readings;
  if (!RubyGlossary::lookup(bookCachePath, surface, readings)) return;
  std::string line = tr(STR_IN_THIS_BOOK);
  line += ' ';
  line += readings;
  // Blank line: DefinitionText::drawWrapped renders an empty line as a half-line gap,
  // visually separating the book reading from the dictionary entry below it.
  line += "\n\n";
  resultDefinition = line + resultDefinition;
}

void EpubReaderWordLookupActivity::promoteBookReading(const std::string& surface, const bool name) {
  static constexpr char kEntrySep[] = "\n\n---\n";
  static constexpr char kOpen[] = "\xe3\x80\x90";  // 【
  if (bookCachePath.empty() || resultDefinition.find(kEntrySep) == std::string::npos) return;
  std::string reading;
  if ((!name && !isGlossaryWord(surface)) || !RubyGlossary::lookup(bookCachePath, surface, reading)) {
    // Verbs and adjectives carry ruby on the kanji only (見舞 of 見舞う): try the leading kanji.
    size_t kanjiEnd = 0;
    while (kanjiEnd + 3 <= surface.size()) {
      const auto c0 = static_cast<unsigned char>(surface[kanjiEnd]);
      if ((c0 & 0xF0) != 0xE0) break;
      const uint32_t cp = ((c0 & 0x0Fu) << 12) | ((static_cast<unsigned char>(surface[kanjiEnd + 1]) & 0x3Fu) << 6) |
                          (static_cast<unsigned char>(surface[kanjiEnd + 2]) & 0x3Fu);
      if (!WordSelectionScan::isCJK(cp)) break;
      kanjiEnd += 3;
    }
    if (kanjiEnd < 6 || kanjiEnd >= surface.size()) return;  // two kanji at least
    if (!RubyGlossary::lookup(bookCachePath, surface.substr(0, kanjiEnd), reading)) return;
  }
  if (reading.find("\xE3\x83\xBB") != std::string::npos) return;  // several readings: nothing to prefer
  promoteEntryReading(reading);
}

namespace {
// Kana compared as a reader hears it: katakana as hiragana, small kana as full-size. Books often
// print furigana with full-size small kana (きようべん for きょうべん).
uint32_t foldKana(uint32_t cp) {
  if (cp >= 0x30A1 && cp <= 0x30F6) cp -= 0x60;  // katakana -> hiragana
  switch (cp) {
    case 0x3041:
    case 0x3043:
    case 0x3045:
    case 0x3047:
    case 0x3049:  // ぁぃぅぇぉ
    case 0x3063:  // っ
    case 0x3083:
    case 0x3085:
    case 0x3087:  // ゃゅょ
    case 0x308E:  // ゎ
      return cp + 1;
    default:
      return cp;
  }
}

// True when the text at `at` in `s` begins with `prefix`; with `fold`, kana compare folded.
bool startsWithKana(const std::string& s, size_t at, const std::string_view prefix, const bool fold) {
  size_t p = 0;
  while (p < prefix.size()) {
    if (at >= s.size()) return false;
    const uint32_t a = utf8DecodeAt(s, at);
    const uint32_t b = utf8DecodeAt(prefix, p);
    if (fold ? foldKana(a) != foldKana(b) : a != b) return false;
  }
  return true;
}

bool isKana(const uint32_t cp) { return cp >= 0x3041 && cp <= 0x30FA; }

// A reading assembled from a page's furigana, in a fixed buffer: built during lookup, after the
// definition has taken its share of the heap.
struct PageReading {
  char bytes[96];
  size_t size = 0;
  bool overflow = false;

  void append(const std::string_view text) {
    if (size + text.size() > sizeof(bytes)) {
      overflow = true;
      return;
    }
    memcpy(bytes + size, text.data(), text.size());
    size += text.size();
  }
  void append(const uint32_t cp) {
    std::string utf8;  // at most 4 bytes: stays in the small-string buffer
    WordSelectionScan::encodeUtf8(cp, utf8);
    append(std::string_view(utf8));
  }
  // The last codepoint, removed when it equals `cp` kana-folded.
  bool popIf(const uint32_t cp) {
    size_t start = size;
    while (start > 0 && (static_cast<unsigned char>(bytes[start - 1]) & 0xC0) == 0x80) start--;
    if (start <= 1) return false;  // keep at least one character
    start--;
    size_t at = start;
    if (foldKana(utf8DecodeAt(view(), at)) != foldKana(cp)) return false;
    size = start;
    return true;
  }
  std::string_view view() const { return {bytes, size}; }
};
}  // namespace

bool EpubReaderWordLookupActivity::promoteEntryReading(const std::string_view reading) {
  static constexpr char kEntrySep[] = "\n\n---\n";
  static constexpr char kOpen[] = "\xe3\x80\x90";  // 【
  if (reading.empty()) return false;
  // Exact kana first, so ねっき on the page is not taken by ねつき; folded second, for books that
  // print small kana full-size.
  for (const bool fold : {false, true}) {
    const auto readsAs = [&](const size_t at) {
      return resultDefinition.compare(at, sizeof(kOpen) - 1, kOpen) == 0 &&
             startsWithKana(resultDefinition, at + sizeof(kOpen) - 1, reading, fold);
    };
    if (readsAs(0)) return true;
    for (size_t at = resultDefinition.find(kEntrySep); at != std::string::npos;) {
      const size_t start = at + sizeof(kEntrySep) - 1;
      const size_t end = resultDefinition.find(kEntrySep, start);
      if (readsAs(start)) {
        // Rotated in place: a definition can run to 16 KB, and a copy of it is an unguarded
        // allocation on a fragmented heap. [0, at) sep entry -> entry [0, at) sep -> entry sep [0, at).
        const size_t stop = end == std::string::npos ? resultDefinition.size() : end;
        const size_t entryLen = stop - start;
        const auto begin = resultDefinition.begin();
        std::rotate(begin, begin + start, begin + stop);
        std::rotate(begin + entryLen, begin + entryLen + at, begin + stop);
        return true;
      }
      at = end;
    }
  }
  return false;
}

bool EpubReaderWordLookupActivity::promotePageReading(const size_t start, const size_t chars) {
  // The furigana printed over the matched glyphs, up to the last annotated one: や for 止めて,
  // みなも for 水面. Kana outside any annotation is okurigana and joins the reading; kana under
  // one is already in it. A kanji with no furigana means the page does not annotate this word.
  PageReading reading;
  pageFurigana.clear();
  size_t readingEnd = 0;
  size_t lastAnnotated = start;
  bool annotated = false;
  const size_t end = std::min(start + chars, scan.onPageGlyphCount());
  for (size_t i = start; i < end; i++) {
    const uint32_t cp = scan.allGlyphs[i].codepoint;
    const uint16_t ruby = scan.allGlyphs[i].ruby;
    if (const std::string* text = scan.rubyAt(i)) {
      reading.append(std::string_view(*text));
      // The ruby's base: this glyph and the glyphs it covers.
      std::string base;
      WordSelectionScan::encodeUtf8(cp, base);
      for (size_t j = i + 1; j < end && scan.allGlyphs[j].ruby == WordSelectionScan::kRubyCovered; j++) {
        WordSelectionScan::encodeUtf8(scan.allGlyphs[j].codepoint, base);
      }
      furigana::appendRuby(pageFurigana, base, *text);
    } else if (ruby != WordSelectionScan::kRubyCovered) {  // covered glyphs are in the reading already
      if (WordSelectionScan::isCJK(cp)) {
        pageFurigana.clear();
        return false;
      }
      reading.append(cp);  // okurigana between annotated kanji
      WordSelectionScan::encodeUtf8(cp, pageFurigana);
      continue;
    }
    annotated = true;
    readingEnd = reading.size;
    lastAnnotated = i;
  }
  if (!annotated || reading.overflow) {
    pageFurigana.clear();
    return false;
  }
  reading.size = readingEnd;
  // Okurigana inside the annotation (止めて/やめて) is inflected; the dictionary lists the stem's
  // reading before its own ending, so drop the kana the annotation shares with the page text.
  for (size_t i = lastAnnotated + 1; i-- > start;) {
    const uint32_t cp = scan.allGlyphs[i].codepoint;
    if (!isKana(cp) || !reading.popIf(cp)) break;
  }
  return promoteEntryReading(reading.view());
}

void EpubReaderWordLookupActivity::performLookup() {
  // Hold the rendering mutex while the result strings are rebuilt: the render task wraps and
  // draws resultDefinition/resultHeadword CONCURRENTLY on its own task, and mutating them
  // mid-render tears the string under the renderer -- confirmed crash_report: out_of_range
  // abort inside DefinitionText::drawWrapped when navigation triggered a lookup during a slow
  // (multi-second) e-ink refresh. The lock briefly delays one render; requestUpdate() then
  // redraws with the fresh result.
  RenderLock lock;
  // Mid-session self-heal: the open-time check can't help when the heap degrades DURING a long
  // navigation session (font glyphs loaded per rendered definition accumulate; a crash_report
  // showed the definition read inside DictIndex aborting after renders had slowed from 1.2s to
  // 6.3s as the heap ran down). Same release as at open; fonts reload lazily.
  // Reading a definition and drawing it never need memory at the same moment: the read needs one
  // contiguous block for the entry text, the draw needs the glyph buffers, and they are strictly
  // sequential. Holding both is what oversubscribes the heap -- maxAlloc reaching ~4KB, at which
  // point the dictionary cannot allocate its own entries and drops them ("Skipping entry
  // (928 bytes, maxAlloc=4084)"), i.e. the reader silently loses part of the definition.
  //
  // So hand the decompressed glyph data back before every read -- but ONLY the decompressor's own
  // buffers (the page slots and the 16KB hot group), which the render re-prewarms on every
  // definition anyway, as the log's "Prewarm:" lines show.
  //
  // Deliberately NOT FontCacheManager::clearCache(), which also calls SdCardFont::clearCache()
  // and through it resetStyleMiniData(), dropping each style's 24-27KB mini-bitmap arena. That
  // merely moves the shortage: the read gains the space and the render then fails to get it back
  // ("Failed to allocate mini bitmap (26737 bytes)"), trading dropped dictionary entries for
  // dropped glyphs. And not releaseAllFontMemory() either, which additionally wipes the advance
  // and kern measurements and costs ~250ms of SD re-reads per definition.
  if (auto* fcm = renderer.getFontCacheManager()) {
    if (auto* fd = fcm->getDecompressor()) fd->clearCache();
  }
  // Signals render() to show "Loading..." instead of "No match found" while the lookup below
  // runs -- fast navigation otherwise briefly flashes the no-match text in the window between
  // clearing the previous result and the next lookup (~100-300ms) completing.
  lookupInFlight = true;
  // Another word is being looked up: the selection's pages belonged to the one before.
  if (selectionWalk != SelectionWalk::NotStarted) {
    RenderLock lock;
    selectionWalk = SelectionWalk::Done;
    selectionSpans.clear();
  }
  DictIndex::consumeHeapLimited();  // drop any stale flag from an earlier lookup
  performLookupImpl();
  // A definition that was FOUND and then dropped for want of heap is a transient failure, not an
  // answer -- rendering it as an empty definition (or "No match found") states something untrue
  // about the word. Free the font caches, which are the largest reclaimable block here, and ask
  // once more; only a second failure is reported, and then as low memory rather than no match.
  // Already holding the render lock, so release directly rather than via reclaimFontHeap().
  if (DictIndex::consumeHeapLimited() && (!hasResult || resultDefinition.empty())) {
    LOG_INF("WLA", "Definition dropped for heap (maxAlloc=%u); releasing fonts and retrying", ESP.getMaxAllocHeap());
    if (auto* fcm = renderer.getFontCacheManager()) fcm->releaseAllFontMemory();
    performLookupImpl();
    lowMemoryResult = DictIndex::consumeHeapLimited() && (!hasResult || resultDefinition.empty());
    lastLookupHeapLimited = true;
    if (lowMemoryResult)
      LOG_ERR("WLA", "Definition still unloadable after reclaim (maxAlloc=%u)", ESP.getMaxAllocHeap());
  } else {
    lowMemoryResult = false;
    lastLookupHeapLimited = false;
  }
  if (hasResult) lookupCounter.count(resultHeadword);
  lookupInFlight = false;
}

void EpubReaderWordLookupActivity::performLookupImpl() {
  hasResult = false;
  hasGrammar = false;
  grammarFirst = false;
  promotedGrammarLen = 0;
  grammarHeadword.clear();
  grammarDefinition.clear();
  resultHeadword.clear();
  resultDefinition.clear();
  resultReading.clear();
  resultFurigana.clear();
  pageFurigana.clear();
  resultGrammar.clear();
  resultSource = nullptr;
  resultDict = 0;
  resultDictionaryLabel.clear();
  sectionText.clear();
  sectionLabel.clear();
  sectionReading.clear();
  sectionFurigana.clear();
  sectionGrammar.clear();
  sectionKind.clear();
  sectionHead.clear();
  retainedPrefixHead.clear();
  currentSection = 0;
  resultMatchLen = 0;
  scrollOffset = 0;

  std::string text = buildLookupText();
  if (text.empty()) return;

  // If the text starts with digits (2年, １５人), look up the counter/word that
  // follows and show the digits as a prefix so the reading is clear (2年).
  std::string digitPrefix;
  {
    size_t b = 0;
    while (b < text.size()) {
      auto c = static_cast<unsigned char>(text[b]);
      if (c >= '0' && c <= '9') {
        digitPrefix.push_back(static_cast<char>(c));
        b += 1;
      } else if (c == 0xEF && b + 2 < text.size() && static_cast<unsigned char>(text[b + 1]) == 0xBC &&
                 static_cast<unsigned char>(text[b + 2]) >= 0x90 && static_cast<unsigned char>(text[b + 2]) <= 0x99) {
        // Fullwidth digit ０-９ (U+FF10–U+FF19)
        digitPrefix.append(text, b, 3);
        b += 3;
      } else {
        break;
      }
    }
    if (b > 0 && b < text.size()) {
      text = text.substr(b);  // look up the part after the digits
    } else {
      digitPrefix.clear();  // nothing after digits, or no digits
    }
  }

  // Fictional katakana name + honorific (ヘムレンさん): if the dictionary only covers a prefix of
  // the name (ヘム) or nothing, show the whole katakana run instead. It has no dictionary entry,
  // so the definition body stays empty -- but it reads as one name rather than "heme". Dictionary
  // names (スナフキン) cover the whole run, so this branch doesn't fire for them.
  const size_t nameRun = WordSelectionScan::katakanaNameRunBeforeHonorific(text);
  if (nameRun >= 2) {
    WordLookupResult nr;
    int nrChars = 0;
    if (WordLookup::lookup(text, 0, nr)) {
      size_t pos = 0;
      while (pos < nr.matchLength && pos < text.size()) {
        pos += utf8CharLength(static_cast<unsigned char>(text[pos]));
        nrChars++;
      }
    }
    if (static_cast<int>(nameRun) > nrChars) {
      size_t nb = 0;
      int nc = 0;
      while (nb < text.size() && nc < static_cast<int>(nameRun)) {
        nb += utf8CharLength(static_cast<unsigned char>(text[nb]));
        nc++;
      }
      hasResult = true;
      resultHeadword = digitPrefix + text.substr(0, nb);
      resultDefinition = tr(STR_LOOKUP_NAME);  // no dictionary entry -- label it as a name
      resultDict = DictIndex::DICT_NAMES;
      resultSource = dictsource::name(resultDict);
      resultMatchLen = static_cast<int>(nameRun);
      // Names are the glossary's prime case: the book's own furigana is often the ONLY
      // source for a name's reading.
      prependBookReading(text.substr(0, nb));
      requestUpdate();  // this early return would otherwise skip the requestUpdate() at the end,
                        // leaving the name un-rendered (screen keeps the previous word -> looks skipped)
      return;
    }
  }

  // A number's counter is read from CounterReading's table, also where the dictionary stops short
  // of it (3日目, 5万円). A Latin-script unit is looked up by its katakana word (km -> キロメートル).
  const auto charCount = [](const std::string& s) {
    int n = 0;
    for (const char c : s) n += (static_cast<unsigned char>(c) & 0xC0) != 0x80;
    return n;
  };
  // Japanese only: Chinese and Cantonese read 3名 by their own dictionaries.
  const bool japanese = std::strcmp(DictIndex::languageFolder(), "jp") == 0;
  size_t counterBytes = digitPrefix.empty() || !japanese ? 0 : CounterReading::matchCounter(text);
  // The cells the number and counter cover on the page, taken before km becomes キロメートル:
  // the saved card bolds these.
  const int sourceSpan = charCount(digitPrefix) + charCount(text.substr(0, counterBytes));
  if (counterBytes > 0) {
    if (const char* word = CounterReading::unitWord(std::string_view(text).substr(0, counterBytes))) {
      text = word + text.substr(counterBytes);
      counterBytes = std::strlen(word);
    }
  }

  WordLookupResult result;
  // The character before the word, from the same paragraph: a particle there makes a verb stem of
  // 乗り in バスに乗り、.
  uint32_t precedingCp = 0;
  if (digitPrefix.empty()) {
    const size_t start = currentAllGlyphIndex();
    if (start > 0 && start < scan.allGlyphs.size() &&
        scan.allGlyphs[start - 1].paragraphIndex == scan.allGlyphs[start].paragraphIndex) {
      precedingCp = scan.allGlyphs[start - 1].codepoint;
    }
  }
  // The dictionary is asked for the bare counter: 円 of 5万円 (not 万), 人 of 3人目 (not 人目
  // "public gaze"), 日 of 5日後 (not the name 日後).
  bool found = false;
  if (counterBytes > 0) {
    size_t baseStart = CounterReading::multiplierLength(text);
    if (baseStart >= counterBytes) baseStart = 0;
    static constexpr char kMe[] = "\xe7\x9b\xae";  // 目
    size_t baseEnd = counterBytes;
    if (baseEnd >= baseStart + 2 * (sizeof(kMe) - 1) &&
        text.compare(baseEnd - (sizeof(kMe) - 1), sizeof(kMe) - 1, kMe) == 0) {
      baseEnd -= sizeof(kMe) - 1;
    }
    found = WordLookup::lookup(text.substr(0, baseEnd), baseStart, result);
    if (found) result.matchLength = counterBytes;
  } else {
    found = WordLookup::lookup(text, 0, result, /*needDefinition=*/true, precedingCp);
  }
  if (found) {
    WordSelectionScan::stripTrailingParticle(text, result);
    hasResult = true;
    resultHeadword = digitPrefix + (counterBytes > 0 ? text.substr(0, counterBytes) : result.entry.headword);
    resultDefinition = std::move(result.entry.definition);
    const size_t matchEnd = std::min(result.matchLength, text.size());
    const bool name = followedByHonorific(text, matchEnd);
    if (counterBytes > 0) {
      readAsCounter(digitPrefix, text.substr(0, counterBytes));
    } else if (japanese && !digitPrefix.empty()) {
      // A counter outside the table (3体): still put its counter sense first.
      readAsCounter(digitPrefix, text.substr(0, std::min(result.matchLength, text.size())));
    } else {
      // The furigana printed on this word decides first; the book's glossary is the fallback.
      size_t matchChars = 0;
      for (size_t b = 0; b < matchEnd; b++) matchChars += (static_cast<unsigned char>(text[b]) & 0xC0) != 0x80;
      if (!promotePageReading(currentAllGlyphIndex(), matchChars)) promoteBookReading(text.substr(0, matchEnd), name);
    }
    DefinitionText::EntryMetadata metadata;
    DefinitionText::extractEntryMetadata(resultDefinition, resultHeadword, metadata);
    resultReading = std::move(metadata.reading);
    resultFurigana = std::move(metadata.furigana);
    resultGrammar = std::move(metadata.grammar);
    resultDict = result.entry.sourceDict;
    resultSource = dictsource::name(resultDict);
    resultDictionaryLabel = std::move(metadata.source);
    prependBookReading(text.substr(0, matchEnd), name);
    int chars = 0;
    size_t pos = 0;
    while (pos < result.matchLength && pos < text.size()) {
      pos += utf8CharLength(static_cast<unsigned char>(text[pos]));
      chars++;
    }
    resultMatchLen = counterBytes > 0 ? sourceSpan : charCount(digitPrefix) + chars;
    // For short hiragana-only matches (≤3 chars), check if the grammar dict
    // has a better entry and promote it to the main result. Functional words
    // like こと, もの, よう get unhelpful JMdict hits ("ancient capital").
    if (chars <= 3 && Storage.exists(DictIndex::grammarIdxPath())) {
      bool allHiragana = true;
      for (size_t b = 0; b < result.matchLength && b < text.size();) {
        const uint32_t cp = utf8DecodeAt(text, b);
        if (cp < 0x3040 || cp > 0x309F) {
          allHiragana = false;
          break;
        }
      }
      if (allHiragana) {
        DictEntry gramEntry;
        if (!pagedDefinition() && DictIndex::lookupInFile(resultHeadword.c_str(), DictIndex::grammarIdxPath(),
                                                          DictIndex::grammarDatPath(), gramEntry)) {
          // One scrolling block: the grammar entry replaces the vocab one rather than making the
          // reader scroll past both.
          resultDefinition = std::move(gramEntry.definition);
          DefinitionText::EntryMetadata grammarMetadata;
          DefinitionText::extractEntryMetadata(resultDefinition, resultHeadword, grammarMetadata);
          resultReading = std::move(grammarMetadata.reading);
          resultFurigana = std::move(grammarMetadata.furigana);
          resultGrammar = std::move(grammarMetadata.grammar);
          resultDictionaryLabel = std::move(grammarMetadata.source);
          resultDict = DictIndex::DICT_GRAMMAR;
          resultSource = dictsource::name(resultDict);
        } else if (DictIndex::lookupInFile(resultHeadword.c_str(), DictIndex::grammarIdxPath(),
                                           DictIndex::grammarDatPath(), gramEntry)) {
          // Paged: the grammar entry gets its own page beside the vocab one, and opens first.
          hasGrammar = true;
          grammarFirst = true;
          promotedGrammarLen = chars;
          grammarHeadword = std::move(gramEntry.headword);
          grammarDefinition = std::move(gramEntry.definition);
        }
      }
    }
  }

  if (!hasResult && counterBytes > 0) {
    // No dictionary entry for the counter: the reading alone is still the answer.
    uint64_t number = 0;
    std::string reading;
    if (CounterReading::parseNumber(digitPrefix, number) &&
        CounterReading::read(number, text.substr(0, counterBytes), reading)) {
      hasResult = true;
      resultHeadword = digitPrefix + text.substr(0, counterBytes);
      resultReading = std::move(reading);
      resultFurigana.clear();
      resultMatchLen = sourceSpan;
    }
  }

  // A name the book annotated whose whole the dictionary lacks (緋倉美津子, known only as 緋 and
  // 美津子): the book's furigana is the only source for it. A dictionary match of two or more
  // characters (東京 of 東京駅) stays below the reading; a single kanji is dropped.
  if (digitPrefix.empty() && scan.glossarySpanAt(text) > resultMatchLen) {
    std::string base;
    std::string readings;
    if (RubyGlossary::longestPrefix(bookCachePath, text, base, readings) &&
        static_cast<int>(RubyGlossary::charCount(base)) > resultMatchLen) {
      std::string definition = tr(STR_IN_THIS_BOOK);
      definition += ' ';
      definition += readings;
      // The dictionary entries follow on pages of their own, under their own headword. Both copies of
      // the definition are live while it is appended, so it is kept only when that fits.
      const bool keepPrefix = hasResult && resultMatchLen >= 2 &&
                              ESP.getMaxAllocHeap() > definition.size() + resultDefinition.size() + 8 * 1024;
      if (keepPrefix) {
        static constexpr char kEntrySep[] = "\n\n---\n";
        definition.reserve(definition.size() + sizeof(kEntrySep) - 1 + resultDefinition.size());
        definition += kEntrySep;
        definition += resultDefinition;
        retainedPrefixHead = std::move(resultHeadword);
      } else {
        definition += "\n\n";
        // Shown as a name, but credited to no dictionary: the reading is the book's.
        definition += tr(STR_LOOKUP_NAME);
        resultDict = DictIndex::DICT_NAMES;
        resultSource = nullptr;
        resultDictionaryLabel.clear();
      }
      resultDefinition.clear();
      hasResult = true;
      hasGrammar = false;
      grammarFirst = false;
      promotedGrammarLen = 0;
      resultMatchLen = static_cast<int>(RubyGlossary::charCount(base));
      resultHeadword = std::move(base);
      resultDefinition = std::move(definition);
      resultReading = std::move(readings);
      resultFurigana.clear();
      resultGrammar.clear();
    }
  }

  // Grammar scan: search for grammar patterns in a window around the cursor.
  // Try starting from a few characters BEFORE the cursor (to catch patterns
  // like ことになる when cursor is on こと) and also from the cursor itself.
  // The grammar overlay is a nicety on top of the main result. Its lookups build several
  // transient strings and read whole grammar entries; under a near-exhausted heap those
  // allocations abort() (-fno-exceptions) -- confirmed by a real device crash_report with a
  // ~30-byte string allocation failing in this block. Show the plain result instead of crashing.
  // Only the scan's own small strings need guarding here: entry reads are refused by DictIndex
  // when they do not fit (dictFitsWithReserve).
  if (ESP.getMaxAllocHeap() < 4 * 1024 || ESP.getFreeHeap() < 8 * 1024) {
    LOG_ERR("WLA", "Skipping grammar scan, heap too low (free=%u maxAlloc=%u)", ESP.getFreeHeap(),
            ESP.getMaxAllocHeap());
  } else if (Storage.exists(DictIndex::grammarIdxPath())) {
    const size_t allStart = currentAllGlyphIndex();
    if (allStart >= scan.allGlyphs.size()) return;
    const uint32_t paraIdx = scan.allGlyphs[allStart].paragraphIndex;

    // Try starting positions: cursor-3, cursor-2, cursor-1, cursor. A longer pattern replaces the
    // word's own grammar entry found above.
    int bestGramLen = promotedGrammarLen;
    for (int backoff = 3; backoff >= 0; backoff--) {
      size_t scanStart = allStart;
      for (int b = 0; b < backoff && scanStart > 0; b++) {
        scanStart--;
        if (scan.allGlyphs[scanStart].paragraphIndex != paraIdx) {
          scanStart++;
          break;
        }
      }

      std::string gramText;
      int gCharCount = 0;
      for (size_t j = scanStart; j < scan.allGlyphs.size() && gCharCount < 12; j++) {
        if (scan.allGlyphs[j].paragraphIndex != paraIdx) break;
        WordSelectionScan::encodeUtf8(scan.allGlyphs[j].codepoint, gramText);
        gCharCount++;
      }

      for (int wLen = std::min(gCharCount, 10); wLen >= 2; wLen--) {
        size_t byteEnd = 0;
        int cnt = 0;
        for (size_t b = 0; b < gramText.size() && cnt < wLen; cnt++) {
          b += utf8CharLength(static_cast<unsigned char>(gramText[b]));
          byteEnd = b;
        }
        std::string window = gramText.substr(0, byteEnd);
        DictEntry gramEntry;
        if (DictIndex::lookupInFile(window.c_str(), DictIndex::grammarIdxPath(), DictIndex::grammarDatPath(),
                                    gramEntry)) {
          // Scrolling block: an entry for the looked-up word itself is left out (see above).
          const bool sameWord = !pagedDefinition() && gramEntry.headword == resultHeadword;
          if (!sameWord && wLen > bestGramLen) {
            bestGramLen = wLen;
            hasGrammar = true;
            grammarFirst = false;
            grammarHeadword = std::move(gramEntry.headword);
            grammarDefinition = std::move(gramEntry.definition);
          }
          break;
        }
      }
    }
  }

  // Merge grammar into the definition so the single scroll-aware render loop
  // handles it (gets maxDefY clamping and scroll offset for free).
  if (hasGrammar) {
    // Built with one guarded reserve + appends: the old `a + b + c` temporary chain peaked at
    // roughly twice the combined definition size in contiguous heap -- an abort() risk exactly
    // when definitions are long. If even the reserve doesn't fit, keep the main result alone.
    const size_t mergedLen = resultDefinition.size() + grammarHeadword.size() + grammarDefinition.size() + 32;
    if (ESP.getMaxAllocHeap() > mergedLen + 8 * 1024) {
      resultDefinition.reserve(mergedLen);
      resultDefinition += "\n\n— Grammar: ";
      resultDefinition += grammarHeadword;
      resultDefinition += " —\n";
      resultDefinition += grammarDefinition;
    } else {
      LOG_ERR("WLA", "Skipping grammar merge, heap too low (maxAlloc=%u)", ESP.getMaxAllocHeap());
    }
  }
  if (pagedDefinition()) kanjipages::appendTo(resultHeadword, resultDefinition);

  splitDefinitionIntoSections();
  if (grammarFirst) {
    const auto grammar = std::find(sectionKind.begin(), sectionKind.end(), StrId::STR_DICT_KIND_GRAMMAR);
    if (grammar != sectionKind.end()) currentSection = static_cast<int>(grammar - sectionKind.begin());
  }
  if (sectionText.empty())
    DefinitionText::formatEntryBody(resultDefinition,
                                    resultDict == DictIndex::DICT_GRAMMAR ? resultHeadword : std::string(),
                                    resultGrammar, resultDict == DictIndex::DICT_NAMES);
  requestUpdate();
}

// One slice of the walk over a touch selection: the longest entry at each position, whatever the
// page's segmentation made of the text, appended as a page of its own. Input is read between
// slices, so Back or a tap outside the panel ends it at once.
void EpubReaderWordLookupActivity::stepSelectionWalk() {
  const std::string& text = selectCtx.selectionText;
  const uint32_t start = millis();
  bool changed = false;
  // A long selection is walked only so far: past that, mostly particles would mean SD reads for nothing.
  const size_t end = std::min(text.size(), MAX_SELECTION_SCAN_BYTES);
  while (selectionPos < end && !selectionFull() && millis() - start < SELECTION_STEP_MS) {
    const auto* at = reinterpret_cast<const unsigned char*>(text.c_str() + selectionPos);
    const auto* next = at;
    const uint32_t cp = utf8NextCodepoint(&next);
    const size_t charBytes = static_cast<size_t>(next - at);
    if (cp == 0 || charBytes == 0) {  // an embedded NUL ends the text
      selectionPos = text.size();
      break;
    }
    if (!utf8IsCjkCodepoint(cp)) {  // spaces and Latin: no entry starts here
      selectionPos += charBytes;
      continue;
    }
    // Spans only: the definition is read once a hit is kept.
    WordLookupResult hit;
    if (!WordLookup::lookup(text, selectionPos, hit, /*needDefinition=*/false) || hit.matchLength == 0) {
      selectionPos += charBytes;
      continue;
    }
    // The page scan's rule: a particle glued to the next word (が + います read as がい) gives way
    // when the word one character later is at least as long.
    if (WordSelectionScan::isCaseParticle(cp) && hit.matchLength > charBytes) {
      WordLookupResult after;
      if (WordLookup::lookup(text, selectionPos + charBytes, after, /*needDefinition=*/false) &&
          after.matchLength >= hit.matchLength) {
        selectionPos += charBytes;
        continue;
      }
    }
    const size_t hitStart = selectionPos;
    // As the opening lookup does: 今日は is 今日 before は, not the greeting.
    const std::string tail = text.substr(hitStart, WordSelectionScan::kMaxMatchChars * 4);
    WordSelectionScan::stripTrailingParticle(tail, hit, /*needDefinition=*/false);
    selectionPos += hit.matchLength;
    if (WordSelectionScan::isNoiseMatch(std::string_view(text).substr(hitStart), hit.matchLength)) continue;
    if (std::find(selectionSeen.begin(), selectionSeen.end(), hit.entry.headword) != selectionSeen.end()) continue;
    const std::string headword = hit.entry.headword;
    if (!WordLookup::lookup(text, hitStart, hit, /*needDefinition=*/true)) continue;
    selectionSeen.push_back(headword);  // only once shown: a failed read leaves a later occurrence its chance
    WordSelectionScan::stripTrailingParticle(tail, hit);
    RenderLock lock;
    appendSelectionEntry(std::move(hit.entry), hitStart, hit.matchLength);
    changed = true;
  }
  const bool done = selectionPos >= end || selectionFull();
  if (done) {
    RenderLock lock;  // render() must not see Done before the clamp below
    selectionWalk = SelectionWalk::Done;
    // A reader on the Loading page lands on the last entry.
    if (!sectionText.empty() && currentSection >= static_cast<int>(sectionText.size())) {
      currentSection = static_cast<int>(sectionText.size()) - 1;
      scrollOffset = 0;
    }
  }
  if (changed || done) requestUpdate();
}

// Under the render lock: render() reads the result strings and sections.
void EpubReaderWordLookupActivity::appendSelectionEntry(DictEntry&& entry, const size_t textOffset,
                                                        const size_t matchBytes) {
  SelectionSpan span{0, static_cast<uint16_t>(textOffset), static_cast<uint16_t>(matchBytes)};
  if (!hasResult) {
    // Nothing matched the opened word: the selection's first word takes page 1. The split copies
    // the definition into pages before freeing it, so twice its size must fit.
    if (!DictIndex::fitsInHeap(2 * entry.definition.size())) {
      LOG_ERR("WLA", "Selection walk stopped: no heap for %u bytes",
              static_cast<unsigned>(2 * entry.definition.size()));
      selectionWords = MAX_SELECTION_WORDS;
      return;
    }
    resultHeadword = std::move(entry.headword);
    resultDefinition = std::move(entry.definition);
    resultDict = entry.sourceDict;
    hasResult = true;
    splitDefinitionIntoSections();
    if (sectionText.empty()) {
      DefinitionText::formatEntryBody(resultDefinition, std::string(), std::string(),
                                      resultDict == DictIndex::DICT_NAMES);
      selectionWords = MAX_SELECTION_WORDS;  // a single scrolling text cannot take further pages
      return;
    }
    selectionSpans.push_back(span);
    countSelectionWord(0);
    return;
  }
  // An opening result that returned before it was split (a fictional name, ヘムレンさん).
  if (sectionText.empty()) splitDefinitionIntoSections();
  if (sectionText.empty()) {  // the opened word is one scrolling text: no pages to add to
    selectionWords = MAX_SELECTION_WORDS;
    return;
  }
  // Split as an alternative headword's entry: the arrow line names its pages. The split copies
  // the text into pages before freeing it, so twice its size must fit.
  static constexpr char kArrow[] = "\xe2\x86\x92 ";
  const size_t length = sizeof(kArrow) - 1 + entry.headword.size() + 1 + entry.definition.size();
  if (!DictIndex::fitsInHeap(2 * length)) {
    LOG_ERR("WLA", "Selection walk stopped: no heap for %u bytes", static_cast<unsigned>(2 * length));
    selectionWords = MAX_SELECTION_WORDS;
    return;
  }
  if (onLoadingPage()) scrollOffset = 0;  // the new entry takes the Loading page's place
  const size_t before = sectionText.size();
  span.firstSection = static_cast<uint16_t>(before);
  entry.headword.insert(0, kArrow);
  entry.headword += '\n';
  entry.definition.insert(0, entry.headword);
  resultDefinition = std::move(entry.definition);
  splitDefinitionIntoSections(entry.sourceDict);
  // Past the text budget the word's pages go again, before the render task can show them.
  size_t added = 0;
  for (size_t i = before; i < sectionText.size(); i++) added += sectionText[i].size();
  if (selectionHeldBytes + added > MAX_SELECTION_BYTES) {
    sectionText.resize(before);
    sectionLabel.resize(before);
    sectionReading.resize(before);
    sectionFurigana.resize(before);
    sectionGrammar.resize(before);
    sectionKind.resize(before);
    sectionHead.resize(before);
    selectionWords = MAX_SELECTION_WORDS;
    return;
  }
  if (sectionText.size() > before) selectionSpans.push_back(span);
  countSelectionWord(before);
}

// One more word of the selection, and the definition text its pages from `firstNew` on hold.
void EpubReaderWordLookupActivity::countSelectionWord(const size_t firstNew) {
  selectionWords++;
  for (size_t i = firstNew; i < sectionText.size(); i++) selectionHeldBytes += sectionText[i].size();
}

// The selection's text around the word on the current page when the walk added that page, as card
// HTML; empty for the opened word's own pages.
std::string EpubReaderWordLookupActivity::selectionMiningSentence(const size_t section) const {
  const SelectionSpan* span = nullptr;
  for (const auto& candidate : selectionSpans) {
    if (candidate.firstSection <= section) span = &candidate;
  }
  if (!span) return {};
  const std::string& text = selectCtx.selectionText;
  if (span->offset + span->length > text.size()) return {};
  return sentencemining::sentenceHtml(text.substr(0, span->offset), text.substr(span->offset, span->length),
                                      text.substr(span->offset + span->length));
}

void EpubReaderWordLookupActivity::loop() {
  // The word under the opening long press, as soon as the scan can name it. Before input, so a
  // page that segments mid-tick opens its definition on this tick rather than the next.
  if (openAtX >= 0 && mode == Mode::Select) {
    if (resolveOpenPoint() && mode == Mode::Definition) return;
    // A page with nothing selectable on it at all: the cursor goes where the key paths put it.
    if (openAtX < 0 && cursorBoxCount == 0) {
      selectMiddleOfPage();
      refreshCursorBoxes();
      requestUpdate();
    }
  }

  if (mode == Mode::Select) {
    if (!handleSelectInput()) return;
  } else if (!panelOpen) {
    // Waiting for the word's entry: it opens in the definition panel as soon as it is there (a
    // selection's walk fills the panel itself).
    if (!panelFailed && !lookupInFlight && (hasResult || selectionWalk == SelectionWalk::Running)) {
      openPanel();
      return;
    }
    if (mappedInput.wasReleased(MappedInputManager::Button::Back) || ReaderUtils::wordLookupPowerClick(mappedInput) ||
        ReaderUtils::wordLookupSideToggle(mappedInput)) {
      finishCancelled();
      return;
    }
    // No match, or a lookup the heap refused: Confirm tries again.
    if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
      panelFailed = false;
      performLookup();
      requestUpdate();
      return;
    }
  }

  // Progressive background scan: keep mapping the page's selectable words in small slices
  // between input polls (skipLoopDelay() holds full CPU and fast ticks while this runs, so a
  // slice never swallows a button press). Everything here runs on the main task -- the render
  // task only ever reads counter sizes -- so no lock is needed and, unlike the abandoned
  // reader-idle precompute, nothing can starve another activity's rendering.
  // The render task's font decompressor can temporarily consume nearly the entire largest block.
  // Do not overlap that transient allocation with dictionary reads/vector growth.
  if (!scan.isDone() && !RenderLock::peek()) {
    // A parked move is a user waiting on the frontier with nothing else to look at: spend longer
    // slices so it arrives sooner. Ordinary background mapping keeps the small slice.
    const bool done = stepScan(pending.kind != PendingMove::Kind::None ? 120 : 40);
    if (mode == Mode::Definition) {
      // The open can show "No match" if the initial burst found nothing yet -- promote the first
      // word as soon as the background scan discovers it.
      // A selection's walk fills page 1 itself; a lookup here would end it.
      if (!hasResult && !scan.selectableGlyphs.empty() && selectionWalk != SelectionWalk::Running) {
        performLookup();
        requestUpdate();
      }
    } else if (openAtX < 0 && cursorBoxCount == 0 && !scan.selectableGlyphs.empty()) {
      // First word of a cold page found: draw the cursor onto it. Not while a hold's point is
      // still waiting to resolve -- the first word is not the word under the finger, and the
      // definition about to open would leave that wrong box showing beside it (#300 follow-up).
      refreshCursorBoxes();
      requestUpdate();
    }
    if (done) {
      DictIndex::logAndResetStats("progressive scan complete");
      // Select mode shows no counter, so a redraw here would cost an e-ink flash for no change.
      if (mode == Mode::Definition) requestUpdate();
    }
  }
  // Once the scan is done, one redraw shows any marks still waiting. Outside the block above: the
  // scan can also finish under a cursor move or behind the definition panel.
  if (mode == Mode::Select) {
    refreshMarks();
    if (scan.isDone() && marksBuilt > marksRequested) {
      marksRequested = marksBuilt;
      requestUpdate();
    }
  }

  if (mode == Mode::Select) resolvePendingMove();
}

// The neighbouring entry page: the next source in the paged view, the next word otherwise.

// Split the merged definition into one piece per source. DictIndex joins the entries it merges
// with "\n\n---\n", and the grammar entry is appended under its own "— Grammar: … —" heading;
// each piece ends with the attribution line its converter wrote ("JMdict | Tatoeba"), which is
// lifted out of the body and shown in the panel footer instead. Only where the panel opened on
// the page with a word cursor (a book, vertical or horizontal) -- manga keeps the single
// scrolling blob, where Left/Right move the word cursor.
void EpubReaderWordLookupActivity::splitDefinitionIntoSections(const uint8_t appendDict) {
  if (appendDict == 0) {
    sectionText.clear();
    sectionLabel.clear();
    sectionReading.clear();
    sectionFurigana.clear();
    sectionGrammar.clear();
    sectionKind.clear();
    sectionHead.clear();
    currentSection = 0;
  }
  if (!pagedDefinition() || resultDefinition.empty()) return;
  const size_t firstSection = sectionText.size();

  static constexpr char kEntrySep[] = "\n\n---\n";
  static constexpr char kGrammarSep[] = "\n\n— Grammar: ";

  // Upper bound on the pieces: one per separator, plus the first. Duplicates are dropped later,
  // so this over-reserves slightly rather than letting six vectors realloc in lockstep.
  size_t pieceCount = firstSection + 1;
  for (size_t at = resultDefinition.find(kEntrySep); at != std::string::npos;
       at = resultDefinition.find(kEntrySep, at + sizeof(kEntrySep) - 1)) {
    pieceCount++;
  }
  for (size_t at = resultDefinition.find(kGrammarSep); at != std::string::npos;
       at = resultDefinition.find(kGrammarSep, at + sizeof(kGrammarSep) - 1)) {
    pieceCount++;
  }
  static const std::string kKanjiSep = std::string("\n\n") + kanjipages::kMarker;
  for (size_t at = resultDefinition.find(kKanjiSep); at != std::string::npos;
       at = resultDefinition.find(kKanjiSep, at + kKanjiSep.size())) {
    pieceCount++;
  }
  sectionText.reserve(pieceCount);
  sectionLabel.reserve(pieceCount);
  sectionReading.reserve(pieceCount);
  sectionFurigana.reserve(pieceCount);
  sectionGrammar.reserve(pieceCount);
  sectionKind.reserve(pieceCount);
  sectionHead.reserve(pieceCount);

  const auto coveredBy = [](const std::string& subset, const std::string& superset) {
    size_t lineStart = 0;
    while (lineStart <= subset.size()) {
      const size_t lineEnd = subset.find('\n', lineStart);
      const size_t length = lineEnd == std::string::npos ? subset.size() - lineStart : lineEnd - lineStart;
      if (length > 0) {
        size_t found = superset.find(subset.data() + lineStart, 0, length);
        while (found != std::string::npos && ((found > 0 && superset[found - 1] != '\n') ||
                                              (found + length < superset.size() && superset[found + length] != '\n'))) {
          found = superset.find(subset.data() + lineStart, found + 1, length);
        }
        if (found == std::string::npos) return false;
      }
      if (lineEnd == std::string::npos) break;
      lineStart = lineEnd + 1;
    }
    return true;
  };
#ifndef NDEBUG
  assert(coveredBy("1. alpha", "1. alpha\n2. beta"));
  assert(!coveredBy("1. alpha\n3. gamma", "1. alpha\n2. beta"));
#endif

  // Vocab until the grammar separator is crossed; a name lookup has no separators at all, so its
  // single piece takes the kind the lookup itself resolved.
  const uint8_t dict = appendDict != 0 ? appendDict : resultDict;
  StrId kind = dict == DictIndex::DICT_NAMES ? StrId::STR_DICT_KIND_NAME : StrId::STR_DICT_KIND_VOCAB;
  std::string grammarHead;      // the pattern named by the grammar heading, once it is seen
  std::string alternativeHead;  // another headword the text can be, from its arrow line on
  std::string kanjiHead;        // the character of the kanji page being cut
  const StrId kanjiKind = dictsource::kind(DictIndex::DICT_KANJI);  // Kanji, or Hanzi for Chinese
  // Cut at whichever separator comes first, repeatedly.
  size_t pos = 0;
  while (pos <= resultDefinition.size()) {
    const size_t entryAt = resultDefinition.find(kEntrySep, pos);
    const size_t grammarAt = resultDefinition.find(kGrammarSep, pos);
    const size_t kanjiAt = resultDefinition.find(kKanjiSep, pos);
    const size_t cut = std::min({entryAt, grammarAt, kanjiAt});
    const size_t end = cut == std::string::npos ? resultDefinition.size() : cut;
    std::string piece = resultDefinition.substr(pos, end - pos);

    // The grammar entry opens with its own "— Grammar: <pattern> —" heading. That pattern is
    // what the page is about, so it becomes the panel's headword and leaves the body.
    std::string head;
    static constexpr char kGrammarHead[] = "\xe2\x80\x94 Grammar: ";
    static constexpr char kArrow[] = "\xe2\x86\x92 ";  // opens an alternative headword's entry
    if (kanjipages::takeHeading(piece, head)) {
      // "— Kanji: 学 —": the character is the page's headword, also for its further records.
      kanjiHead = head;
    } else if (kind == kanjiKind) {
      head = kanjiHead;
    } else if (piece.compare(0, sizeof(kGrammarHead) - 1, kGrammarHead) == 0) {
      const size_t lineEnd = piece.find('\n');
      const size_t headEnd = lineEnd == std::string::npos ? piece.size() : lineEnd;
      head = piece.substr(sizeof(kGrammarHead) - 1, headEnd - (sizeof(kGrammarHead) - 1));
      // Trim the closing em dash and the space before it.
      const size_t dash = head.rfind("\xe2\x80\x94");
      if (dash != std::string::npos) head.erase(dash);
      const size_t tailSpace = head.find_last_not_of(" \t");
      head.erase(tailSpace == std::string::npos ? 0 : tailSpace + 1);
      piece.erase(0, lineEnd == std::string::npos ? piece.size() : lineEnd + 1);
      grammarHead = head;
      alternativeHead.clear();
    } else if (kind != StrId::STR_DICT_KIND_GRAMMAR && piece.compare(0, sizeof(kArrow) - 1, kArrow) == 0) {
      // Another headword the same text can be (see kAlternativeSeparator): it names its own page.
      const size_t lineEnd = piece.find('\n');
      head = piece.substr(sizeof(kArrow) - 1,
                          (lineEnd == std::string::npos ? piece.size() : lineEnd) - (sizeof(kArrow) - 1));
      piece.erase(0, lineEnd == std::string::npos ? piece.size() : lineEnd + 1);
      alternativeHead = head;
    } else if (kind != StrId::STR_DICT_KIND_GRAMMAR && !alternativeHead.empty()) {
      // A further record of that headword: it keeps the name until the next one or the grammar.
      head = alternativeHead;
    } else if (kind != StrId::STR_DICT_KIND_GRAMMAR && sectionText.size() > firstSection &&
               !retainedPrefixHead.empty()) {
      // Every page after the book's reading is a dictionary entry for the retained prefix.
      head = retainedPrefixHead;
    } else if (kind == StrId::STR_DICT_KIND_GRAMMAR) {
      // The heading is written once, but the grammar index can return several entries for that
      // one pattern, separated like any others. They are all about the pattern, so they keep its
      // name in the header rather than falling back to the surface word that was looked up.
      head = grammarHead;
    }

    // The attribution is the last non-empty line; it names the source, so it belongs in the
    // footer rather than dangling under the text.
    std::string label;
    size_t tail = piece.find_last_not_of("\n \t");
    if (tail != std::string::npos) {
      const size_t lineStart = piece.find_last_of('\n', tail);
      const size_t from = lineStart == std::string::npos ? 0 : lineStart + 1;
      const std::string lastLine = piece.substr(from, tail - from + 1);
      if (lastLine.find("JMdict") != std::string::npos || lastLine.find("JMnedict") != std::string::npos ||
          lastLine.find("Tatoeba") != std::string::npos) {
        label = lastLine;
        piece.erase(from);
      }
    }
    if (kind == kanjiKind && label.empty()) label = dictsource::name(DictIndex::DICT_KANJI);
    if (kind == StrId::STR_DICT_KIND_GRAMMAR && label.empty()) label = dictsource::name(DictIndex::DICT_GRAMMAR);
    // Trim the blank lines the cut leaves behind so a page never opens on empty space.
    const size_t last = piece.find_last_not_of("\n \t");
    piece.erase(last == std::string::npos ? 0 : last + 1);
    if (!piece.empty()) {
      DefinitionText::EntryMetadata metadata;
      DefinitionText::extractEntryMetadata(piece, head.empty() ? resultHeadword : head, metadata);
      if (!metadata.source.empty()) label = std::move(metadata.source);
      if (sectionText.size() == firstSection && appendDict == 0) {
        if (metadata.reading.empty()) metadata.reading = resultReading;
        if (metadata.furigana.empty()) metadata.furigana = resultFurigana;
        if (metadata.grammar.empty()) metadata.grammar = resultGrammar;
      }
      DefinitionText::formatEntryBody(piece, kind == StrId::STR_DICT_KIND_GRAMMAR ? head : std::string(),
                                      metadata.grammar, kind == StrId::STR_DICT_KIND_NAME);

      bool duplicate = false;
      size_t replaceAt = sectionText.size();
      // Only this entry's own pages: an appended word never merges into the ones before it.
      for (size_t i = firstSection; i < sectionText.size(); i++) {
        // The header grammar left the body, so siblings that differ only in their tags differ here.
        // The same senses under another headword (足りる, 足る) are a page of their own.
        if ((sectionText[i] == piece && sectionGrammar[i] == metadata.grammar && sectionHead[i] == head &&
             sectionReading[i] == metadata.reading) ||
            (kind == StrId::STR_DICT_KIND_NAME && sectionKind[i] == kind && coveredBy(piece, sectionText[i]))) {
          duplicate = true;
          break;
        }
        if (kind == StrId::STR_DICT_KIND_NAME && sectionKind[i] == kind && coveredBy(sectionText[i], piece)) {
          replaceAt = i;
          break;
        }
      }

      if (replaceAt < sectionText.size()) {
        if (label.empty()) label = std::move(sectionLabel[replaceAt]);
        if (metadata.reading.empty()) metadata.reading = std::move(sectionReading[replaceAt]);
        if (metadata.furigana.empty()) metadata.furigana = std::move(sectionFurigana[replaceAt]);
        if (metadata.grammar.empty()) metadata.grammar = std::move(sectionGrammar[replaceAt]);
        if (head.empty()) head = std::move(sectionHead[replaceAt]);
        sectionText[replaceAt] = std::move(piece);
        sectionLabel[replaceAt] = std::move(label);
        sectionReading[replaceAt] = std::move(metadata.reading);
        sectionFurigana[replaceAt] = std::move(metadata.furigana);
        sectionGrammar[replaceAt] = std::move(metadata.grammar);
        sectionKind[replaceAt] = kind;
        sectionHead[replaceAt] = std::move(head);
      } else if (!duplicate) {
        sectionText.push_back(std::move(piece));
        sectionLabel.push_back(std::move(label));
        sectionReading.push_back(std::move(metadata.reading));
        sectionFurigana.push_back(std::move(metadata.furigana));
        sectionGrammar.push_back(std::move(metadata.grammar));
        sectionKind.push_back(kind);
        sectionHead.push_back(std::move(head));
      }
    }

    if (cut == std::string::npos) break;
    if (cut == kanjiAt) {
      kind = kanjiKind;  // kanji pages come last, each under its own heading
      alternativeHead.clear();
      pos = cut + 2;
      if (resultDefinition.find('\n', pos) == std::string::npos) break;
    } else if (cut == grammarAt) {
      kind = StrId::STR_DICT_KIND_GRAMMAR;  // everything from here on is the grammar entry
      // Keep the "— Grammar: <headword> —" heading with the grammar text it introduces.
      pos = cut + 2;  // step over the blank line, not the heading
      const size_t headingEnd = resultDefinition.find('\n', pos);
      if (headingEnd == std::string::npos) break;
    } else {
      pos = cut + sizeof(kEntrySep) - 1;
    }
  }
  // Free the merged copy: the pieces own the text now.
  if (sectionText.size() > firstSection) {
    resultDefinition.clear();
    resultDefinition.shrink_to_fit();
  }
}

void EpubReaderWordLookupActivity::render(RenderLock&&) {
  if (mode == Mode::Select) {
    renderSelect();
    if (noMatchPopupPending.exchange(false, std::memory_order_acq_rel)) {
      GUI.drawPopup(renderer, lowMemoryResult ? tr(STR_LOW_MEMORY_RETRY) : tr(STR_NO_MATCH));
      // The popup changed the page framebuffer. Repaint the page before the next cursor move.
      selectPageDrawn = false;
    }
    return;
  }
  // The entry is found and loop() opens its panel on the next pass, which paints itself. A card
  // drawn here in between read "No match found" for a word that had matched.
  if (hasResult && !lookupInFlight && !panelFailed) return;
  // Until the definition panel opens: the page with its word, and a card saying the lookup runs.
  drawPageBehindPanel();
  const auto layout = DictionaryPanel::draw(renderer, "", nullptr, nullptr, nullptr, false, false);
  const bool stillWorking = lookupInFlight || !scan.isDone() || selectionWalk == SelectionWalk::Running;
  const char* message = stillWorking                     ? tr(STR_LOADING)
                        : lowMemoryResult || panelFailed ? tr(STR_LOW_MEMORY_RETRY)
                                                         : tr(STR_NO_MATCH);
  UITheme::drawCenteredText(renderer, layout.body, UI_12_FONT_ID, layout.body.y + layout.body.height / 2, message,
                            true);
  const auto labels = mappedInput.mapLabels(tr(STR_BACK), stillWorking ? "" : tr(STR_SELECT), "", "");
  DictionaryPanel::clearButtonHints(renderer);
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  renderer.displayBuffer(HalDisplay::FAST_REFRESH);
}

// The page behind the definition panel, with the looked-up word highlighted. Runs on the render
// task, as the panel's backdrop too.
void EpubReaderWordLookupActivity::drawPageBehindPanel() {
  // The card floats over the page, so the page has to be in the framebuffer first. Select mode
  // normally guarantees that, but a long press skips it and can arrive with a framebuffer the
  // chapter build used as scratch -- the card then sat on a blank screen on the first lookup
  // after opening a book. A failed repaint leaves the flag clear, so the next render retries.
  bool pageJustRepainted = false;
  if (selectCtx.valid() && !pageBehindCard) {
    renderer.clearScreen();
    pageBehindCard = selectCtx.repaintPage(selectCtx.repaintCtx);
    pageJustRepainted = pageBehindCard;
  }

  // Put the highlight on the word this entry is for. Select mode draws the box, but the cursor
  // can move after that and go straight here -- a tap on another word, or a hold -- which left
  // the old box on the page beside the new entry. Erase what is on the page and XOR the current
  // cursor in, so the word under the card and the word in it are always the same one. A repaint
  // just above took the old box with it, so there is then nothing to erase.
  if (selectCtx.valid() && pageBehindCard) {
    if (pageJustRepainted) drawnBoxCount = 0;
    invertBoxes(drawnBoxes, drawnBoxCount);
    portENTER_CRITICAL(&boxMux);
    const int boxes = cursorBoxCount;
    for (int i = 0; i < boxes; i++) drawnBoxes[i] = cursorBoxes[i];
    portEXIT_CRITICAL(&boxMux);
    drawnBoxCount = boxes;
    invertBoxes(drawnBoxes, drawnBoxCount);
  }
}

// The result's pages from `first` on as panel entries, each with the card a save writes. The
// definition text moves into the entries: the panel owns what it shows.
void EpubReaderWordLookupActivity::appendEntries(const size_t first,
                                                 std::vector<DictionaryDefinitionActivity::Entry>& out) {
  const std::string_view resultLabel = !resultDictionaryLabel.empty()
                                           ? std::string_view(resultDictionaryLabel)
                                           : std::string_view(resultSource ? resultSource : "");
  // Filed under the book's language (the dictionary folder follows it); a book with no tag is
  // Japanese, which is the only language the panel served before Chinese joined it.
  std::string language = sentencemining::languageForDictionary("", mining_.bookLanguage);
  if (language.empty()) language = sentencemining::JAPANESE;
  const auto add = [&](std::string headword, std::string definition, std::string reading, std::string grammar,
                       const StrId kind, const std::string_view label, std::string sentence,
                       const std::string& dictFurigana) {
    DictionaryDefinitionActivity::Entry entry;
    entry.definitionText = true;
    entry.kind = kind;
    entry.dictName = std::string(label);
    auto& card = entry.draft.card;
    card.word = headword;
    card.reading = DefinitionText::readingText(reading);
    // The page's own furigana first, then the dictionary's; either must read as the card's reading.
    std::string fromPage = furigana::adaptToHeadword(pageFurigana, headword);
    if (furigana::matchesReading(fromPage, card.reading)) {
      card.furigana = std::move(fromPage);
    } else if (furigana::matchesReading(dictFurigana, card.reading)) {
      card.furigana = dictFurigana;
    }
    card.sentence = sentence.empty() ? miningSentence() : std::move(sentence);
    card.book = mining_.bookTitle;
    card.author = mining_.bookAuthor;
    // The footer label is "JMdict | Tatoeba [1][2]"; the card names the dictionary only.
    card.dictionary = std::string(label.substr(0, label.find(" | ")));
    entry.draft.language = language;
    entry.draft.bookPath = mining_.bookPath;
    entry.headword = std::move(headword);
    entry.definition = std::move(definition);
    entry.reading = std::move(reading);
    entry.grammar = std::move(grammar);
    out.push_back(std::move(entry));
  };
  if (sectionText.empty()) {
    if (first > 0 || !hasResult) return;
    // One scrolling text: the opened word without per-source pages.
    add(resultHeadword, std::move(resultDefinition), resultReading, resultGrammar,
        resultSource ? dictsource::kind(resultDict) : StrId::STR_NONE_OPT, resultLabel, std::string(), resultFurigana);
    return;
  }
  out.reserve(out.size() + (sectionText.size() - std::min(first, sectionText.size())));
  for (size_t i = first; i < sectionText.size(); i++) {
    const std::string_view label = !sectionLabel[i].empty() ? std::string_view(sectionLabel[i]) : resultLabel;
    add(!sectionHead[i].empty() ? sectionHead[i] : resultHeadword, std::move(sectionText[i]), sectionReading[i],
        sectionGrammar[i], sectionKind[i], label, selectionMiningSentence(i), sectionFurigana[i]);
  }
}

bool EpubReaderWordLookupActivity::stepWord(void* ctx, const int direction,
                                            std::vector<DictionaryDefinitionActivity::Entry>& out) {
  auto* self = static_cast<EpubReaderWordLookupActivity*>(ctx);
  const int from = self->cursorIndex;
  self->moveCursor(direction);
  self->appendEntries(0, out);
  // A word that could not be read (low memory) leaves the panel on the word it shows: so does
  // the cursor, or the next step would start from a word the reader never saw.
  if (out.empty()) self->cursorIndex = from;
  return !out.empty();
}

// The page keeps being mapped while the panel is up, so the cursor can cycle and the scan cache
// gets written on exit.
bool EpubReaderWordLookupActivity::scanTick(void* ctx) {
  auto* self = static_cast<EpubReaderWordLookupActivity*>(ctx);
  if (!self->scan.isDone() && self->stepScan(40)) DictIndex::logAndResetStats("progressive scan complete");
  return !self->scan.isDone();
}

// A touch selection's further words, a slice of the walk at a time while the panel is up.
bool EpubReaderWordLookupActivity::nextSelectionEntries(void* ctx,
                                                        const std::vector<DictionaryDefinitionActivity::Entry>&,
                                                        std::vector<DictionaryDefinitionActivity::Entry>& fresh) {
  auto* self = static_cast<EpubReaderWordLookupActivity*>(ctx);
  if (self->selectionWalk != SelectionWalk::Running) return false;
  const bool hadResult = self->hasResult;
  const size_t before = self->sectionText.size();
  self->stepSelectionWalk();
  self->appendEntries(hadResult ? before : 0, fresh);
  return self->selectionWalk == SelectionWalk::Running;
}

StrId EpubReaderWordLookupActivity::selectionFailure(void* ctx) {
  return static_cast<EpubReaderWordLookupActivity*>(ctx)->lowMemoryResult ? StrId::STR_LOW_MEMORY_RETRY
                                                                          : StrId::STR_NO_MATCH;
}

void EpubReaderWordLookupActivity::drawBackdrop(void* ctx) {
  static_cast<EpubReaderWordLookupActivity*>(ctx)->drawPageBehindPanel();
}

// The entry opens in the shared definition panel over the page; this activity keeps the page, its
// word cursor and the scan, and takes over again when the panel returns.
void EpubReaderWordLookupActivity::openPanel() {
  const bool selectionRunning = selectionWalk == SelectionWalk::Running;
  std::vector<DictionaryDefinitionActivity::Entry> entries;
  appendEntries(0, entries);
  if (entries.empty() && !selectionRunning) return;
  auto panel = makeUniqueNoThrow<DictionaryDefinitionActivity>(renderer, mappedInput, std::move(entries));
  if (!panel) {
    LOG_ERR("WLA", "OOM: definition panel");
    panelFailed = true;  // shown as low memory until Confirm retries
    requestUpdate();
    return;
  }
  panelOpen = true;
  panel->setHostTick({this, &EpubReaderWordLookupActivity::scanTick});
  if (!sectionText.empty()) panel->setStartEntry(static_cast<size_t>(std::max(0, currentSection)));
  if (selectionRunning) {
    panel->setMoreEntries(
        {this, &EpubReaderWordLookupActivity::nextSelectionEntries, &EpubReaderWordLookupActivity::selectionFailure});
  }
  // Without word geometry the entry is one text, and reading past it moves to the next word.
  if (!pagedDefinition()) panel->setWordSteps({this, &EpubReaderWordLookupActivity::stepWord});
  if (selectCtx.valid()) {
    panel->setBackdrop({this, &EpubReaderWordLookupActivity::drawBackdrop});
    if (mappedInput.hasTouch() && cursorBoxCount > 0) {
      // A drag on the word's handles turns the lookup into a clip selection of that word.
      portENTER_CRITICAL(&boxMux);
      const HighlightBox a = cursorBoxes[0];
      const HighlightBox b = cursorBoxes[cursorBoxCount - 1];
      portEXIT_CRITICAL(&boxMux);
      LookupClipHandles handles;
      handles.set(Rect{a.x, a.y, a.w, a.h}, Rect{b.x, b.y, b.w, b.h}, !selectCtx.lines);
      panel->setClipHandles(handles);
    }
  }
  panel->setNestedLookup({nullptr, &japanese_nested::lookup});
  panel->setPageTurnReversed(pageTurnReversed);
  if (SETTINGS.vocabularyHistoryEnabled) panel->setVocabulary(vocabularyContext(mining_));
  startActivityForResult(std::move(panel), [this](const ActivityResult& result) {
    panelOpen = false;
    if (std::holds_alternative<ClipStartResult>(result.data)) {
      ActivityResult forward;
      forward.data = std::get<ClipStartResult>(result.data);
      setResult(std::move(forward));
      finish();
      return;
    }
    // Back steps out of the definition onto the page it came from, keeping the scan and the
    // cursor; a tap outside, the power click and a page without word geometry go to the book.
    if (result.isCancelled || std::holds_alternative<LookupChainCloseResult>(result.data) || !selectCtx.valid()) {
      finishCancelled();
      return;
    }
    returnToSelect();
  });
}
