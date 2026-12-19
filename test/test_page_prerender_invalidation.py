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
    "  if (!std::exchange(prerenderTurnPending, false)) pagePrerender.valid = false;"
    + source.split("  if (!std::exchange(prerenderTurnPending, false)) pagePrerender.valid = false;", 1)[1].split(
        "\n  pagePrerender.valid = false;", 1
    )[0]
)

harness = r"""
#include <cassert>
#include <cstdint>
#include <memory>
#include <utility>

// Only fields the prerender check reads; paragraph indent is not in the signature.
struct Spec { int fontId; int indent; };
inline uint32_t readerRenderSpecSignature(const Spec& spec) { return static_cast<uint32_t>(spec.fontId) + 1; }
struct Settings {
  bool textAntiAliasing = true;
  int fontId = 7, indent = 2;
  Spec readerRenderSpec(int, int) const { return {fontId, indent}; }
  void saveToFile() {}
} SETTINGS;
struct RenderLock {
  RenderLock() {}
  ~RenderLock() {}
};
struct Renderer {
  int getOrientation() const { return 0; }
  size_t getBufferSize() const { return 100; }
  bool hasFrameBuffer() const { return true; }
} renderer;
struct FontSystem { void ensureLoaded(Renderer&) {} } sdFontSystem;
struct Section { int currentPage = 4, pageCount = 9; };
struct Page { bool hasImages() const { return false; } };

struct Reader {
  static constexpr bool PRERENDER_BUILT = true;
  struct {
    bool valid = false;
    int spine = 0, page = 0, pageCount = 0, fontId = 0, marginLeft = 0, marginTop = 0;
    uint32_t layoutSignature = 0;
    uint8_t orientation = 0;
    size_t planeBytes = 0;
  } pagePrerender;
  bool prerenderTurnPending = false;
  int idlePrewarmOffset = 0;
  std::unique_ptr<Section> section = std::make_unique<Section>();
  int currentSpineIndex = 3, cachedSpineIndex = 0, cachedChapterTotalPageCount = 0, nextPageNumber = 0;
  int buildViewportWidth = 480, buildViewportHeight = 800;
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
    const int fontId = SETTINGS.fontId, orientedMarginLeft = 5, orientedMarginTop = 6;
    auto page = std::make_unique<Page>();
""" + take_hit + r""";
    return prerenderHit;
  }

  // What prerenderAdjacentPage() leaves behind, and what a page turn sets.
  void prerenderNextPageAndTurn() {
    pagePrerender = {true, currentSpineIndex, section->currentPage, section->pageCount, SETTINGS.fontId, 5, 6,
                     readerRenderSpecSignature(SETTINGS.readerRenderSpec(0, 0)), 0, renderer.getBufferSize()};
    prerenderTurnPending = true;
  }
};

int main() {
  Reader reader;
  reader.prerenderNextPageAndTurn();
  assert(reader.renderTakesPrerender());

  // A text setting changes between the turn and its render, from the toolbar
  // (applyReaderTextSettings) or the classic menu (a bare section.reset()).
  // The rebuilt chapter keeps its page count and the signature does not see
  // the indent.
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

  // A repaint that does not follow a turn never uses the prerender.
  reader.prerenderNextPageAndTurn();
  reader.prerenderTurnPending = false;
  assert(!reader.renderTakesPrerender());
  return 0;
}
"""

with tempfile.TemporaryDirectory() as tmp:
    cpp = Path(tmp) / "prerender.cpp"
    exe = Path(tmp) / "prerender"
    cpp.write_text(harness)
    subprocess.run(["c++", "-std=c++20", "-Wall", "-Wextra", "-Werror", str(cpp), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)

print("Page prerender invalidation checks passed")
