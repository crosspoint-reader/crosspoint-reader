"""Run with python3 test/test_clipping_selection_text.py (requires a host C/C++ compiler)."""

from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
source = (ROOT / "src/activities/reader/ClipSelectionActivity.cpp").read_text()
reader_source = (ROOT / "src/activities/reader/EpubReaderActivity.cpp").read_text()
header = (ROOT / "src/activities/reader/ClipSelectionActivity.h").read_text()
selection_meta = "struct Selection {" + header.split("struct Selection {", 1)[1].split("  };", 1)[0] + "};"
word_box = "struct WordBox {" + header.split("struct WordBox {", 1)[1].split("  };", 1)[0] + "};"
visual_helper = "template <typename Visitor>" + header.split("template <typename Visitor>", 1)[1].split("  bool hasVisualFragments", 1)[0]
assert "bool cursorAtStart = false;" in selection_meta, "Selection extraction missing cursorAtStart field"
assert "bool discretionaryHyphen = false;" in word_box, "WordBox extraction missing discretionaryHyphen field"
assert ("void forEachVisualSpan(const WordBox& word, Visitor&& visit) const" in visual_helper
        and "visit(word.x, word.width);" in visual_helper), "Visual helper extraction missing expected declaration or fallback"
action_helpers = "\n".join(line for line in header.splitlines()
                           if "int firstAction() const" in line or "int actionCount() const" in line)
clean_word = "const char* cleanWordStart" + source.split("const char* cleanWordStart", 1)[1].split(
    "}  // namespace", 1
)[0]
build_text = "bool ClipSelectionActivity::buildSelectedText" + source.split(
    "bool ClipSelectionActivity::buildSelectedText", 1
)[1].split("void ClipSelectionActivity::confirmSelection", 1)[0]
confirm_source = source.split("void ClipSelectionActivity::confirmSelection", 1)[1]
memory_guard = "  const auto heap = HalMemory::getDefaultHeap();" + confirm_source.split(
    "  const auto heap = HalMemory::getDefaultHeap();", 1
)[1].split("  if (lowMemory ||", 1)[0]

def method(name, next_name, text=source):
    signature = text.index(name)
    start = text.rfind("\n", 0, signature) + 1
    return text[start:text.index(next_name, signature)].rstrip()

extract_words = method("bool ClipSelectionActivity::extractWords", "int ClipSelectionActivity::closestInRow")
closest_in_row = method("int ClipSelectionActivity::closestInRow", "int ClipSelectionActivity::wordAt")
move_vertical = method("void ClipSelectionActivity::moveVertical", "void ClipSelectionActivity::selectIndex")
select_index = method("void ClipSelectionActivity::selectIndex", "void ClipSelectionActivity::moveToPage")
word_hit = method("int ClipSelectionActivity::wordAt", "int ClipSelectionActivity::dragWordAt")
selected_contains = method("bool ClipSelectionActivity::selectionContains", "int ClipSelectionActivity::nextPageStartIndexForTouchDrag")
endpoint_center = method("int ClipSelectionActivity::endpointFragmentCenter", "Rect ClipSelectionActivity::handleRect")
handle_rect = method("Rect ClipSelectionActivity::handleRect", "int ClipSelectionActivity::selectionTop")
gap_draw = method("void ClipSelectionActivity::ditherGapBetween", "bool ClipSelectionActivity::renderIncremental")
incremental_draw = method("bool ClipSelectionActivity::renderIncremental", "void ClipSelectionActivity::drawSelection")
selection_draw = method("void ClipSelectionActivity::drawSelection", "void ClipSelectionActivity::render(")
word_font = method("int clippingWordFont", "Rect clippingWordRect", reader_source)
word_rect = method("Rect clippingWordRect", "int clampPercent", reader_source)
saved_hit = method("int EpubReaderActivity::clippingAtPoint", "bool EpubReaderActivity::drawClippingHighlights", reader_source)
saved_draw = method("bool EpubReaderActivity::drawClippingHighlights", "void EpubReaderActivity::renderStatusBar", reader_source)

