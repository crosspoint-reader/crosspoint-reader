"""Check when the looked-up word stays shaded behind the lookup popups.

Compiles the production performLookup() and render() against small host stubs.

Run: python3 test/test_lookup_shade.py (requires a C++20 compiler).
"""
from pathlib import Path
import os
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
source = (ROOT / "src/activities/reader/DictionaryWordSelectActivity.cpp").read_text()


def method(start, end):
    first = source.index(start)
    return source[first:source.index(end, first)] if end else source[first:]


lookup = method("void DictionaryWordSelectActivity::performLookup", "void DictionaryWordSelectActivity::loop")
render = method("void DictionaryWordSelectActivity::render", None)

program = r"""
#include <cassert>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>

#define LOG_ERR(...) ((void)0)
unsigned long millis() { return 0; }
void indexBuildYield(void*) {}
enum class StrId { STR_DICT_LOOKING_UP, STR_DICT_INDEXING, STR_DICT_NOT_FOUND, STR_DICT_LOW_MEMORY,
                   STR_DICT_READ_FAILED, STR_DICT_DECOMPRESS_ERROR, STR_DICT_ERROR };
struct { const char* get(StrId) { return ""; } } I18N;
struct { const char* dictionaryName = "d"; bool vocabularyHistoryEnabled = false; } SETTINGS;
struct RenderLock { ~RenderLock() {} };
struct Color { enum Value { LightGray }; };
struct HalDisplay { enum Mode { FAST_REFRESH }; };
struct Scope { void endScanAndPrewarm() {} };
struct FontCacheManager { Scope createPrewarmScope() { return {}; } };
struct GfxRenderer {
  enum class DitherMode { PreserveInk };
  FontCacheManager cache;
  int shades = 0;
  void clearScreen() { shades = 0; }
  FontCacheManager* getFontCacheManager() { return &cache; }
  void fillRectDither(int, int, int, int, Color::Value, DitherMode) { ++shades; }
  void displayBuffer(HalDisplay::Mode) {}
};
struct Page { void render(GfxRenderer&, int, int, int) {} };
namespace EpubReaderUtils { void renderPage(GfxRenderer&, Page&, int, int, int) {} }
struct { void drawPopup(GfxRenderer&, const char*) {} } GUI;
struct VocabularyContext {};
struct VocabularyStore { template <typename... A> static bool append(A&&...) { return true; } };
struct ActivityResult {};
struct Dictionary {
  enum class IndexResult { Ok, LowMemory, ReadError };
  enum class LookupResult { Found, NotFound, LowMemory, ReadError, Decompress };
  bool stale = false;
  IndexResult index = IndexResult::Ok;
  LookupResult answer = LookupResult::Found;
  bool open(const char*) { return true; }
  bool needsIndex() { return stale; }
  bool buildIndex(void (*)(void*), void*, IndexResult* result) { *result = index; return index == IndexResult::Ok; }
  bool lookup(const char*, std::string&, std::string&, LookupResult* result) {
    *result = answer;
    return answer == LookupResult::Found;
  }
  bool definitionsAreHtml() { return false; }
};
struct DictionaryDefinitionActivity {
  template <typename... A> explicit DictionaryDefinitionActivity(A&&...) {}
  bool enableLookup(Dictionary&, std::string) { return false; }  // out of memory
};
template <typename T, typename... A> std::unique_ptr<T> makeUniqueNoThrow(A&&... a) {
  return std::make_unique<T>(std::forward<A>(a)...);
}
struct DictionaryWordSelectActivity {
  enum class Popup : uint8_t { None, Busy, NotFound, Error };
  GfxRenderer renderer;
  int mappedInput = 0;
  std::unique_ptr<Page> page = std::make_unique<Page>();
  int marginLeft = 0, marginTop = 0, fontId = 0;
  int16_t highlightX = 0, highlightY = 0, highlightWidth = 10, highlightHeight = 10;
  std::string lookupText = "word";
  VocabularyContext vocabulary;
  Dictionary dict;
  bool dictOpenAttempted = false, dictOpenOk = false, dictNeedsIndex = false;
  Popup popup = Popup::None;
  StrId popupMsg = StrId::STR_DICT_NOT_FOUND;
  unsigned long popupTime = 0;
  int busyShades = -1;
  void requestUpdate() { render({}); }
  void requestUpdateAndWait() { render({}); busyShades = renderer.shades; }
  template <typename... A> void startActivityForResult(A&&...) {}
  void setResult(ActivityResult) {}
  void finish() {}
  void performLookup();
  void render(RenderLock&&);
};

""" + lookup + render + r"""

// Runs one lookup and returns whether the word is shaded behind the popup that ends it.
bool shadedAfter(Dictionary dict, StrId message) {
  DictionaryWordSelectActivity activity;
  activity.dict = dict;
  activity.performLookup();
  assert(activity.busyShades == 1 && "the word is shaded while the lookup or index build runs");
  assert(activity.popupMsg == message);
  return activity.renderer.shades > 0;
}

int main() {
  using Index = Dictionary::IndexResult;
  using Lookup = Dictionary::LookupResult;
  assert(!shadedAfter({.stale = true, .index = Index::LowMemory}, StrId::STR_DICT_LOW_MEMORY));
  assert(!shadedAfter({.answer = Lookup::LowMemory}, StrId::STR_DICT_LOW_MEMORY));
  assert(!shadedAfter({.answer = Lookup::Found}, StrId::STR_DICT_LOW_MEMORY));  // the definition screen did not fit
  assert(shadedAfter({.answer = Lookup::NotFound}, StrId::STR_DICT_NOT_FOUND));
  assert(shadedAfter({.stale = true, .index = Index::ReadError}, StrId::STR_DICT_READ_FAILED));
}
"""

with tempfile.TemporaryDirectory(prefix="lookup-shade-") as directory:
    path = Path(directory) / "test.cpp"
    executable = Path(directory) / "test"
    path.write_text(program)
    subprocess.run([os.environ.get("CXX", "c++"), "-std=c++20", str(path), "-o", str(executable)], check=True)
    subprocess.run([str(executable)], check=True)
print("Lookup shade checks passed")
