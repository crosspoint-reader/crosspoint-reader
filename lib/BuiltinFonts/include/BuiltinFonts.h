#pragma once

#include <EpdFontFamily.h>
#include <noto/Config.h>

#include <cstddef>
#include <cstdint>
#include <string_view>

class FontScratch;

// The built-in Sans and Serif. One copy of each outline draws every size, so nothing is loaded or
// decompressed up front. Drawn glyphs stay in a small cache for the page being rendered.
//
// Rendering happens on one task at a time, under the render lock. The cache relies on that.
namespace builtinFonts {

inline constexpr uint8_t MIN_POINT_SIZE = 8, MAX_POINT_SIZE = 22;

// Whether this firmware has the Serif fonts. Without them `serif` below is ignored.
inline constexpr bool HAS_SERIF = freeink::noto::hasSerif;

// Reader sizes MIN_POINT_SIZE to MAX_POINT_SIZE.
EpdFontFamily readerFamily(bool serif, uint8_t pointSize);
// Menu text: 8, 10 or 12 points. 8 has no bold.
EpdFontFamily uiFamily(bool serif, uint8_t pointSize);
// The same in grays for a board that draws its menus at 1.5 times the size: 12, 15 or 18 points. 12 has no bold.
EpdFontFamily scaledUiFamily(bool serif, uint8_t pointSize);

inline bool isBuiltin(const EpdFontData* data) { return data && data->metricsHandler; }

// Working memory shared with the prewarm scan. Without it glyphs draw slowly and are not cached.
void setScratch(FontScratch* scratch);

// Free memory the cache must leave over. A menu may be drawn while a TLS connection starts.
inline constexpr size_t READER_RESERVE = 24 * 1024;
inline constexpr size_t MENU_RESERVE = 40 * 1024;

// The cache is allocated by the first glyph that needs it after beginPage() and freed by endPage().
// Without room for it, glyphs are drawn again each time.
void beginPage(size_t reserve = READER_RESERVE);
void endPage();

// Around a reader page. Entries survive to the next page while memory allows, which saves drawing
// most Han and Hangul again.
void enterPage();
// Frees the letters that were kept for the next pages.
void releaseLetters();
void leavePage();

// Gray text can use bold Han and kana. A packed page already has its black plane.
// Finish returns whether its weight must be redrawn if the gray pass fails.
#if FREEINK_NOTO_CJK
void prepareGrayPage(bool packedHit);
bool finishGrayPage(bool packed);
#else
inline void prepareGrayPage(bool) {}
inline bool finishGrayPage(bool) { return false; }
#endif

// Empties the cache now if the characters of `text` do not fit, instead of halfway through a page.
void reservePage(const EpdFontData* data, const char* text);

// Some Han characters are drawn differently in Chinese and Japanese books, and dashes and ellipses
// stand at the middle of the line in both. Chinese curly quotes occupy a full cell except for apostrophes in Latin
// words. A section hint changes only Han drawings, never the measured width of a quote.
void setLanguage(std::string_view language, bool preferTraditionalHan = false);

// Places the marks of one Hebrew or Arabic letter where the full Noto fonts put them.
class MarkAnchors {
 public:
  MarkAnchors() = default;
  MarkAnchors(const EpdFontData* font, const uint32_t letter, const bool onAlef = false)
      : font(font), letter(letter), onAlef(onAlef) {}
  // Call for each mark in turn. `rest` is the text after it. `x` and `y` are pixels right of and above the letter's
  // pen position. False when the font has no place for this mark on this letter, or the mark is from another font.
  bool place(uint32_t mark, const EpdFontData* markFont, const char* rest, int& x, int& y);
  // After a lam-alef, the next marks belong to the alef.
  void toAlef() {
    if (letter >= 0xFEF5 && letter <= 0xFEFC) *this = {font, letter, true};
  }

 private:
  const EpdFontData* font = nullptr;
  uint32_t letter = 0;
  uint8_t stacked[2]{};  // Steps the next mark above and below goes farther from the letter
  bool onAlef = false;
};

// For a book title in a menu, while no book is open. Measure and draw it in the same scope.
class LanguageScope {
 public:
  explicit LanguageScope(const std::string_view language) { setLanguage(language); }
  ~LanguageScope() { setLanguage({}); }
  LanguageScope(const LanguageScope&) = delete;
  LanguageScope& operator=(const LanguageScope&) = delete;
};

}  // namespace builtinFonts
