"""Run production neighbor page cache helpers with bounded host stubs.

Run: python3 test/test_neighbor_page_cache.py (requires a C++20 compiler).
"""

from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
reader_cpp = (ROOT / "src/activities/reader/EpubReaderActivity.cpp").read_text(encoding="utf-8")
reader_h = (ROOT / "src/activities/reader/EpubReaderActivity.h").read_text(encoding="utf-8")


def extract_block(source: str, signature: str, semicolon: bool = False) -> str:
    start = source.index(signature)
    opening = source.index("{", start)
    depth = 1
    end = opening + 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[start : end + int(semicolon)]


cached_struct = extract_block(reader_h, "struct CachedNeighborPage {", semicolon=True)
methods = "\n\n".join(
    extract_block(reader_cpp, sig)
    for sig in (
        "void EpubReaderActivity::clearNeighborPages()",
        "void EpubReaderActivity::pruneNeighborPages(",
        "bool EpubReaderActivity::evictNeighborPagesForRender(",
        "const Page* EpubReaderActivity::findCachedNeighborPage(",
        "std::unique_ptr<Page> EpubReaderActivity::takeCachedNeighborPage(",
        "void EpubReaderActivity::storeCachedNeighborPage(",
    )
)

# Extract the production cache-miss load + clear-and-retry snippet from renderBook().
render_book = extract_block(reader_cpp, "void EpubReaderActivity::renderBook()")
retry_start = render_book.index("std::unique_ptr<Page> p;")
retry_end = render_book.index("if (!p) {\n      LOG_ERR", retry_start)
load_or_retry_snippet = render_book[retry_start:retry_end]

# Verify deferred and foreground partial builds release neighbor pages before startBuild().
loop_body = extract_block(reader_cpp, "void EpubReaderActivity::loop()")
deferred_guard_idx = loop_body.index("section->startBuild(buildSpec)")
assert "clearNeighborPages();" in loop_body[max(0, deferred_guard_idx - 250) : deferred_guard_idx], (
    "Deferred partial build must call clearNeighborPages() before section->startBuild(buildSpec)"
)

fg_start_idx = render_book.index("section->startBuild(renderSpec)")
assert "clearNeighborPages();" in render_book[max(0, fg_start_idx - 200) : fg_start_idx], (
    "Foreground partial extension build must call clearNeighborPages() before section->startBuild(renderSpec)"
)

# Verify openTextSettings() releases neighbors both on launch and before section.reset().
open_text_settings = extract_block(reader_cpp, "void EpubReaderActivity::openTextSettings(")
assert open_text_settings.count("clearNeighborPages();") >= 2, (
    "openTextSettings() must call clearNeighborPages() before opening TextSettingsActivity and before section.reset()"
)

# Verify backgroundBuildTick() preserves warm PSRAM neighbors when the heap gate passes
# and clears them on non-PSRAM or when the gate is tight.
bg_tick = extract_block(reader_cpp, "bool EpubReaderActivity::backgroundBuildTick()")
assert "#ifdef BOARD_HAS_PSRAM" in bg_tick and "clearNeighborPages();" in bg_tick, (
    "backgroundBuildTick() must gate neighbor eviction on BOARD_HAS_PSRAM while still clearing under pressure"
)

# Verify idlePrewarmTick() retains an adjacent loaded page even when prewarm stops early.
idle_prewarm = extract_block(reader_cpp, "void EpubReaderActivity::idlePrewarmTick()")
assert idle_prewarm.index("storeCachedNeighborPage(") < idle_prewarm.index("if (!prewarmed)"), (
    "idlePrewarmTick() must store loaded adjacent neighbor page before early return on !prewarmed"
)

# Verify prerenderAdjacentPage() reuses and populates the neighbor page cache.
prerender_adj = extract_block(reader_cpp, "void EpubReaderActivity::prerenderAdjacentPage(")
assert "findCachedNeighborPage(currentSpineIndex, target)" in prerender_adj and (
    "storeCachedNeighborPage(" in prerender_adj
), "prerenderAdjacentPage() must reuse and populate cachedNeighborPages"

