"""Run with python3 test/test_bookmark_toggle_and_jump.py (requires a host C++ compiler)."""

from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
source = (ROOT / "src/activities/reader/EpubReaderActivity.cpp").read_text()


def function(signature):
    return signature + source.split(signature, 1)[1].split("\n}\n", 1)[0] + "\n}\n"


def block(start, end):
    return start + source.split(start, 1)[1].split(end, 1)[0] + end


functions = "".join(
    function(signature)
    for signature in (
        "void EpubReaderActivity::applyProgressChange(const ProgressChangeResult& sync) {",
        "void EpubReaderActivity::clearDeferredReposition() {",
        "std::optional<BookmarkPage::Anchor> EpubReaderActivity::resolveBookmarkAnchor(",
        "bool EpubReaderActivity::finishLayoutForToggle() {",
        "bool EpubReaderActivity::addBookmark() {",
        "void EpubReaderActivity::updateBookmarkFlag() {",
    )
)
build_error = block("  const auto showBuildError = [this]", "\n  };\n")
menu_toggle = block("  if (action == MA::TOGGLE_BOOKMARK) {\n    // No child", "\n    return;\n  }\n")

harness = r"""
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "util/BookmarkPage.h"

#define LOG_DBG(...)
#define LOG_ERR(...)
#define tr(id) ""
struct RenderLock {
  RenderLock() {}
};
struct ReaderRenderSpec {};
struct { ReaderRenderSpec readerRenderSpec(int, int) { return {}; } } SETTINGS;
struct GfxRenderer {
  struct FrameBufferLoan { explicit FrameBufferLoan(GfxRenderer&) {} };
  void clearScreen() {}
} renderer;
struct { void drawButtonHints(GfxRenderer&, int, int, int, int) {} void drawPopup(GfxRenderer&, const char*) {} } GUI;
struct Labels { int btn1 = 0, btn2 = 0, btn3 = 0, btn4 = 0; };
struct { Labels mapLabels(const char*, const char*, const char*, const char*) { return {}; } } mappedInput;
static int idled = 0;
struct { void controllerIdle() { idled++; } } display;
struct BoardConfig { static bool isEegoA4() { return true; } };
static uint32_t millis() { return 1; }

struct Epub {
  int getSpineItemsCount() const { return 2; }
  size_t getCumulativeSpineItemSize(int i) const { return 8000 * (i + 1); }
  size_t getBookSize() const { return 16000; }
  int getSpineIndexForSize(size_t size) const { return size < 8000 ? 0 : 1; }
  std::string getPath() const { return "/book.epub"; }
};
struct Section {
  int currentPage = 0, pageCount = 4;
  bool building = false, partial = false, buildFails = false;
  bool isBuilding() const { return building; }
  bool isPartial() const { return partial; }
  int estimatedTotalPages() const { return building || partial ? 10 : pageCount; }
  bool startBuild(const ReaderRenderSpec&) { return building = true; }
  bool buildSomeMore(int) {
    if (buildFails) return false;
    building = partial = false;
    pageCount = 10;
    return true;
  }
  std::optional<uint32_t> getVisibleTextOffsetForPage(uint16_t page) const { return page * 500u; }
  std::optional<uint16_t> getPageForVisibleTextOffset(uint32_t offset, bool = false) const { return offset / 500; }
  std::string getTextFromSectionFile() { return "text"; }
};

static int lookups = 0;
struct XPathTextPosition { uint32_t visibleTextOffset = 0; };
struct ChapterXPathResolver {
  static std::optional<XPathTextPosition> findVisibleTextOffsetForXPath(const std::shared_ptr<Epub>&, int,
                                                                        const std::string&) {
    lookups++;
    return XPathTextPosition{100};
  }
  static bool targetsImage(const std::string&) { return false; }
  static bool isChapterStart(const std::string&) { return false; }
};
struct SavedProgressPosition { float percentage = 0; std::string xpath = "x"; };
static void (*whileBuildingXPath)() = nullptr;
struct ProgressMapper {
  static SavedProgressPosition toSavedProgress(const std::shared_ptr<Epub>&, int) {
    if (whileBuildingXPath) whileBuildingXPath();
    return {};
  }
};
struct BookmarkFile { static bool save(const std::string&, const std::vector<BookmarkEntry>&) { return true; } };
struct BookmarkUtil { static std::string sanitizeBookmarkSummary(const std::string& s) { return s; } };
struct ProgressChangeResult {
  int spineIndex = 0, page = 0;
  bool hasVisibleTextOffset = false;
  uint32_t visibleTextOffset = 0;
  std::optional<BookmarkPage::Jump> bookmark;
};
struct MA { static constexpr int TOGGLE_BOOKMARK = 1; };

struct EpubReaderActivity {
  std::shared_ptr<Epub> epub = std::make_shared<Epub>();
  std::unique_ptr<Section> section = std::make_unique<Section>();
  std::vector<BookmarkEntry> cachedBookmarks;
  BookmarkPage::Anchors bookmarkAnchors;
  std::optional<BookmarkPage::Jump> pendingBookmarkJump;
  std::optional<uint32_t> pendingOffsetJump, cachedVisibleTextOffset;
  int currentSpineIndex = 0, nextPageNumber = 0, cachedChapterTotalPageCount = 0, pagesUntilFullRefresh = 0;
  int buildViewportWidth = 1, buildViewportHeight = 1;
  bool currentPageBookmarked = false, bookmarkRemoved = false, pageBufferStale = false;
  bool showBookmarkMessage = false, automaticPageTurnActive = false, roomForBuild = true;
  uint32_t bookmarkMessageTime = 0;

  void requestUpdate() {}
  bool makeRoomForChapterBuild() { return roomForBuild; }
  int getCurrentPosition() { return 0; }

  void applyProgressChange(const ProgressChangeResult& sync);
  void clearDeferredReposition();
  std::optional<BookmarkPage::Anchor> resolveBookmarkAnchor(int spineIndex, const std::string& xpath) const;
  bool finishLayoutForToggle();
  bool addBookmark();
  void updateBookmarkFlag();

  void failBuild() {
""" + build_error + r"""    showBuildError();
  }
  void toggleFromMenu() {
    const int action = MA::TOGGLE_BOOKMARK;
""" + menu_toggle + r"""  }
};
""" + functions + r"""
static EpubReaderActivity* active = nullptr;

static BookmarkEntry offsetless(int page) {
  BookmarkEntry entry;
  entry.xpath = "/body/DocFragment[1]/body/p[" + std::to_string(page + 1) + "]";
  entry.computedChapterPageCount = 7;
  entry.computedChapterProgress = page;
  return entry;
}

int main() {
  {  // A toggle that cannot happen says so, and no message is shown.
    EpubReaderActivity reader;
    reader.cachedBookmarks = {offsetless(1)};
    reader.section->partial = true;
    reader.roomForBuild = false;
    reader.toggleFromMenu();
    assert(!reader.showBookmarkMessage && reader.cachedBookmarks.size() == 1);
    reader.roomForBuild = true;
    reader.section->buildFails = true;
    reader.toggleFromMenu();
    assert(!reader.showBookmarkMessage && !reader.section);
    assert(!reader.addBookmark());
  }
  {  // The chapter replaced while the XPath was built.
    EpubReaderActivity reader;
    active = &reader;
    whileBuildingXPath = [] { active->section.reset(); };
    reader.toggleFromMenu();
    assert(!reader.showBookmarkMessage && reader.cachedBookmarks.empty());
    whileBuildingXPath = nullptr;
  }
  {  // A toggle that happens does show the message; a finished build idles the A4 panel first.
    EpubReaderActivity reader;
    reader.cachedBookmarks = {offsetless(1)};
    reader.section->partial = true;
    idled = 0;
    reader.toggleFromMenu();
    assert(reader.showBookmarkMessage && idled == 1);
  }
  {  // The page icon: no lookup in an unfinished chapter, then one per render.
    EpubReaderActivity reader;
    reader.cachedBookmarks = {offsetless(1), offsetless(2), offsetless(3)};
    lookups = 0;
    reader.section->building = true;
    reader.updateBookmarkFlag();
    reader.section->building = false;
    reader.section->partial = true;
    reader.updateBookmarkFlag();
    assert(lookups == 0);
    reader.section->partial = false;
    reader.updateBookmarkFlag();
    assert(lookups == 1);
    reader.updateBookmarkFlag();
    reader.updateBookmarkFlag();
    reader.updateBookmarkFlag();
    assert(lookups == 3);
  }
  {  // A jump to a chapter that is not loaded waits; a failed build or another move drops it.
    EpubReaderActivity reader;
    ProgressChangeResult jump;
    jump.bookmark = BookmarkPage::Jump{};
    jump.bookmark->position.spineIndex = 1;
    jump.bookmark->position.hasOffset = true;
    reader.applyProgressChange(jump);
    assert(reader.pendingBookmarkJump && reader.pendingOffsetJump && !reader.section);
    reader.failBuild();
    assert(!reader.pendingBookmarkJump && !reader.pendingOffsetJump);
    reader.applyProgressChange(jump);
    reader.clearDeferredReposition();
    assert(!reader.pendingBookmarkJump && !reader.pendingOffsetJump);
    jump.bookmark->position.spineIndex = 2;
    reader.applyProgressChange(jump);
    assert(!reader.pendingBookmarkJump);
  }
  return 0;
}
"""

with tempfile.TemporaryDirectory() as tmp:
    cpp = Path(tmp) / "bookmark_reader.cpp"
    exe = Path(tmp) / "bookmark_reader"
    cpp.write_text(harness)
    subprocess.run(["c++", "-std=c++20", "-Wall", "-Wextra", "-Werror", f"-I{ROOT / 'src'}", str(cpp), "-o", str(exe)],
                   check=True)
    subprocess.run([str(exe)], check=True)

print("Bookmark toggle and pending jump checks passed")
