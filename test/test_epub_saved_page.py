"""Compile the production EPUB progress load/save with storage stubs."""

from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
source = (ROOT / "src/activities/reader/EpubReaderActivity.cpp").read_text()


def between(start, end):
    return start + source.split(start, 1)[1].split(end, 1)[0]


read = between("  uint8_t data[10];", "  epub = std::move(loadedEpub);")
load = between("  if (dataSize > 0) {", "  // A finished book reopens on its last page.")
save = between("bool EpubReaderActivity::saveProgress(", "void EpubReaderActivity::rememberCurrentContentOffset(")
save_after_render = between("  if (currentSpineIndex != lastSavedSpineIndex ||", "  showPendingSyncSaveError();")

harness = r"""
#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include "ProgressFile.h"
struct Epub {
  int textSpine = 0;
  std::string getCachePath() const { return "/cache"; }
  int getSpineItemsCount() const { return 5; }
  int getSpineIndexForTextReference() const { return textSpine; }
};
std::string saved(int spine, int page, int pages = 0) {
  return std::string{static_cast<char>(spine), 0, static_cast<char>(page), 0, static_cast<char>(pages), 0};
}
namespace EpubReaderUtils {
bool saveProgress(const Epub&, int spine, int page, int pages, std::optional<uint32_t>) {
  if (Storage.cardFails) return false;
  Storage.file = saved(spine, page, pages);
  return true;
}
}  // namespace EpubReaderUtils
struct Section {
  int currentPage = 0;
  int pageCount = 10;
  int estimatedTotalPages() const { return pageCount; }
  std::optional<uint32_t> getVisibleTextOffsetForPage(uint16_t) const { return std::nullopt; }
};
struct EpubReaderActivity {
  std::shared_ptr<Epub> epub = std::make_shared<Epub>();
  std::unique_ptr<Section> section;
  int currentSpineIndex = 0;
  int nextPageNumber = 0;
  int cachedSpineIndex = 0;
  int cachedChapterTotalPageCount = 0;
  std::optional<uint32_t> cachedVisibleTextOffset;
  std::optional<uint32_t> currentPageVisibleOffset;
  int fallbackSpineIndex = -1;
  int lastSavedSpineIndex = -1;
  int lastSavedPage = -1;
  int lastSavedPageCount = -1;
  bool lastSavedAtEnd = false;
  bool onLastPageOfBook() const { return currentSpineIndex == 4 && section->currentPage == 9; }
  bool saveProgress(int spineIndex, int currentPage, int pageCount);
  bool load() {
    auto loadedEpub = epub;
""" + read + load + r"""
    return true;
  }
  void paint() {
    if (!section) {
      section = std::make_unique<Section>();
      section->currentPage = nextPageNumber;
    }
    const int estimatedTotalPages = section->estimatedTotalPages();
""" + save_after_render + r"""
  }
  void show(int spine, int page) {
    currentSpineIndex = spine;
    section->currentPage = page;
    paint();
  }
};
""" + save + r"""
// The card recovers between loading the book and painting its first page.
EpubReaderActivity open(int textSpine, bool loadFails = false) {
  EpubReaderActivity reader;
  reader.epub->textSpine = textSpine;
  Storage.cardFails = loadFails;
  assert(reader.load());
  Storage.cardFails = false;
  reader.paint();
  return reader;
}
bool at(const EpubReaderActivity& reader, int spine, int page) {
  return reader.currentSpineIndex == spine && reader.section->currentPage == page;
}
void check(const int textSpine) {
  const std::string deep = saved(3, 7, 10);

  // A new book opens at its text and saves that.
  Storage.file.reset();
  assert(at(open(textSpine), textSpine, 0));
  assert(Storage.file == saved(textSpine, 0, 10));

  // Every accepted size is restored; paging back to the opening page is saved.
  for (const size_t size : {4, 6, 10}) {
    Storage.file = deep;
    Storage.file->resize(size);
    auto reader = open(textSpine);
    assert(at(reader, 3, 7));
    reader.show(textSpine, 0);
    assert(Storage.file == saved(textSpine, 0, 10));
  }

  // A card error on open keeps the saved position, and the next open finds it.
  Storage.file = deep;
  auto reader = open(textSpine, true);
  assert(at(reader, textSpine, 0));
  reader.section->pageCount = 12;  // the chapter total grows while it is laid out
  reader.paint();
  assert(reader.saveProgress(textSpine, 0, 12));  // a sync started here goes ahead
  assert(Storage.file == deep);
  assert(at(open(textSpine), 3, 7));

  // Any move saves again, including going back to the opening page.
  reader = open(textSpine, true);
  reader.show(textSpine, 1);
  assert(Storage.file == saved(textSpine, 1, 10));
  reader.show(textSpine, 0);
  assert(Storage.file == saved(textSpine, 0, 10));
  Storage.file = deep;
  reader = open(textSpine, true);
  reader.show(textSpine + 1, 0);
  assert(Storage.file == saved(textSpine + 1, 0, 10));
  Storage.file = deep;
  reader = open(textSpine, true);
  reader.show(4, 9);
  assert(Storage.file == saved(5, 0));

  // A failed save does not count as knowing the position.
  Storage.file = deep;
  reader = open(textSpine, true);
  Storage.cardFails = true;
  reader.show(textSpine, 1);
  Storage.cardFails = false;
  assert(reader.saveProgress(textSpine, 0, 10));
  assert(Storage.file == deep);

  // Deleting the cache removes the file, so the position is saved again.
  Storage.file.reset();
  assert(reader.saveProgress(textSpine, 0, 10));
  assert(Storage.file == saved(textSpine, 0, 10));

  // An interrupted replacement restores the last complete position.
  Storage.file.reset();
  Storage.backup = deep;
  reader = open(textSpine, true);
  assert(!Storage.file && Storage.backup == deep);
  assert(at(open(textSpine), 3, 7));
  Storage.backup.reset();

  // A damaged position stops the open before the first paint can overwrite it.
  Storage.file = "x";
  EpubReaderActivity broken;
  assert(!broken.load() && Storage.file == "x");
}
int main() {
  check(0);
  check(2);
}
"""

with tempfile.TemporaryDirectory(prefix="epub-saved-page-") as directory:
    path = Path(directory)
    (path / "test.cpp").write_text(harness)
    subprocess.run(["c++", "-std=c++20", "-Wall", "-Wextra", "-Werror",
                    "-I", str(ROOT / "test/reader_profile/progress_stubs"),
                    "-I", str(ROOT / "test/library_builder/stubs"),
                    "-I", str(ROOT / "src/activities/reader"),
                    str(path / "test.cpp"), "-o", str(path / "test")], check=True)
    subprocess.run([str(path / "test")], check=True)
print("EPUB saved page tests passed")