# Compile production extraction, export, and redraws with bounded UI/rendering stubs.
harness = r"""
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <climits>
#include <cstdio>
#include <memory>
#include <set>
#include <span>
#include <string>
#include <vector>
#include <BidiUtils.h>
#include <Memory.h>
#include <Utf8.h>
#include <Logging.h>
#undef LOG_DBG
#define LOG_DBG(module, ...) (void)std::snprintf(nullptr, 0, __VA_ARGS__)
#include "clippings/ClippingText.h"
#include "ClippingStore.h"
#include <Epub/ReaderRenderSpec.h>
namespace BidiUtils { enum class BidiBaseDir : int8_t { AUTO = -1, LTR = 0, RTL = 1, VISUAL = 2 }; }
struct EpdFontFamily { enum Style { REGULAR, UNDERLINE = 4, STRIKETHROUGH = 8 }; };
constexpr int TAG_PageLine = 1, TAG_PageImage = 2;
struct Rect { int x = 0, y = 0, width = 0, height = 0; };
namespace selectionGeometry {
bool contains(const Rect r, const int x, const int y) {
  return x >= r.x && x < r.x + r.width && y >= r.y && y < r.y + r.height;
}
}
enum class Color { LightGray };
struct LaidOutText { const char* text; const char* display; };
struct Renderer;
struct Block {
  struct Style { bool isRtl = false; int8_t characterSpacing = 0; } style;
  struct Range { uint32_t start = 0, end = 3; } range;
  using SourceRange = Range;
  struct VisualFragment { uint16_t wordIndex; int16_t x, width; std::string text;
                          int16_t logicalStartX = 0, logicalEndX = 0; };
  uint16_t rowStep = 0;
  uint16_t getSelectionRowStep() const { return rowStep; }
  std::vector<VisualFragment> fragments;
  const std::vector<VisualFragment>* getVisualFragments() const { return fragments.empty() ? nullptr : &fragments; }
  const char* text = "one";
  std::string packedText;
  std::vector<EpdFontFamily::Style> styles;
  std::vector<int> positions;
  void render(const Renderer&, int, int, int) const;
  bool paragraphStart = true;
  bool prefixSpace = false;
  bool valid() const { return true; }
  const Style& getBlockStyle() const { return style; }
  int getRubyShift(int) const { return 0; }
  int blockFontId(int fallback) const { return fallback; }
  int wordFontId(uint16_t, int fallback) const { return fallback; }
  int wordYOffset(const Renderer&, int, uint16_t) const { return 0; }
  static int renderFontId(const Renderer&, int fontId, int) { return fontId; }
  uint16_t wordCount() const {
    return packedText.empty() ? (prefixSpace ? 2 : 1) : std::count(packedText.begin(), packedText.end(), '\0');
  }
  const char* wordText(uint16_t i) const {
    if (packedText.empty()) return prefixSpace && i == 0 ? " " : text;
    const char* word = packedText.c_str();
    while (i--) word += std::char_traits<char>::length(word) + 1;
    return word;
  }
  uint16_t wordTextLen(uint16_t i) const { return std::char_traits<char>::length(wordText(i)); }
  LaidOutText laidOutWord(uint16_t i) const { return {wordText(i), nullptr}; }
  EpdFontFamily::Style wordStyle(uint16_t i) const { return styles.empty() ? EpdFontFamily::REGULAR : styles[i]; }
  int wordXpos(uint16_t i) const { return positions.empty() ? 0 : positions[i]; }
  Range wordSourceRange(uint16_t i) const {
    return prefixSpace && i == 0 ? Range{range.start, range.start + 1} : range;
  }
  bool wordStartsParagraph(uint16_t i) const { return paragraphStart && i == 0; }
  bool wordHasDiscretionaryHyphen(uint16_t) const { return false; }
};
struct PageLine {
  int tag = TAG_PageLine;
  int xPos = 0, yPos = 0;
  Block block;
  int getTag() const { return tag; }
  const Block* getBlock() const { return &block; }
};
struct Page {
  std::vector<std::unique_ptr<PageLine>> elements;
  mutable int renderCalls = 0;
  bool hasImages() const {
    return std::any_of(elements.begin(), elements.end(), [](const auto& e) { return e->getTag() == TAG_PageImage; });
  }
  void render(Renderer&, int, int, int) const;
};
struct FontCache {
  bool scanning = false;
  struct Scope {
    FontCache& cache;
    explicit Scope(FontCache& c) : cache(c) { cache.scanning = true; }
    void endScanAndPrewarm() { cache.scanning = false; }
    ~Scope() { cache.scanning = false; }
  };
  Scope createPrewarmScope() { return Scope(*this); }
};
struct Renderer {
  using LaidOutText = ::LaidOutText;
  enum RenderMode { BW, GRAYSCALE_MSB };
  enum class DitherMode { Replace, PreserveInk };
  enum class TextMeasureMode { Layout, Rendered };
  struct Draw { int x, width, tracking; std::string text{}; };
  mutable std::vector<Draw> draws;
  mutable std::vector<Draw> fills;
  mutable std::set<std::pair<int, int>> ink;
  mutable std::array<int, 4> clip{0, 0, 1000, 1000};
  mutable FontCache cache;
  int displays = 0;
  FontCache* getFontCacheManager() const { return &cache; }
  void displayBuffer(int) { ++displays; }
  auto getClipRect() const { return std::array<int, 4>{clip[0], clip[1], clip[2] - clip[0], clip[3] - clip[1]}; }
  void setClipRect(int x, int y, int w, int h) const { clip = {x, y, x + w, y + h}; }
  void clearInk(int x, int y, int width, int height) const {
    for (auto it = ink.begin(); it != ink.end();) {
      const auto [px, py] = *it;
      if (px >= std::max(x, clip[0]) && px < std::min(x + width, clip[2]) &&
          py >= std::max(y, clip[1]) && py < std::min(y + height, clip[3])) it = ink.erase(it);
      else ++it;
    }
  }
  void drawLine(int x, int y, int endX, int, int thickness, bool) const {
    for (int py = y; py < y + thickness; ++py)
      for (int px = x; px <= endX; ++px)
        if (px >= clip[0] && px < clip[2] && py >= clip[1] && py < clip[3]) ink.emplace(px, py);
  }
  bool simulateRenderedMetricMismatch = false;
  bool sdFont = false;
  mutable size_t coldMeasurements = 0;
  std::set<std::pair<uint8_t, uint32_t>> advances;
  bool isSdCardFont(int) const { return sdFont; }
  int getFontAscenderSize(int) const { return 12; }
  int getLineHeight(int) const { return 16; }
  RenderMode getRenderMode() const { return BW; }
  void getOrientedViewableTRBL(int* top, int* right, int* bottom, int* left) const {
    *top = *right = *bottom = *left = 0;
  }
  int getTextAdvanceX(int, const char* text, EpdFontFamily::Style style, int8_t tracking = 0,
                      BidiUtils::BidiBaseDir = BidiUtils::BidiBaseDir::AUTO,
                      TextMeasureMode measure = TextMeasureMode::Layout) const {
    if (sdFont) {
      const uint8_t* p = reinterpret_cast<const uint8_t*>(text);
      while (const uint32_t cp = utf8NextCodepoint(&p)) {
        if (!advances.count({static_cast<uint8_t>(style) & 3, cp})) ++coldMeasurements;
      }
    }
    const int length = std::char_traits<char>::length(text);
    return length * (simulateRenderedMetricMismatch && measure == TextMeasureMode::Rendered ? 6 : 8) +
           (length - 1) * tracking;
  }
  int getTextAdvanceX(int font, const LaidOutText& text, EpdFontFamily::Style style, int8_t tracking = 0,
                      BidiUtils::BidiBaseDir baseDir = BidiUtils::BidiBaseDir::AUTO,
                      TextMeasureMode mode = TextMeasureMode::Layout) const {
    return getTextAdvanceX(font, text.display ? text.display : text.text, style, tracking, baseDir, mode);
  }
  void ensureSdCardFontReady(int, const char*, uint8_t) {}
  void ensureSdCardFontReady(int, const char* const* segments, const size_t* lengths, size_t count,
                             bool, bool, uint8_t mask) {
    for (size_t i = 0; i < count; ++i) {
      const char* word = segments[i];
      const char* end = word + lengths[i];
      while (word < end) {
        const uint8_t* p = reinterpret_cast<const uint8_t*>(word);
        while (const uint32_t cp = utf8NextCodepoint(&p)) {
          for (uint8_t style = 0; style < 4; ++style) {
            if (mask & (1 << style)) advances.emplace(style, cp);
          }
        }
        word += std::char_traits<char>::length(word) + 1;
      }
      assert(word == end);
    }
  }
  void drawText(int font, int x, int y, const char* text, bool, EpdFontFamily::Style style,
                BidiUtils::BidiBaseDir = BidiUtils::BidiBaseDir::AUTO, int8_t tracking = 0) const {
    if (!clippingText::hasVisibleText(text)) return;
    draws.push_back({x, getTextAdvanceX(font, text, style, tracking), tracking, text});
    for (int i = 0; text[i]; ++i)
      for (int py = y + 2; py < y + 10; ++py) drawPixel(x + i * (8 + tracking) + 1, py, true);
  }
  void fillRect(int x, int y, int width, int height, bool) const {
    fills.push_back({x, width, 0}); clearInk(x, y, width, height);
  }
  void fillRectDither(int x, int y, int width, int height, Color,
                      DitherMode mode = DitherMode::Replace) const {
    fills.push_back({x, width, 0});
    if (mode == DitherMode::Replace) clearInk(x, y, width, height);
    for (int py = y; py < y + height; ++py)
      for (int px = x; px < x + width; ++px)
        if (px % 2 == 0 && py % 2 == 0 && px >= clip[0] && px < clip[2] && py >= clip[1] && py < clip[3])
          ink.emplace(px, py);
  }
  void drawRect(int x, int y, int w, int h, bool black) const {
    for (int px = x; px < x + w; ++px) { drawPixel(px, y, black); drawPixel(px, y + h - 1, black); }
    for (int py = y; py < y + h; ++py) { drawPixel(x, py, black); drawPixel(x + w - 1, py, black); }
  }
  void drawPixel(int x, int y, bool black) const {
    if (x < clip[0] || x >= clip[2] || y < clip[1] || y >= clip[3]) return;
    if (black) ink.emplace(x,y); else ink.erase({x,y});
  }
};
void Block::render(const Renderer& renderer, int font, int x, int y) const {
  if (renderer.cache.scanning) return;
  // The source line owns decorations, including continuous ink across word gaps.
  for (uint16_t i = 0; i < wordCount(); ++i) {
    bool hasFragments = false;
    for (const auto& fragment : fragments) {
      if (fragment.wordIndex != i) continue;
      hasFragments = true;
      renderer.drawText(font, x + fragment.x, y, fragment.text.c_str(), true, wordStyle(i),
                        BidiUtils::BidiBaseDir::VISUAL, style.characterSpacing);
    }
    if (!hasFragments)
      renderer.drawText(font, x + wordXpos(i), y, wordText(i), true, wordStyle(i),
                        BidiUtils::BidiBaseDir::AUTO, style.characterSpacing);
    const int right = x + wordXpos(i) + renderer.getTextAdvanceX(font, wordText(i), wordStyle(i), style.characterSpacing);
    for (const auto decoration : {EpdFontFamily::UNDERLINE, EpdFontFamily::STRIKETHROUGH}) {
      if (!(wordStyle(i) & decoration)) continue;
      const int left = i > 0 && (wordStyle(i - 1) & decoration) ? x + wordXpos(i - 1) : x + wordXpos(i);
      const int lineY = y + (decoration == EpdFontFamily::UNDERLINE ? 14 : 8);
      renderer.drawLine(left, lineY, right, lineY, 2, true);
    }
  }
}
void Page::render(Renderer& renderer, int font, int x, int y) const {
  ++renderCalls;
  for (const auto& line : elements)
    if (line->getTag() == TAG_PageLine) line->block.render(renderer, font, x + line->xPos, y + line->yPos);
}
namespace EpubReaderUtils {
void renderPage(Renderer& renderer, const Page& page, int font, int x, int y) { page.render(renderer, font, x, y); }
}
struct HalDisplay { static constexpr int FAST_REFRESH = 0; };
enum { STR_BACK, STR_SELECT, STR_LOOKUP, STR_DONE, STR_DIR_LEFT, STR_DIR_RIGHT };
#define tr(x) x
struct Theme {
  mutable std::vector<bool> handleDirections;
  static Theme& getInstance() { static Theme theme; return theme; }
  Rect getScreenSafeArea(const Renderer&, bool, bool) const { return {0,0,1000,1000}; }
  struct Metrics { int verticalSpacing = 4; };
  Metrics getMetrics() const { return {}; }
  int hints = 0;
  int confirmLabel = -1;
  void drawButtonHints(Renderer&, int, int confirm, int, int) { ++hints; confirmLabel = confirm; }
  void drawSelectionHandle(const Renderer&, Rect, bool left) const { handleDirections.push_back(left); }
  void drawSelectionActions(const Renderer&, Rect, int = 3, int = 0) const {}
} GUI;
using UITheme = Theme;
struct Input {
  bool touch = false;
  bool hasTouch() const { return touch; }
  struct Labels { int btn1,btn2,btn3,btn4; };
  Labels mapLabels(int a,int b,int c,int d) const { return {a,b,c,d}; }
};
using GfxRenderer = Renderer;
using TextBlock = Block;
struct BoardConfig { static bool isEegoA4() { return false; } };
unsigned long millis() { return 0; }
struct Settings {
  int screenMargin = 0;
  int getReaderFontId() const { return 0; }
  ReaderRenderSpec readerRenderSpec(int width, int height) const {
    ReaderRenderSpec spec;
    spec.viewportWidth = width;
    spec.viewportHeight = height;
    return spec;
  }
} SETTINGS;
struct SavedClippings {
  Clipping clipping;
  bool hasClippings() const { return true; }
  size_t clippingCount() const { return 1; }
  const Clipping* clippingAt(size_t) const { return &clipping; }
} savedClippings;
#undef CLIPPINGS
#define CLIPPINGS savedClippings
struct HalMemory {
  struct HeapStats { size_t freeBytes, largestBlockBytes; };
  static inline HeapStats stats{};
  static HeapStats getDefaultHeap() { return stats; }
};
bool selectionLowMemory(const int first, const int last) {
""" + memory_guard + r"""
  return lowMemory;
}
""" + clean_word + r"""
struct ClipSelectionActivity {
""" + selection_meta + word_box + visual_helper + action_helpers + r"""
  std::unique_ptr<WordBox[]> words = makeUniqueNoThrow<WordBox[]>(240);
  static constexpr size_t MAX_SELECTABLE_WORDS = 240;
  enum class Mode { Clip, Lookup, DefinitionLookup };
  Mode mode = Mode::Clip;
  bool lookupAvailable = true;
  Renderer renderer;
  Input mappedInput;
  std::vector<std::unique_ptr<Page>> pages;
  std::span<const std::unique_ptr<Page>> borrowedPages;
  size_t pageCount() const { return borrowedPages.empty() ? pages.size() : borrowedPages.size(); }
  const Page& pageAt(size_t i) const { return *(borrowedPages.empty() ? pages[i] : borrowedPages[i]); }
  size_t wordCount = 0;
  uint16_t rowCount = 0;
  int fontId = 0, lineHeight = 16, marginLeft = 0, marginTop = 0;
  Selection initialSelection;
  int selected = 0, rangeStart = -1, currentPageOffset = 0;
  int activeFragmentCenterX = 0;
  bool activeFragmentValid = false;
  bool touchDragSelecting = false;
  bool isLookup() const { return mode != Mode::Clip; }
  struct Popup { bool isActive() const { return false; } } actionPopup;
  int lastRenderedPageOffset = 0, lastRenderedSelected = 0, lastRenderedRangeStart = -1;
  int lastRenderedTextOffset = 0, lastRenderedTextXOffset = 0;
  bool buildSelectedText(int first, int last, std::string& text) const;
  bool extractWords();
  int closestInRow(uint16_t row, int centerX, int* fragmentCenter = nullptr) const;
  int endpointFragmentCenter(const WordBox&, bool start) const;
  void moveVertical(int direction);
  void selectIndex(int index);
  void requestUpdate() const {}
  int wordAt(int x, int y) const;
  bool selectionContains(int x, int y) const;
  bool hasVisualFragments(const WordBox& word) const;
  void restoreInitialSelection();
  void rememberFragmentAtX(int index, int x);
  void restoreFragmentIndex(uint16_t index);
  uint16_t activeFragmentIndex() const;
  void drawSelection() const;
  bool renderIncremental();
  void ditherGapBetween(const WordBox&, const WordBox&, int, int) const;
  int testOffsetX = 0, testOffsetY = 0;
  int textOffset() const { return testOffsetY; }
  int textXOffset() const { return testOffsetX; }
  Rect handleRect(int, bool) const;
  int handleEndpointAt(int x, int y, int first, int last) const;
  Rect actionRect() const { return {}; }
};
""" + build_text + extract_words + closest_in_row + word_hit + selected_contains + move_vertical + select_index + endpoint_center + handle_rect + gap_draw + incremental_draw + selection_draw + r"""
struct EpubReaderActivity {
  Renderer& renderer;
  explicit EpubReaderActivity(Renderer& renderer) : renderer(renderer) {}
  struct Section { int currentPage = 0, pageCount = 1; } sectionData;
  Section* section = &sectionData;
  int currentSpineIndex = 0, buildViewportWidth = 480, buildViewportHeight = 800;
  int clippingAtPoint(const Page&, int, int) const;
  bool drawClippingHighlights(const Page&, int, int, int, int = -1) const;
};
""" + word_font + word_rect + saved_hit + saved_draw + r"""
int loadLine(ClipSelectionActivity& activity, const std::vector<std::string>& logical,
             bool rtl, int first = 0, uint32_t offset = 0, uint16_t row = 0) {
  std::vector<uint16_t> visual;
  if (!BidiUtils::computeVisualWordOrder(logical, rtl, visual)) {
    for (size_t i = 0; i < logical.size(); ++i) visual.push_back(i);
  }
  std::vector<uint32_t> starts;
  for (const auto& text : logical) {
    starts.push_back(offset);
    for (const unsigned char c : text) if ((c & 0xc0) != 0x80) ++offset;
    ++offset;
  }
  for (size_t i = 0; i < visual.size(); ++i) {
    const size_t index = visual[i];
    auto& word = activity.words[first + i];
    word = {};
    word.text = logical[index].c_str();
    word.startOffset = starts[index];
    word.endOffset = index + 1 < starts.size() ? starts[index + 1] - 1 : offset - 1;
    word.x = i * 100;
    word.width = 80;
    word.row = row;
    word.pageOffset = row;
    word.isRtl = rtl;
  }
  // extractWords() keeps screen navigation in paragraph direction.
  if (rtl) std::reverse(activity.words.get() + first, activity.words.get() + first + visual.size());
  return first + visual.size() - 1;
}
void expect(const ClipSelectionActivity& activity, int first, int last, const char* expected) {
  std::string text;
  assert(activity.buildSelectedText(first, last, text));
  if (text != expected) std::fprintf(stderr, "Expected: %s\nActual:   %s\n", expected, text.c_str());
  assert(text == expected);
}
int main() {
  for (bool images : {false, true}) for (auto decoration : {EpdFontFamily::UNDERLINE, EpdFontFamily::STRIKETHROUGH})
    for (auto mode : {ClipSelectionActivity::Mode::Clip, ClipSelectionActivity::Mode::Lookup}) {
    ClipSelectionActivity pick;
    pick.mode = mode;
    pick.marginLeft = 11; pick.marginTop = 7;
    pick.testOffsetX = pick.lastRenderedTextXOffset = 7;
    pick.testOffsetY = pick.lastRenderedTextOffset = 11;
    auto page = std::make_unique<Page>();
    for (int row = 0; row < 2; ++row) {
      auto line = std::make_unique<PageLine>();
      line->xPos = 3; line->yPos = row * 24;
      line->block.packedText = row ? std::string("one\0two\0tri\0",12) : std::string("head\0",5);
      line->block.positions = row ? std::vector<int>{0,40,80} : std::vector<int>{0};
      line->block.styles = row ? std::vector<EpdFontFamily::Style>(3,decoration) : std::vector<EpdFontFamily::Style>{EpdFontFamily::REGULAR};
      page->elements.push_back(std::move(line));
    }
    if (images) { auto image = std::make_unique<PageLine>(); image->tag = TAG_PageImage; page->elements.push_back(std::move(image)); }
    pick.pages.push_back(std::move(page));
    assert(pick.extractWords() && pick.wordCount == 4);
    auto cleanPaint = [&] {
      pick.renderer.ink.clear();
      pick.pageAt(0).render(pick.renderer,0,pick.marginLeft+pick.testOffsetX,pick.marginTop+pick.testOffsetY);
      pick.drawSelection();
      pick.lastRenderedSelected = pick.selected;
      pick.lastRenderedRangeStart = pick.rangeStart;
    };
    pick.selected = 1; // First word on a non-first source line.
    cleanPaint();
    auto before = pick.renderer.ink;
    pick.rangeStart = pick.selected;
    pick.pages[0]->renderCalls = GUI.hints = pick.renderer.displays = 0;
    assert(pick.renderIncremental());
    assert(pick.pages[0]->renderCalls == 0 && GUI.hints == 1 && pick.renderer.displays == 1);
    assert(GUI.confirmLabel == (pick.isLookup() ? STR_LOOKUP : STR_DONE));
    assert(pick.renderer.ink == before);
    for (int next : {2,3,2,1,0,3}) {
      pick.selected = next;
      pick.pages[0]->renderCalls = 0;
      const auto beforeMove = pick.renderer.ink;
      const auto clip = pick.renderer.getClipRect();
      bool incremental = pick.renderIncremental();
      assert(incremental == !images);
      assert(pick.renderer.getClipRect() == clip);
      if (images) {
        assert(pick.pages[0]->renderCalls == 0 && pick.renderer.ink == beforeMove);
        cleanPaint();
      }
      else assert(pick.pages[0]->renderCalls == 2);
      auto actual = pick.renderer.ink;
      cleanPaint();
      assert(pick.renderer.ink == actual);
    }
  }
  for (auto decoration : {EpdFontFamily::UNDERLINE, EpdFontFamily::STRIKETHROUGH}) {
    ClipSelectionActivity decorated;
    decorated.marginLeft = 11;
    decorated.marginTop = 7;
    decorated.testOffsetX = 7;
    decorated.testOffsetY = 11;
    auto page = std::make_unique<Page>();
    auto blank = std::make_unique<PageLine>();
    blank->block.text = " ";
    page->elements.push_back(std::move(blank));
    auto line = std::make_unique<PageLine>();
    line->xPos = 3;
    line->yPos = 5;
    line->block.packedText = std::string("one\0two\0", 8);
    line->block.positions = {0, 40};
    line->block.styles = {decoration, decoration};
    line->block.render(decorated.renderer, 0, decorated.marginLeft + line->xPos + decorated.testOffsetX,
                        decorated.marginTop + line->yPos + decorated.testOffsetY);
    page->elements.push_back(std::move(line));
    decorated.pages.push_back(std::move(page));
    assert(decorated.extractWords());
    const auto originalInk = decorated.renderer.ink;
    decorated.rangeStart = 0;
    decorated.selected = 1;
    decorated.drawSelection();
    auto expectedInk = originalInk;
    const int x = decorated.words[0].x + decorated.testOffsetX;
    const int y = decorated.words[0].y + decorated.testOffsetY;
    const int right = decorated.words[1].x + decorated.testOffsetX + decorated.words[1].width;
    for (int py = y; py < y + decorated.words[0].height; ++py)
      for (int px = x; px < right; ++px)
        if (px % 2 == 0 && py % 2 == 0) expectedInk.emplace(px, py);
    const auto& cursor = decorated.words[1];
    const int cx = cursor.x + decorated.testOffsetX, cy = cursor.y + decorated.testOffsetY;
    for (int px = cx; px < cx + cursor.width; ++px) { expectedInk.emplace(px,cy); expectedInk.emplace(px,cy+cursor.height-1); }
    for (int py = cy; py < cy + cursor.height; ++py) { expectedInk.emplace(cx,py); expectedInk.emplace(cx+cursor.width-1,py); }
    assert(expectedInk.size() > originalInk.size());
    assert(decorated.renderer.ink == expectedInk);
  }
  // Returning from a definition releases the SD font caches before selection is rebuilt.
  for (const bool rtl : {false, true}) {
    ClipSelectionActivity cold;
    cold.renderer.sdFont = true;
    for (int pageIndex = 0; pageIndex < 3; ++pageIndex) {
      auto page = std::make_unique<Page>();
      auto line = std::make_unique<PageLine>();
      line->block.style.isRtl = rtl;
      for (int i = 0; i < 120; ++i) {
        // More than 2048 bytes per line, with a new codepoint at the end.
        line->block.packedText += i == 119 ? "abcdefghijklmnopqrZ" : "abcdefghijklmnopqrs";
        line->block.packedText += '\0';
        line->block.styles.push_back(static_cast<EpdFontFamily::Style>(i % 4));
      }
      page->elements.push_back(std::move(line));
      cold.pages.push_back(std::move(page));
    }
    assert(cold.extractWords());
    assert(cold.wordCount == 240);
    assert(cold.words[0].pageOffset == 0);
    assert(cold.words[239].pageOffset == 1);
    assert(cold.renderer.coldMeasurements == 0);
    cold.mode = ClipSelectionActivity::Mode::DefinitionLookup;
    cold.borrowedPages = cold.pages;
    HalMemory::stats = {1024 * 1024, 1024 * 1024};
    assert(cold.extractWords());
    assert(cold.wordCount == 360 && cold.words[359].pageOffset == 2);
    assert(cold.pages[0] && cold.pages[1] && cold.pages[2]);
    HalMemory::stats = {8192, 4096};
    assert(!cold.extractWords());
  }
  {
    ClipSelectionActivity dense;
    auto page0 = std::make_unique<Page>();
    auto line0 = std::make_unique<PageLine>();
    for (int i = 0; i < 300; ++i) {
      line0->block.packedText += "あ";
      line0->block.packedText += '\0';
      line0->block.styles.push_back(EpdFontFamily::REGULAR);
    }
    page0->elements.push_back(std::move(line0));
    dense.pages.push_back(std::move(page0));

    auto page1 = std::make_unique<Page>();
    auto line1 = std::make_unique<PageLine>();
    for (int i = 0; i < 20; ++i) {
      line1->block.packedText += "い";
      line1->block.packedText += '\0';
      line1->block.styles.push_back(EpdFontFamily::REGULAR);
    }
    page1->elements.push_back(std::move(line1));
    dense.pages.push_back(std::move(page1));

    assert(dense.extractWords());
    assert(dense.wordCount == 310);
    assert(dense.words[299].pageOffset == 0);
    assert(dense.words[300].pageOffset == 1);
    assert(dense.words[309].pageOffset == 1);
  }
  // Dictionary-only disjoint runs must remain one logical word while the
  // highlight, cursor, touch hit-testing, and clipped repaint use both spans.
  {
    ClipSelectionActivity fragmented;
    fragmented.mode = ClipSelectionActivity::Mode::DefinitionLookup;
    auto page = std::make_unique<Page>();
    auto line = std::make_unique<PageLine>();
    line->block.packedText = std::string("abcאבג") + '\0' + "דהו" + '\0' + "tail" + '\0';
    line->block.positions = {0, 32, 144};
    line->block.fragments = {{0, 0, 24, "abc", 0, 88}, {0, 88, 48, "גבא", 0, 88}};
    page->elements.push_back(std::move(line));
    fragmented.pages.push_back(std::move(page));
    fragmented.borrowedPages = fragmented.pages;
    HalMemory::stats = {1024 * 1024, 1024 * 1024};
    assert(fragmented.extractWords() && fragmented.wordCount == 3);
    assert(fragmented.words[0].x == 0 && fragmented.words[0].width == 24);
    assert(fragmented.words[0].logicalStartX == 0 && fragmented.words[0].logicalEndX == 88);
    assert(fragmented.endpointFragmentCenter(fragmented.words[0], true) == 12);
    assert(fragmented.endpointFragmentCenter(fragmented.words[0], false) == 112);
    // The drag offset must follow the handle's endpoint fragment, not word.x.
    assert(fragmented.endpointFragmentCenter(fragmented.words[0], false) !=
           fragmented.words[0].x + fragmented.words[0].width / 2);
    assert(fragmented.handleRect(0, true).x == 0);
    assert(fragmented.handleRect(0, false).x == 88);
    assert(fragmented.wordAt(8, 8) == 0 && fragmented.wordAt(90, 8) == 0);
    assert(fragmented.wordAt(48, 8) == 1);
    fragmented.selected = 0;
    fragmented.rangeStart = 0;
    assert(fragmented.selectionContains(8, 8));
    assert(fragmented.selectionContains(90, 8));
    assert(!fragmented.selectionContains(48, 8));
    fragmented.rangeStart = -1;
    fragmented.drawSelection();
    assert(fragmented.renderer.fills.size() == 2);
    assert(fragmented.renderer.fills[0].x == 0 && fragmented.renderer.fills[0].width == 24);
    assert(fragmented.renderer.fills[1].x == 88 && fragmented.renderer.fills[1].width == 48);
    fragmented.lastRenderedSelected = 0;
    fragmented.lastRenderedRangeStart = -1;
    fragmented.selected = 1;
    assert(fragmented.renderIncremental());
    assert(fragmented.pages[0]->renderCalls == 2);
    assert(fragmented.renderer.draws.size() == 4);
    assert(fragmented.renderer.draws[0].text == "abc" && fragmented.renderer.draws[0].x == 0);
    assert(fragmented.renderer.draws[1].text == "גבא" && fragmented.renderer.draws[1].x == 88);
    assert((fragmented.renderer.getClipRect() == std::array<int, 4>{0, 0, 1000, 1000}));
    // Vertical navigation must find the closest fragment, not the first
    // fragment's center, which would select the intervening word instead.
    fragmented.words[0].row = fragmented.words[1].row = 1;
    fragmented.words[2].row = 0;
    fragmented.words[2].x = 92;
    fragmented.words[2].width = 40;
    fragmented.rowCount = 2;
    fragmented.selected = 2;
    fragmented.moveVertical(1);
    assert(fragmented.selected == 0);
    assert(fragmented.activeFragmentValid && fragmented.activeFragmentCenterX == 112);
  }
  // Three rows: the middle word splits visually, and only its second fragment
  // lines up with the correct candidate in the third row.
  {
    ClipSelectionActivity cascade;
    cascade.mode = ClipSelectionActivity::Mode::DefinitionLookup;
    auto page = std::make_unique<Page>();
    auto line = std::make_unique<PageLine>();
    line->block.packedText = std::string("abcאבג") + '\0' + "דהו" + '\0' + "top" + '\0' +
                             "near" + '\0' + "far" + '\0';
    line->block.positions = {0, 32, 92, 12, 92};
    line->block.fragments = {{0, 0, 24, "abc", 0, 88}, {0, 88, 48, "גבא", 0, 88}};
    page->elements.push_back(std::move(line));
    cascade.pages.push_back(std::move(page));
    HalMemory::stats = {1024 * 1024, 1024 * 1024};
    assert(cascade.extractWords() && cascade.wordCount == 5);
    cascade.words[0].row = cascade.words[1].row = 1;
    cascade.words[2].row = 0;
    cascade.words[3].row = cascade.words[4].row = 2;
    cascade.rowCount = 3;
    cascade.selected = 2;
    cascade.moveVertical(1);
    assert(cascade.selected == 0 && cascade.activeFragmentCenterX == 112);
    cascade.moveVertical(1);
    assert(cascade.selected == 4 && cascade.activeFragmentCenterX == 104);
    cascade.moveVertical(-1);
    assert(cascade.selected == 0 && cascade.activeFragmentCenterX == 112);
    const uint16_t savedFragment = cascade.activeFragmentIndex();
    assert(savedFragment == 1);
    // Reentering a definition restores the selected visual fragment, including
    // when the original selection cursor was on the first source word.
    cascade.initialSelection = {0, 0, 0, 4, true, savedFragment, true};
    cascade.selected = 3;
    cascade.rangeStart = -1;
    cascade.activeFragmentValid = false;
    cascade.restoreInitialSelection();
    assert(cascade.selected == 0 && cascade.rangeStart == 4);
    assert(cascade.activeFragmentValid && cascade.activeFragmentCenterX == 112);
    cascade.moveVertical(1);
    assert(cascade.selected == 4 && cascade.activeFragmentCenterX == 104);

    // Normal and stale fragment metadata should not force an active span.
    cascade.initialSelection = {0, 0, 0, 4, true};
    cascade.restoreInitialSelection();
    assert(!cascade.activeFragmentValid);
    cascade.initialSelection.fragmentIndex = 99;
    cascade.restoreInitialSelection();
    assert(!cascade.activeFragmentValid);
    cascade.selectIndex(3);
    assert(!cascade.activeFragmentValid);
  }
  // A Latin word in an RTL paragraph is still selected from left to right.
  {
    ClipSelectionActivity rtlLatin;
    auto page = std::make_unique<Page>();
    auto line = std::make_unique<PageLine>();
    line->block.style.isRtl = true;
    line->block.text = "a";
    line->block.positions = {1};
    page->elements.push_back(std::move(line));
    rtlLatin.pages.push_back(std::move(page));
    HalMemory::stats = {1024 * 1024, 1024 * 1024};
    assert(rtlLatin.extractWords() && rtlLatin.wordCount == 1);
    assert(rtlLatin.words[0].logicalStartX == 1);
    assert(rtlLatin.words[0].logicalEndX == rtlLatin.words[0].x + rtlLatin.words[0].width);
    assert(rtlLatin.words[0].isRtl);  // Paragraph still controls button navigation.
    const Rect start = rtlLatin.handleRect(0, true);
    const Rect end = rtlLatin.handleRect(0, false);
    assert(start.x <= rtlLatin.words[0].logicalStartX);
    assert(end.x >= rtlLatin.words[0].logicalEndX);
    assert(start.x + start.width > end.x);  // Both touch regions overlap.
    rtlLatin.mappedInput.touch = true;
    rtlLatin.selected = rtlLatin.rangeStart = 0;
    GUI.handleDirections.clear();
    rtlLatin.drawSelection();
    assert(GUI.handleDirections.size() == 2);
    assert(GUI.handleDirections[0] && !GUI.handleDirections[1]);
    // On a narrow word close to the screen edge the handle hit boxes overlap.
    // Resolve the press to the nearest logical endpoint instead of always Start.
    const int hitY = start.y + 3;
    assert(rtlLatin.handleEndpointAt(3, hitY, 0, 0) == 0);
    assert(rtlLatin.handleEndpointAt(11, hitY, 0, 0) == 1);
  }
  // Compressed dictionary rows must not let a taller font selection box hit
  // or highlight the next line; widths use rendered rather than layout metrics.
  {
    ClipSelectionActivity rows;
    rows.mode = ClipSelectionActivity::Mode::DefinitionLookup;
    rows.renderer.simulateRenderedMetricMismatch = true;
    auto page = std::make_unique<Page>();
    for (int n = 0; n < 2; ++n) {
      auto line = std::make_unique<PageLine>();
      line->yPos = n * 8;
      line->block.text = n ? "two" : "one";
      line->block.rowStep = 8;
      page->elements.push_back(std::move(line));
    }
    rows.pages.push_back(std::move(page));
    rows.borrowedPages = rows.pages;
    HalMemory::stats = {1024 * 1024, 1024 * 1024};
    assert(rows.extractWords() && rows.wordCount == 2);
    assert(rows.words[0].height == 8 && rows.words[1].y == 8);
    assert(rows.words[0].width == 18);  // 3 rendered glyphs x 6, not layout's 3 x 8
    assert(rows.wordAt(1, 7) == 0 && rows.wordAt(1, 8) == 1);
    rows.rangeStart = rows.selected = 0;
    assert(rows.selectionContains(1, 7) && !rows.selectionContains(1, 8));
    rows.drawSelection();
    for (const auto& ink : rows.renderer.ink) assert(ink.second < 8);
  }
  HalMemory::stats = {5908, 3444};  // Physical X3 crash workload.
  assert(selectionLowMemory(0, 0));
  HalMemory::stats = {4500, 4200};  // A large enough block still needs spare heap.
  assert(selectionLowMemory(0, 0));
  HalMemory::stats = {8192, 6144};
  assert(!selectionLowMemory(0, 0));
  assert(!selectionLowMemory(0, 239));
  ClipSelectionActivity activity;
  for (const int8_t tracking : {2, -2}) {
    auto page = std::make_unique<Page>();
    for (int i = 0; i < 2; ++i) {
      auto line = std::make_unique<PageLine>();
      line->xPos = i * 80;
      line->yPos = i * 16;
      line->block.style.characterSpacing = tracking;
      line->block.range = {uint32_t(i * 3), uint32_t((i + 1) * 3)};
      line->block.text = i == 0 ? "one" : "two";
      page->elements.push_back(std::move(line));
    }
    activity.pages.clear();
    activity.pages.push_back(std::move(page));
    assert(activity.extractWords());
    assert(activity.wordCount == 2);
    expect(activity, 0, 1, "one\ntwo");
    activity.words[1].startOffset += 3;  // Whitespace-formatted XHTML has an offset gap.
    expect(activity, 0, 1, "one\ntwo");
    activity.pages[0]->elements[1]->block.prefixSpace = true;
    assert(activity.extractWords());
    assert(activity.wordCount == 2);
    expect(activity, 0, 1, "one\ntwo");
    activity.renderer.draws.clear();
    activity.renderer.fills.clear();
    activity.rangeStart = 0;
    activity.selected = 1;
    activity.drawSelection();
    assert(activity.renderer.draws.empty());
    assert(activity.renderer.fills.size() == 2);
    for (size_t i = 0; i < 2; ++i) {
      assert(activity.renderer.fills[i].width == activity.words[i].width);
      assert(activity.renderer.fills[i].x == activity.words[i].x);
    }
    for (size_t i = 0; i < 2; ++i) {
      assert(activity.words[i].width == 24 + 2 * tracking);
    }
    EpubReaderActivity reader{activity.renderer};
    savedClippings.clipping.startOffset = 0;
    savedClippings.clipping.endOffset = 3;
    activity.renderer.fills.clear();
    assert(reader.drawClippingHighlights(*activity.pages[0], 0, 0, 0));
    assert(activity.renderer.fills.size() == 1);
    const int width = activity.words[0].width;
    assert(activity.renderer.fills[0].width == width);
    assert(reader.clippingAtPoint(*activity.pages[0], width - 1, 8) == 0);
    assert(reader.clippingAtPoint(*activity.pages[0], width, 8) == -1);
    // A clipping stored by page: an explicit page index replaces the current page.
    const Clipping byOffset = savedClippings.clipping;
    savedClippings.clipping.startOffset = savedClippings.clipping.endOffset = UINT32_MAX;
    savedClippings.clipping.startPage = savedClippings.clipping.endPage = 1;
    savedClippings.clipping.startWordIndex = 0;
    savedClippings.clipping.endWordIndex = 0;
    savedClippings.clipping.pageCount = 2;
    savedClippings.clipping.layoutSignature = readerRenderSpecSignature(
        SETTINGS.readerRenderSpec(reader.buildViewportWidth, reader.buildViewportHeight));
    reader.sectionData.pageCount = 2;
    activity.renderer.fills.clear();
    assert(!reader.drawClippingHighlights(*activity.pages[0], 0, 0, 0));
    assert(activity.renderer.fills.empty());
    assert(reader.drawClippingHighlights(*activity.pages[0], 0, 0, 0, 1));
    assert(activity.renderer.fills.size() == 1);
    reader.sectionData.pageCount = 1;
    savedClippings.clipping = byOffset;
    savedClippings.clipping.startOffset = 10;
    savedClippings.clipping.endOffset = 13;
    activity.renderer.fills.clear();
    assert(!reader.drawClippingHighlights(*activity.pages[0], 0, 0, 0));
    assert(activity.renderer.fills.empty());
  }
  for (const auto& logical : {std::vector<std::string>{"אחד", "alpha", "beta", "שני"},
                              std::vector<std::string>{"واحد", "alpha", "beta", "اثنان"}}) {
    loadLine(activity, logical, true);
    const char* visualSecond = activity.words[1].text;
    expect(activity, 0, 3, (logical[0] + " alpha beta " + logical[3]).c_str());
    expect(activity, 1, 2, "alpha beta");
    expect(activity, 2, 2, "alpha");
    assert(activity.words[1].text == visualSecond);  // Export must not change navigation order.
  }
  const std::vector<std::string> ltr{"alpha", "אחד", "שני", "beta"};
  loadLine(activity, ltr, false);
  expect(activity, 0, 3, "alpha אחד שני beta");
  const std::vector<std::string> firstLine{"אחד", "alpha", "beta", "שני"};
  const std::vector<std::string> secondLine{"واحد", "gamma", "delta", "اثنان"};
  loadLine(activity, firstLine, true);
  loadLine(activity, secondLine, true, 4, 40, 1);
  expect(activity, 0, 7, "אחד alpha beta שני واحد gamma delta اثنان");
  activity.words[4].paragraphStart = true;
  expect(activity, 0, 7, "אחד alpha beta שני\nواحد gamma delta اثنان");
  const std::vector<std::string> plain{"one", "two"};
  loadLine(activity, plain, false);
  activity.words[0].startOffset = activity.words[0].endOffset = UINT32_MAX;
  expect(activity, 0, 1, "one two");
  activity.words[1].startOffset = activity.words[1].endOffset = UINT32_MAX;
  expect(activity, 0, 1, "one two");
  activity.words[0].text = "discre-";
  activity.words[0].startOffset = 0;
  activity.words[0].endOffset = 6;
  activity.words[1].text = "tionary";
  activity.words[1].startOffset = 6;
  activity.words[1].endOffset = 13;
  activity.words[0].discretionaryHyphen = true;
  expect(activity, 0, 1, "discretionary");
  activity.words[0].text = "Café";
  activity.words[0].endOffset = 5;
  activity.words[0].discretionaryHyphen = false;
  activity.words[1].text = "s";
  activity.words[1].startOffset = 5;
  activity.words[1].endOffset = 6;
  expect(activity, 0, 1, "Cafés");
  activity.words[0].text = "Café-";
  activity.words[0].discretionaryHyphen = true;
  expect(activity, 0, 1, "Cafés");
  activity.words[0].endOffset = 6;
  activity.words[0].discretionaryHyphen = false;
  activity.words[1].startOffset = 6;
  activity.words[1].endOffset = 7;
  expect(activity, 0, 1, "Café-s");
  const std::string oversized(CLIPPING_TEXT_MAX + 1, 'x');
  activity.words[0].text = oversized.c_str();
  std::string text;
  assert(!activity.buildSelectedText(0, 0, text));
  std::string expected;
  for (int i = 0; i < 240; ++i) {
    activity.words[i] = {};
    activity.words[i].text = "word";
    activity.words[i].startOffset = (239 - i) * 5;
    activity.words[i].endOffset = activity.words[i].startOffset + 4;
    if (i != 0) expected += ' ';
    expected += "word";
  }
  expect(activity, 0, 239, expected.c_str());
}
"""
with tempfile.TemporaryDirectory() as directory:
    cpp = Path(directory) / "selection.cpp"
    executable = Path(directory) / "selection"
    bidi_object = Path(directory) / "minibidi.o"
    cpp.write_text(harness)
    subprocess.run(["cc", "-c", str(ROOT / "lib/MiniBidi/minibidi.c"), "-o", str(bidi_object)], check=True)
    subprocess.run([
        "c++", "-std=c++20", "-Wall", "-Wextra", "-Werror",
        "-I", str(ROOT / "src"), "-I", str(ROOT / "lib/Memory"),
        "-I", str(ROOT / "test/minibidi_arabic/stubs"),
        "-I", str(ROOT / "lib/MiniBidi"), "-I", str(ROOT / "lib/Utf8"),
        "-I", str(ROOT / "lib/Epub"),
        str(cpp), str(bidi_object), str(ROOT / "lib/MiniBidi/BidiUtils.cpp"),
        str(ROOT / "lib/Utf8/Utf8.cpp"), "-o", str(executable),
    ], check=True)
    subprocess.run([str(executable)], check=True)
print("Clipping selection text regression checks passed")
