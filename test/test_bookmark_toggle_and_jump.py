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
        "void EpubReaderActivity::loadCachedBookmarks() {",
        "void EpubReaderActivity::restoreSavedPosition() {",
    )
)
build_error = block("  const auto showBuildError = [this]", "\n  };\n")
load_failed = '    if (!p) {\n      LOG_ERR("ERS", "Failed to load page'
page_load = load_failed + source.split(load_failed, 1)[1].split("    currentPageVisibleOffset = p->", 1)[0]
follow_up = block("    markPageRendered();\n", "requestUpdate();\n")
retry_offset = block("    const bool explicitOffsetJump", ": cachedVisibleTextOffset;\n")
retry_land = block("    // Taken now:", "BookmarkPage::targetPage(bookmarkJump->position, *section);\n    }\n")
build_done = block("  if (section->isBuildComplete() &&", "\n  }\n")
menu_toggle = block("  if (action == MA::TOGGLE_BOOKMARK) {\n    // No child", "\n    return;\n  }\n")

harness = r"""
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "util/BookmarkPage.h"

#define LOG_DBG(...)
#define LOG_ERR(...)
#define tr(id) ""
static void (*onLock)() = nullptr;
struct RenderLock {
  RenderLock() {
    if (onLock) onLock();
  }
};
struct ReaderRenderSpec {};
struct { ReaderRenderSpec readerRenderSpec(int, int) { return {}; } } SETTINGS;
struct GfxRenderer {
  struct FrameBufferLoan { explicit FrameBufferLoan(GfxRenderer&) {} };
  void clearScreen() {}
  template <typename... A> void drawCenteredText(A&&...) {}
  void displayBuffer() {}
} renderer;
#define UI_12_FONT_ID 0
struct EpdFontFamily { static constexpr int BOLD = 1; };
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
  bool building = false, partial = false, buildFails = false, unreadable = false;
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
  std::optional<uint32_t> getVisibleTextOffsetForPage(uint16_t page) const {
    if (unreadable) return std::nullopt;
    return page * 500u;
  }
  bool isBuildComplete() const { return !building && !partial; }
  void abandonBuild() {}
  void clearCache() {}
  std::optional<uint16_t> getPageForVisibleTextOffset(uint32_t offset, bool = false) const { return offset / 500; }
  std::string getTextFromSectionFile() { return "text"; }
};

static int lookups = 0;
static uint32_t anchorOffset = 100;
static bool unresolvable = false;
struct XPathTextPosition { uint32_t visibleTextOffset = 0; };
struct ChapterXPathResolver {
  static std::optional<XPathTextPosition> findVisibleTextOffsetForXPath(const std::shared_ptr<Epub>&, int,
                                                                        const std::string&) {
    lookups++;
    if (unresolvable) return std::nullopt;
    return XPathTextPosition{anchorOffset};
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
struct BookmarkFile {
  static bool save(const std::string&, const std::vector<BookmarkEntry>&) { return true; }
  static void load(const std::string&, std::vector<BookmarkEntry>& list) { list.clear(); }
};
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
  bool pageLoadFailed = false, lastSavedAtEnd = false;
  std::optional<std::pair<int, int>> bookmarkDeferredAt;
  int pendingManualTurn = 0;
  std::optional<uint16_t> pendingPageJump;
  std::string pendingAnchor;
  int cachedSpineIndex = 0, footnoteDepth = 0;
  struct SavedPosition { int spineIndex, pageNumber; };
  SavedPosition savedPositions[1] = {};
  int updates = 0, pageLoadRetryCount = 0;
  static constexpr int MAX_PAGE_LOAD_RETRIES = 3;

  void requestUpdate() { updates++; }
  bool applyDeferredReposition() { return false; }
  bool onLastPageOfBook() const { return false; }
  bool makeRoomForChapterBuild() { return roomForBuild; }
  int getCurrentPosition() { return 0; }

  void applyProgressChange(const ProgressChangeResult& sync);
  void clearDeferredReposition();
  std::optional<BookmarkPage::Anchor> resolveBookmarkAnchor(int spineIndex, const std::string& xpath) const;
  bool finishLayoutForToggle();
  bool addBookmark();
  void updateBookmarkFlag();
  void loadCachedBookmarks();

  void restoreSavedPosition();
  // renderBook()'s second try after a failed build: a new chapter, then the pending jump.
  void retry() {
    section = std::make_unique<Section>();
    section->pageCount = 10;
    bookmarkAnchors.forgetFailures();
""" + retry_offset + retry_land + r"""  }
  void showPendingSyncSaveError() {}
  void loadShownPage(const bool p) {
""" + page_load + r"""    markPageRendered();
  }
  void markPageRendered() {}
  void afterPageShown() {
""" + follow_up + r"""  }
  // renderBook() from the icon on; a released chapter is rebuilt at once, as createSectionFile() does.
  void render(const bool loads, const bool building = false) {
    if (!section) {
      bookmarkAnchors.forgetFailures();
      section = std::make_unique<Section>();
      section->building = building;
      section->currentPage = nextPageNumber;
    }
    updateBookmarkFlag();
    loadShownPage(loads);
    if (loads) afterPageShown();
  }
  bool finishBackgroundBuild() {
""" + build_done + r"""    return false;
  }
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
  {  // The page icon: no lookup in an unfinished chapter; one on a page's first render, the rest on the next.
    EpubReaderActivity reader;
    reader.cachedBookmarks = {offsetless(1), offsetless(2), offsetless(3)};
    lookups = 0;
    reader.updateBookmarkFlag();
    assert(lookups == 1);
    reader.updateBookmarkFlag();
    assert(lookups == 3);

    EpubReaderActivity unfinished;
    unfinished.cachedBookmarks = reader.cachedBookmarks;
    lookups = 0;
    unfinished.section->building = true;
    unfinished.updateBookmarkFlag();
    unfinished.section->building = false;
    unfinished.section->partial = true;
    unfinished.updateBookmarkFlag();
    assert(lookups == 0);
    unfinished.section->partial = false;
    unfinished.updateBookmarkFlag();  // the page is already on screen: this is its follow-up
    assert(lookups == 3);
  }
  {  // A jump to a chapter that is not loaded waits, survives a failed build, and lands on retry.
    EpubReaderActivity reader;
    ProgressChangeResult jump;
    jump.bookmark = BookmarkPage::Jump{};
    jump.bookmark->position = {1, true, 3500, 2, 7};
    reader.applyProgressChange(jump);
    assert(reader.pendingBookmarkJump && reader.pendingOffsetJump && !reader.section);
    reader.failBuild();
    reader.retry();
    assert(reader.section->currentPage == 7);

    ProgressChangeResult passage;
    passage.spineIndex = 1;
    passage.hasVisibleTextOffset = true;
    passage.visibleTextOffset = 2000;
    reader.section.reset();
    reader.applyProgressChange(passage);
    reader.failBuild();
    reader.retry();
    assert(reader.section->currentPage == 4);
  }
  {  // After a failed build, choosing something else is not moved by the jump left behind.
    ProgressChangeResult jump;
    jump.bookmark = BookmarkPage::Jump{};
    jump.bookmark->position = {1, true, 3500, 7, 10};
    ProgressChangeResult passage;
    passage.spineIndex = 0;
    passage.hasVisibleTextOffset = true;
    passage.visibleTextOffset = 1000;

    EpubReaderActivity reader;
    reader.applyProgressChange(jump);
    reader.failBuild();
    reader.applyProgressChange(passage);
    assert(!reader.pendingBookmarkJump);
    reader.retry();
    assert(reader.currentSpineIndex == 0 && reader.section->currentPage == 2);

    reader.section.reset();
    reader.applyProgressChange(jump);
    reader.failBuild();
    reader.clearDeferredReposition();  // contents, percent, scrub, links
    assert(!reader.pendingBookmarkJump && !reader.pendingOffsetJump);

    reader.applyProgressChange(jump);
    reader.failBuild();
    reader.footnoteDepth = 1;
    reader.savedPositions[0] = {0, 3};
    reader.restoreSavedPosition();  // Back
    reader.retry();
    assert(reader.currentSpineIndex == 0 && reader.section->currentPage == 3);

    jump.bookmark->position.spineIndex = 2;
    reader.applyProgressChange(jump);
    assert(!reader.pendingBookmarkJump);
  }
  {  // A lookup that failed for the icon is tried again when the bookmark is chosen.
    EpubReaderActivity reader;
    reader.cachedBookmarks = {offsetless(3)};
    unresolvable = true;
    reader.updateBookmarkFlag();
    unresolvable = false;
    anchorOffset = 500;
    ProgressChangeResult jump;
    jump.bookmark = BookmarkPage::Jump{BookmarkPage::locate(reader.cachedBookmarks[0], *reader.epub),
                                       reader.cachedBookmarks[0].xpath};
    reader.applyProgressChange(jump);
    assert(reader.section->currentPage == 1);  // the page ratio would say 2
    anchorOffset = 100;
  }
  {  // Nor does a toggle delete an entry from the page the ratio guessed.
    EpubReaderActivity reader;
    reader.cachedBookmarks = {offsetless(3)};
    reader.section->currentPage = 2;
    unresolvable = true;
    reader.updateBookmarkFlag();
    assert(reader.currentPageBookmarked);
    unresolvable = false;  // the XPath names page 0
    assert(reader.addBookmark() && reader.cachedBookmarks.size() == 2);
  }
  {  // A page that fails to load is retried where it was, then stepped off so a press can leave it.
    EpubReaderActivity reader;
    reader.nextPageNumber = 1;
    reader.section->currentPage = 3;
    for (int retry = 0; retry < 3; retry++) {
      reader.render(false);
      assert(!reader.section && reader.nextPageNumber == 3);
    }
    reader.render(false);
    assert(reader.nextPageNumber == 2);
  }
  {  // A page that never loads asks for a bounded number of renders.
    EpubReaderActivity reader;
    reader.cachedBookmarks = {offsetless(1), offsetless(2), offsetless(3)};
    unresolvable = true;
    int renders = 0;
    do {
      reader.updates = 0;
      reader.render(false);
      renders++;
    } while (reader.updates && renders < 50);
    assert(renders == 4);
    unresolvable = false;
  }
  {  // Nor does a page that loads while the chapter builds and fails once the build has finished.
    EpubReaderActivity reader;
    reader.cachedBookmarks = {offsetless(1), offsetless(2), offsetless(3)};
    unresolvable = true;
    reader.section.reset();
    int rounds = 0;
    bool again = true;
    while (again && rounds < 50) {
      rounds++;
      reader.render(true, true);
      reader.section->building = false;
      reader.updates = 0;
      reader.finishBackgroundBuild();
      again = reader.updates > 0;
      if (again) reader.render(false);
    }
    assert(rounds <= 2);
    unresolvable = false;
  }
  {  // Ten deferred entries need exactly one follow-up render.
    EpubReaderActivity reader;
    for (int i = 0; i < 10; i++) reader.cachedBookmarks.push_back(offsetless(i));
    lookups = 0;
    int renders = 0;
    do {
      reader.updates = 0;
      reader.render(true);
      renders++;
    } while (reader.updates && renders < 20);
    assert(renders == 2 && lookups == 10);
  }
  {  // A queued page turn goes first, and the page it lands on again looks up only one.
    EpubReaderActivity reader;
    for (int i = 0; i < 10; i++) reader.cachedBookmarks.push_back(offsetless(i));
    lookups = 0;
    reader.pendingManualTurn = 1;
    reader.render(true);
    assert(reader.updates == 0 && lookups == 1);
    reader.pendingManualTurn = 0;
    reader.section->currentPage++;
    reader.render(true);
    assert(reader.updates == 1 && lookups == 2);
    reader.render(true);
    assert(reader.updates == 1 && lookups == 10);
  }
  {  // An unfinished chapter asks for no render; finishing its layout does.
    EpubReaderActivity reader;
    reader.cachedBookmarks = {offsetless(1)};
    reader.section->building = true;
    reader.updateBookmarkFlag();
    assert(reader.updates == 0 && !reader.currentPageBookmarked);
    reader.section->building = false;
    assert(reader.finishBackgroundBuild() && reader.updates == 1);
  }
  {  // The list is not emptied before the render task is locked out.
    EpubReaderActivity reader;
    active = &reader;
    reader.cachedBookmarks = {offsetless(1)};
    onLock = [] { assert(active->cachedBookmarks.size() == 1); };
    reader.loadCachedBookmarks();
    onLock = nullptr;
  }
  {  // With the page's offset unreadable a toggle changes nothing.
    EpubReaderActivity reader;
    reader.cachedBookmarks = {offsetless(1)};
    reader.cachedBookmarks[0].hasVisibleTextOffset = true;
    reader.section->unreadable = true;
    assert(!reader.addBookmark() && reader.cachedBookmarks.size() == 1);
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