harness = f"""
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <memory>

namespace HalDisplay {{
enum class GrayscaleMode {{ Overlay }};
}}

struct GrayscaleCaps {{
  bool asyncBase = false;
}};

struct FakeRenderer {{
  bool asyncBase = false;
  GrayscaleCaps grayscaleCapabilities(HalDisplay::GrayscaleMode) const {{ return {{asyncBase}}; }}
}};

struct FakeEsp {{
  uint32_t freeHeap = 200U * 1024U;
  uint32_t maxAllocHeap = 150U * 1024U;
  uint32_t getFreeHeap() const {{ return freeHeap; }}
  uint32_t getMaxAllocHeap() const {{ return maxAllocHeap; }}
}} ESP;

struct Page {{
  int id = 0;
  bool images = false;
  uint32_t approxBytes = 0;
  Page(int pageId, bool hasImgs = false, uint32_t bytes = 12U * 1024U)
      : id(pageId), images(hasImgs), approxBytes(bytes) {{
    ESP.freeHeap = ESP.freeHeap > approxBytes ? ESP.freeHeap - approxBytes : 0;
    ESP.maxAllocHeap = ESP.maxAllocHeap > approxBytes ? ESP.maxAllocHeap - approxBytes : 0;
  }}
  ~Page() {{
    ESP.freeHeap += approxBytes;
    ESP.maxAllocHeap += approxBytes;
  }}
  bool hasImages() const {{ return images; }}
}};

struct Section {{
  int currentPage = 0;
  bool building = false;
  uint32_t loadRequiresFreeHeap = 0;
  int loadCalls = 0;
  bool isBuilding() const {{ return building; }}
  std::unique_ptr<Page> loadPage(int pageNum) {{
    ++loadCalls;
    if (ESP.getFreeHeap() < loadRequiresFreeHeap) return nullptr;
    return std::make_unique<Page>(pageNum + 1000, false, 4U * 1024U);
  }}
}};

class EpubReaderActivity {{
 public:
  FakeRenderer renderer;
  std::unique_ptr<Section> section;
  int currentSpineIndex = 0;
  static constexpr size_t MAX_CACHED_NEIGHBOR_PAGES = 3;
  {cached_struct}
  std::array<CachedNeighborPage, MAX_CACHED_NEIGHBOR_PAGES> cachedNeighborPages{{}};
  uint32_t cachedNeighborPageSeq = 0;
  uint32_t cachedNeighborSectionGen = 1;
  uint32_t currentSectionLayoutSig = 0x12345678U;

  void clearNeighborPages();
  void pruneNeighborPages(int spineIndex, int currentPage, uint32_t layoutSig);
  bool evictNeighborPagesForRender(int spineIndex, int currentPage, uint32_t layoutSig, bool clearAll);
  const Page* findCachedNeighborPage(int spineIndex, int pageNumber) const;
  std::unique_ptr<Page> takeCachedNeighborPage(int spineIndex, int pageNumber);
  void storeCachedNeighborPage(int spineIndex, int pageNumber, std::unique_ptr<Page> page);

  std::unique_ptr<Page> loadCurrentPageViaRenderBookPath() {{
    {load_or_retry_snippet}
    return p;
  }}
}};

{methods}

int main() {{
  // 1. Store and retrieve for matching spine, page, layoutSig, sectionPtr, sectionGen.
  {{
    ESP.freeHeap = 200U * 1024U;
    ESP.maxAllocHeap = 150U * 1024U;
    EpubReaderActivity reader;
    reader.section = std::make_unique<Section>();
    reader.section->currentPage = 5;
    reader.currentSpineIndex = 2;

    reader.storeCachedNeighborPage(2, 5, std::make_unique<Page>(50));
    reader.storeCachedNeighborPage(2, 6, std::make_unique<Page>(60));
    reader.storeCachedNeighborPage(2, 4, std::make_unique<Page>(40));

    assert(reader.findCachedNeighborPage(2, 5) != nullptr);
    assert(reader.findCachedNeighborPage(2, 5)->id == 50);
    assert(reader.findCachedNeighborPage(2, 6) != nullptr);
    assert(reader.findCachedNeighborPage(2, 4) != nullptr);
    // Mismatched spine or non-cached page returns nullptr.
    assert(reader.findCachedNeighborPage(3, 5) == nullptr);
    assert(reader.findCachedNeighborPage(2, 7) == nullptr);

    // Ownership transfer clears the slot.
    auto taken = reader.takeCachedNeighborPage(2, 6);
    assert(taken != nullptr && taken->id == 60);
    assert(reader.findCachedNeighborPage(2, 6) == nullptr);
    assert(reader.takeCachedNeighborPage(2, 6) == nullptr);
  }}

  // 2. Generation change invalidates cached entries even when sectionPtr is identical.
  {{
    ESP.freeHeap = 200U * 1024U;
    ESP.maxAllocHeap = 150U * 1024U;
    EpubReaderActivity reader;
    reader.section = std::make_unique<Section>();
    reader.section->currentPage = 3;
    reader.currentSpineIndex = 1;

    reader.storeCachedNeighborPage(1, 3, std::make_unique<Page>(30));
    assert(reader.findCachedNeighborPage(1, 3) != nullptr);

    // Bump section generation (same pointer, same layoutSig, same spine/page).
    ++reader.cachedNeighborSectionGen;
    assert(reader.findCachedNeighborPage(1, 3) == nullptr);
    assert(reader.takeCachedNeighborPage(1, 3) == nullptr);
  }}

  // 3. Layout signature change invalidates cached entries.
  {{
    ESP.freeHeap = 200U * 1024U;
    ESP.maxAllocHeap = 150U * 1024U;
    EpubReaderActivity reader;
    reader.section = std::make_unique<Section>();
    reader.section->currentPage = 1;
    reader.storeCachedNeighborPage(0, 1, std::make_unique<Page>(10));
    reader.currentSectionLayoutSig ^= 1U;
    assert(reader.findCachedNeighborPage(0, 1) == nullptr);
  }}

  // 4. Image pages, building sections, and pages farther than +/-1 are never cached.
  {{
    ESP.freeHeap = 200U * 1024U;
    ESP.maxAllocHeap = 150U * 1024U;
    EpubReaderActivity reader;
    reader.section = std::make_unique<Section>();
    reader.section->currentPage = 5;

    reader.storeCachedNeighborPage(0, 5, std::make_unique<Page>(50, /*hasImgs=*/true));
    assert(reader.findCachedNeighborPage(0, 5) == nullptr);

    reader.storeCachedNeighborPage(0, 7, std::make_unique<Page>(70));
    assert(reader.findCachedNeighborPage(0, 7) == nullptr);

    reader.section->building = true;
    reader.storeCachedNeighborPage(0, 5, std::make_unique<Page>(51));
    assert(reader.findCachedNeighborPage(0, 5) == nullptr);
  }}

  // 5. Eviction relieves heap pressure before render and returns false if still short.
  {{
    ESP.freeHeap = 130U * 1024U;
    ESP.maxAllocHeap = 90U * 1024U;
    EpubReaderActivity reader;
    reader.renderer.asyncBase = false;  // minFree=72 KiB, minMaxAlloc=48 KiB
    reader.section = std::make_unique<Section>();
    reader.section->currentPage = 5;

    reader.storeCachedNeighborPage(0, 4, std::make_unique<Page>(40, false, 16U * 1024U));
    reader.storeCachedNeighborPage(0, 6, std::make_unique<Page>(60, false, 16U * 1024U));
    // Simulate heap drop below 72 KiB threshold while neighbors hold 32 KiB.
    ESP.freeHeap = 60U * 1024U;
    ESP.maxAllocHeap = 40U * 1024U;
    const bool canCache = reader.evictNeighborPagesForRender(0, 5, reader.currentSectionLayoutSig, false);
    assert(canCache);
    assert(ESP.getFreeHeap() >= 72U * 1024U);
    assert(ESP.getMaxAllocHeap() >= 48U * 1024U);
    // Page 4 was older (LRU) than page 6 at equal distance 1, so page 4 was evicted first.
    assert(reader.findCachedNeighborPage(0, 4) == nullptr);
    assert(reader.findCachedNeighborPage(0, 6) != nullptr);

    // clearAll unconditionally empties the cache and disables caching for this render.
    assert(!reader.evictNeighborPagesForRender(0, 5, reader.currentSectionLayoutSig, true));
    assert(reader.findCachedNeighborPage(0, 6) == nullptr);

    // If still below threshold even with empty cache, returns false.
    ESP.freeHeap = 30U * 1024U;
    assert(!reader.evictNeighborPagesForRender(0, 5, reader.currentSectionLayoutSig, false));
  }}

  // 6. Cache-miss load that fails while neighbors are cached succeeds after clearing them.
  {{
    ESP.freeHeap = 140U * 1024U;
    ESP.maxAllocHeap = 100U * 1024U;
    EpubReaderActivity reader;
    reader.section = std::make_unique<Section>();
    reader.section->currentPage = 5;
    reader.currentSpineIndex = 0;

    // Cache page 4 (neighbor of both 5 and 5's view, stays cached across prune for page 5).
    reader.storeCachedNeighborPage(0, 4, std::make_unique<Page>(40, false, 20U * 1024U));
    assert(reader.findCachedNeighborPage(0, 4) != nullptr);

    // Page 5 is a cache miss; require more heap than currently free (120 KiB),
    // but less than heap available once page 4 (20 KiB) is cleared (140 KiB).
    reader.section->loadRequiresFreeHeap = 130U * 1024U;
    auto loaded = reader.loadCurrentPageViaRenderBookPath();
    assert(loaded != nullptr);
    assert(loaded->id == 1005);
    assert(reader.section->loadCalls == 2);
    assert(reader.findCachedNeighborPage(0, 4) == nullptr);
  }}

  return 0;
}}
"""

with tempfile.TemporaryDirectory() as directory:
    path = Path(directory)
    src = path / "neighbor_page_cache.cpp"
    exe = path / "neighbor_page_cache"
    src.write_text(harness, encoding="utf-8")
    subprocess.run(
        ["c++", "-std=c++20", "-Wall", "-Wextra", "-Werror", str(src), "-o", str(exe)],
        check=True,
    )
    subprocess.run([str(exe)], check=True)

print("Neighbor page cache regression checks passed")
