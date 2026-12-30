"""Run with python3 test/test_page_prerender_invalidation.py (requires a host C++ compiler)."""

from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
source = (ROOT / "src/activities/reader/EpubReaderActivity.cpp").read_text()
apply_settings = source.split("void EpubReaderActivity::applyReaderTextSettings() {", 1)[1].split("\n}\n", 1)[0]
rebuild = "    idlePrewarmOffset = 0;\n" + source.split("  if (!section) {\n    idlePrewarmOffset = 0;\n", 1)[1].split(
    "    const auto filepath", 1
)[0]
take_hit = (
    "  const int turnDirection = std::exchange(pendingTurnDirection, 0);"
    + source.split("  const int turnDirection = std::exchange(pendingTurnDirection, 0);", 1)[1].split(
        "\n  pagePrerender.valid = false;", 1
    )[0]
)

harness = r"""
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <memory>
#include <utility>

struct Settings {
  bool textAntiAliasing = true;
  int indent = 2;
  void saveToFile() {}
} SETTINGS;
struct RenderLock {
  RenderLock() {}
  ~RenderLock() {}
};
struct PackedPage {
  size_t bytes = 0;
  size_t length() const { return bytes; }
  void clear() { bytes = 0; }
};
struct FontCacheManager {
  PackedPage page;
  PackedPage& nextPage() { return page; }
} fontCaches;
struct Renderer {
  bool gray = true;
  bool supported() const { return gray; }
  const Renderer& grayscaleCapabilities() const { return *this; }
  FontCacheManager* getFontCacheManager() { return &fontCaches; }
  size_t getBufferSize() const { return 100; }
  bool hasFrameBuffer() const { return true; }
} renderer;
struct FontSystem { void ensureLoaded(Renderer&) {} } sdFontSystem;
struct Section { int currentPage = 4, pageCount = 9; };
struct Page { bool hasImages() const { return false; } };

// With PSRAM the next page is kept as pixels, without it packed.
template <bool PRERENDER_BUILT>
struct Reader {
  struct {
    bool valid = false;
    int page = 0, pageCount = 0;
    size_t planeBytes = 0;
    bool packed = false;
    bool packedGrayText = false;
  } pagePrerender;
  int pageFontId = 7, pageMarginLeft = 5, pageMarginTop = 6;
  int fontId = 7, orientedMarginLeft = 5, orientedMarginTop = 6;
  int8_t pendingTurnDirection = 0;
  int idlePrewarmOffset = 0;
  std::unique_ptr<Section> section = std::make_unique<Section>();
  int currentSpineIndex = 3, cachedSpineIndex = 0, cachedChapterTotalPageCount = 0, nextPageNumber = 0;
  void rememberCurrentContentOffset() {}

  void applyReaderTextSettings() {""" + apply_settings + r"""
  }

  // renderBook() lays the chapter out again after any section.reset().
  void rebuildSection() {
    if (!section) {""" + rebuild + r"""      section = std::make_unique<Section>();
    }
  }

  // The start of renderContents(): is the prerendered page used?
  bool renderTakesPrerender() {
    auto page = std::make_unique<Page>();
""" + take_hit + r""";
    return PRERENDER_BUILT ? prerenderHit : packedHit;
  }

  // What prerenderAdjacentPage() leaves behind, and what a page turn sets.
  void prerenderNextPageAndTurn() {
    pagePrerender = {true, section->currentPage, section->pageCount, renderer.getBufferSize(), !PRERENDER_BUILT,
                     SETTINGS.textAntiAliasing && renderer.gray};
    fontCaches.page.bytes = PRERENDER_BUILT ? 0 : renderer.getBufferSize();
    pendingTurnDirection = 1;
  }
};

template <bool PRERENDER_BUILT>
void check() {
  Reader<PRERENDER_BUILT> reader;
  reader.prerenderNextPageAndTurn();
  assert(reader.renderTakesPrerender());

  // An inverted panel can lose grayscale support while the user's AA setting stays on.
  reader.prerenderNextPageAndTurn();
  renderer.gray = false;
  assert(!reader.renderTakesPrerender());
  if (!PRERENDER_BUILT) reader.prerenderNextPageAndTurn();
  renderer.gray = true;
  if (!PRERENDER_BUILT) assert(!reader.renderTakesPrerender());

  // A text setting changes between the turn and its render, from the toolbar
  // (applyReaderTextSettings) or the classic menu (a bare section.reset()).
  // The rebuilt chapter keeps its page and page count, so only the reload
  // drops the prerendered page.
  reader.prerenderNextPageAndTurn();
  SETTINGS.indent = 3;
  reader.applyReaderTextSettings();
  reader.rebuildSection();
  assert(!reader.renderTakesPrerender());

  reader.prerenderNextPageAndTurn();
  SETTINGS.indent = 4;
  reader.section.reset();
  reader.rebuildSection();
  assert(!reader.renderTakesPrerender());

  // A turn into another chapter also leaves a direction pending, backward
  // here. The chapter reload drops the prerendered page.
  reader.prerenderNextPageAndTurn();
  reader.pendingTurnDirection = -1;
  reader.section.reset();
  reader.rebuildSection();
  assert(!reader.renderTakesPrerender());

  // A repaint that does not follow a turn never uses the prerender.
  reader.prerenderNextPageAndTurn();
  reader.pendingTurnDirection = 0;
  assert(!reader.renderTakesPrerender());

  if (PRERENDER_BUILT) return;
  // Bold Han changes the packed black plane even before any gray ink is added.
  for (bool aa : {true, false}) {
    SETTINGS.textAntiAliasing = aa;
    reader.prerenderNextPageAndTurn();
    SETTINGS.textAntiAliasing = !aa;
    assert(!reader.renderTakesPrerender());
    assert(fontCaches.page.length() == 0);
  }
  // Nor does a page that was packed for another font or margin, or only in part.
  reader.prerenderNextPageAndTurn();
  reader.fontId = 8;
  assert(!reader.renderTakesPrerender());
  assert(fontCaches.page.length() == 0);
  reader.prerenderNextPageAndTurn();
  reader.orientedMarginTop = 9;
  assert(!reader.renderTakesPrerender());
  reader.prerenderNextPageAndTurn();
  fontCaches.page.bytes /= 2;
  assert(!reader.renderTakesPrerender());
}

int main() {
  check<true>();
  check<false>();
}
"""

with tempfile.TemporaryDirectory() as tmp:
    cpp = Path(tmp) / "prerender.cpp"
    exe = Path(tmp) / "prerender"
    cpp.write_text(harness)
    subprocess.run(["c++", "-std=c++20", "-Wall", "-Wextra", "-Werror", str(cpp), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)

print("Page prerender invalidation checks passed")
