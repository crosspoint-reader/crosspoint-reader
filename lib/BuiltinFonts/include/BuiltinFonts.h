#pragma once

#include <EpdFontFamily.h>
#include <FreeInkType.h>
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

inline bool isBuiltin(const EpdFontData* data) { return data && data->drawnHandler; }

// Working memory shared with the prewarm scan. Without it glyphs draw slowly and are not cached.
void setScratch(FontScratch* scratch);

// Free memory the cache must leave over. A menu may be drawn while a TLS connection starts.
inline constexpr size_t READER_RESERVE = 24 * 1024;
inline constexpr size_t MENU_RESERVE = 40 * 1024;
// Optional page caches can overlap with layout, grayscale buffers and input.
inline constexpr size_t PAGE_CACHE_RESERVE = 52 * 1024;

// The cache is allocated by the first glyph that needs it after beginPage() and freed by endPage().
// Without room for it, glyphs are drawn again each time.
void beginPage(size_t reserve = READER_RESERVE);
void endPage();

// Draws a glyph of another outline font, or takes it from the page cache. `key` has its top bit set
// and stands for the font, size and glyph.
using DrawGlyph = int (*)(const void* font, const EpdGlyph& glyph, freeink::inktype::Workspace& bands, uint8_t* out,
                          size_t capacity);
const uint8_t* drawCached(uint32_t key, const EpdGlyph& glyph, const void* font, DrawGlyph draw);
// Working memory for drawing. Null while a page is scanned.
freeink::inktype::Workspace* raster();
// Memory for one letter, used until the next one is drawn.
inline constexpr size_t CANVAS_BYTES = 1800;
uint8_t* canvas();

// Around a reader page. Entries survive to the next page while memory allows, which saves drawing
// most Han and Hangul again.
void enterPage();
// Frees the letters that were kept for the next pages.
void releaseLetters();
void leavePage();

// Empties the cache now if the characters of `text` do not fit, instead of halfway through a page.
void reservePage(const EpdFontData* data, const char* text);

// Some Han characters are drawn differently in Chinese and Japanese books, and dashes and ellipses
// stand at the middle of the line in both. Chinese also uses full-width double quotes.
// Set a BCP 47 tag while a book is open and "" after.
void setLanguage(std::string_view language);
bool usesChinesePunctuation();
// Use the SD font's default form when a book has no language.
unsigned hanForm(unsigned defaultForm);

// For a book title in a menu, while no book is open. Measure and draw it in the same scope.
class LanguageScope {
 public:
  explicit LanguageScope(const std::string_view language) { setLanguage(language); }
  ~LanguageScope() { setLanguage({}); }
  LanguageScope(const LanguageScope&) = delete;
  LanguageScope& operator=(const LanguageScope&) = delete;
};

}  // namespace builtinFonts
