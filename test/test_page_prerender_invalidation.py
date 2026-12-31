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
predict_images = source[source.index("bool canPredictImages() {"):].split("\n}\n", 1)[0] + "\n}\n"
take_hit = (
    "  const int turnDirection = std::exchange(pendingTurnDirection, 0);"
    + source.split("  const int turnDirection = std::exchange(pendingTurnDirection, 0);", 1)[1].split(
        "\n  pagePrerender.valid = false;", 1
    )[0]
)

harness = r"""
#include <cassert>
#include <cstdint>
#include <memory>
#include <utility>

struct CrossPointSettings {
  enum ImageMode { IMAGES_DISPLAY, IMAGES_DISPLAY_BW };
  ImageMode imageRendering = IMAGES_DISPLAY;
  bool textAntiAliasing = true;
  int indent = 2;
  void saveToFile() {}
} SETTINGS;
struct Display {
  bool inverted = false;
  bool isInverted() const { return inverted; }
} display;
""" + predict_images + r"""
struct RenderLock {
  RenderLock() {}
  ~RenderLock() {}
};
struct Renderer {
  size_t getBufferSize() const { return 100; }
  bool hasFrameBuffer() const { return true; }
} renderer;
struct FontSystem { void ensureLoaded(Renderer&) {} } sdFontSystem;
struct Section { int currentPage = 4, pageCount = 9; };
struct Page {
  bool images = false;
  bool hasImages() const { return images; }
};

struct Reader {
  static constexpr bool PRERENDER_BUILT = true;
  struct {
    bool valid = false;
    int page = 0, pageCount = 0;
    size_t planeBytes = 0;
  } pagePrerender;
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
  bool renderTakesPrerender(bool images = false) {
    auto page = std::make_unique<Page>();
    page->images = images;
""" + take_hit + r""";
    return prerenderHit;
  }

  // What prerenderAdjacentPage() leaves behind, and what a page turn sets.
  void prerenderNextPageAndTurn() {
    pagePrerender = {true, section->currentPage, section->pageCount, renderer.getBufferSize()};
    pendingTurnDirection = 1;
  }
};

int main() {
  Reader reader;
  reader.prerenderNextPageAndTurn();
  assert(reader.renderTakesPrerender());

  // Illustrated hits require the A4's normal polarity and full image mode.
  reader.prerenderNextPageAndTurn();
  assert(reader.renderTakesPrerender(true) == bool(FREEINK_DEVICE_EEGO_A4));
  reader.prerenderNextPageAndTurn();
  display.inverted = true;
  assert(!reader.renderTakesPrerender(true));
  display.inverted = false;
  reader.prerenderNextPageAndTurn();
  SETTINGS.imageRendering = CrossPointSettings::IMAGES_DISPLAY_BW;
  assert(!reader.renderTakesPrerender(true));
  SETTINGS.imageRendering = CrossPointSettings::IMAGES_DISPLAY;
  reader.prerenderNextPageAndTurn();
  SETTINGS.textAntiAliasing = false;
  assert(!reader.renderTakesPrerender(true));
  SETTINGS.textAntiAliasing = true;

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
  return 0;
}
"""

with tempfile.TemporaryDirectory() as tmp:
    cpp = Path(tmp) / "prerender.cpp"
    exe = Path(tmp) / "prerender"
    cpp.write_text(harness)
    for a4 in (0, 1):
        subprocess.run(
            ["c++", "-std=c++20", "-Wall", "-Wextra", "-Werror", f"-DFREEINK_DEVICE_EEGO_A4={a4}",
             str(cpp), "-o", str(exe)],
            check=True,
        )
        subprocess.run([str(exe)], check=True)

print("Page prerender invalidation checks passed")
