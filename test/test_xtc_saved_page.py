"""Compile the production XTC progress load/save with storage stubs."""

from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
source = (ROOT / "src/activities/reader/XtcReaderActivity.cpp").read_text()
render = "void XtcReaderActivity::renderBook() {" + source.split(
    "void XtcReaderActivity::renderBook() {", 1
)[1].split("XtcReaderActivity::StatusBarInfo", 1)[0]
progress = "void XtcReaderActivity::saveProgress() {" + source.split(
    "void XtcReaderActivity::saveProgress() {", 1
)[1].split("ScreenshotInfo XtcReaderActivity::", 1)[0]

harness = r"""
#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#define LOG_ERR(...) ((void)0)
#define LOG_DBG(...) ((void)0)
struct HalFile {
  std::string data;
  int read(void* out, size_t size) {
    const size_t count = std::min(size, data.size());
    std::memcpy(out, data.data(), count);
    return static_cast<int>(count);
  }
};
struct FakeStorage {
  std::optional<std::string> file;
  bool cardFails = false;
  // A card error looks the same as a missing file, as on the device.
  bool exists(const char*) const { return file && !cardFails; }
  bool openFileForRead(const char*, const std::string&, HalFile& out) const {
    if (!file || cardFails) return false;
    out.data = *file;
    return true;
  }
} Storage;
namespace ProgressFile {
bool writeAtomic(const std::string&, const uint8_t* data, size_t size) {
  if (Storage.cardFails) return false;
  Storage.file = std::string(reinterpret_cast<const char*>(data), size);
  return true;
}
}  // namespace ProgressFile
struct Xtc {
  std::string getCachePath() const { return "/cache"; }
  uint32_t getPageCount() const { return 300; }
};
struct XtcReaderActivity {
  std::shared_ptr<Xtc> xtc = std::make_shared<Xtc>();
  uint32_t currentPage = 0;
  bool progressKnown = false;
  void renderPage() {}
  void renderBook();
  void saveProgress();
  void loadProgress();
  void show(uint32_t page) {
    currentPage = page;
    renderBook();
  }
};
""" + render + progress + r"""
std::string saved(uint8_t low, uint8_t high = 0) {
  return std::string{static_cast<char>(low), static_cast<char>(high), 0, 0};
}
// The card recovers between loading the book and painting its first page.
XtcReaderActivity open(bool loadFails = false) {
  XtcReaderActivity reader;
  Storage.cardFails = loadFails;
  reader.loadProgress();
  Storage.cardFails = false;
  reader.renderBook();
  return reader;
}
int main() {
  // A new book starts on the first page and saves it.
  assert(open().currentPage == 0);
  assert(Storage.file == saved(0));

  // A readable page is restored, and paging back to the first page is saved.
  Storage.file = saved(4, 1);
  auto reader = open();
  assert(reader.currentPage == 260);
  assert(Storage.file == saved(4, 1));
  reader.show(0);
  assert(Storage.file == saved(0));

  // A card error on open keeps the saved page, and the next open finds it.
  Storage.file = saved(4, 1);
  reader = open(true);
  assert(reader.currentPage == 0);
  reader.renderBook();
  assert(Storage.file == saved(4, 1));
  assert(open().currentPage == 260);

  // Turning a page saves again, including back on the first page.
  reader = open(true);
  reader.show(1);
  assert(Storage.file == saved(1));
  reader.show(0);
  assert(Storage.file == saved(0));

  // A failed save does not count as knowing the position.
  Storage.file = saved(4, 1);
  reader = open(true);
  Storage.cardFails = true;
  reader.show(1);
  Storage.cardFails = false;
  reader.show(0);
  assert(Storage.file == saved(4, 1));

  // A short file is kept on open and replaced after a page turn.
  Storage.file = "x";
  reader = open();
  assert(Storage.file == "x");
  reader.show(2);
  assert(Storage.file == saved(2));
}
"""

with tempfile.TemporaryDirectory(prefix="xtc-saved-page-") as directory:
    path = Path(directory)
    (path / "test.cpp").write_text(harness)
    subprocess.run(["c++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
                    str(path / "test.cpp"), "-o", str(path / "test")], check=True)
    subprocess.run([str(path / "test")], check=True)
print("XTC saved page tests passed")
