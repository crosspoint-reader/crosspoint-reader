#pragma once

#include <EpdFontFamily.h>
#include <FreeInkNeural.h>

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace builtinFonts {
inline constexpr uint8_t MIN_POINT_SIZE = 8, MAX_POINT_SIZE = 22;
inline constexpr size_t PAGE_CACHE_RESERVE = 52 * 1024;

// Advances read immutable weights. Bounds, drawing and the shared page cache
// require the render lock, including text width measurements during hit testing.
using FaceId = EpdFont::FaceId;

enum class Use : uint8_t { Book, Menu };

struct CardFace : FaceId {
  const FinPack* pack;
};

bool begin();
EpdFontFamily readerFamily(uint8_t family, uint8_t pointSize);
EpdFontFamily uiFamily(uint8_t family, uint8_t pointSize);
void cardFace(CardFace& face, EpdFontData& data, const FinPack& pack, uint8_t slot, uint8_t points, uint8_t style,
              Use use);

inline bool isNeural(const EpdFontData* data) { return data && data->drawnHandler; }

void beginPage();
void endPage();
void enterPage();
bool warmedPage();
void leavePage();
void releaseLetters();

// Tally the unique inputs from the existing page scan before rendering any style.
class PageEstimate {
 public:
  void add(const EpdFont* font, uint32_t cp);
  void prepare() const;

 private:
  unsigned hits_ = 0, misses_ = 0, bytes_ = 0;
};

// A BCP 47 language selects a regional Han form and punctuation metrics.
void setLanguage(std::string_view language);
bool usesChinesePunctuation();

class LanguageScope {
 public:
  explicit LanguageScope(const std::string_view language) { setLanguage(language); }
  ~LanguageScope() { setLanguage({}); }
  LanguageScope(const LanguageScope&) = delete;
  LanguageScope& operator=(const LanguageScope&) = delete;
};
}  // namespace builtinFonts
