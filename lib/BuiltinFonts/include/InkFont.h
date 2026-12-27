#pragma once

#include <ComplexShaper.h>
#include <EpdFont.h>
#include <HalStorage.h>
#include <InkTypeCard.h>
#include <SdCardFontMap.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

// A font from the SD card stored as outlines: one .inkfont file with up to four styles that draws
// at any size. An index (character map, widths, kerning) is read from memory-mapped flash, or from
// PSRAM on boards that have it. The outlines stay on the card. The letters of a page are read and
// drawn once, before the page is.
class InkFont {
 public:
  static constexpr uint8_t STYLES = 4;

  InkFont() = default;
  ~InkFont();
  InkFont(const InkFont&) = delete;
  InkFont& operator=(const InkFont&) = delete;

  bool load(const char* path, uint8_t pointSize);
  // Null for a style the file does not have, except regular.
  const EpdFont* font(uint8_t style) const { return styles_[style].file ? &styles_[style].font : nullptr; }
  uint32_t contentHash() const { return hash_; }

  static bool isInkFont(const uint8_t* header, size_t length);
  // Draws the letters that prewarmHandler was given while the raster's memory was in use.
  static void drawPending();
  // While set, drawPending() asks before each letter whether to stop. What it leaves is drawn by the
  // next call or when it is needed.
  struct Stop {
    bool (*ask)(void* context);
    void* context;
    Stop(bool (*ask)(void*), void* context) : ask(ask), context(context) { stop_ = this; }
    ~Stop() { stop_ = nullptr; }
    Stop(const Stop&) = delete;
    Stop& operator=(const Stop&) = delete;
  };
  // Frees all drawn letters. They are read again when needed.
  static void releaseCaches();
  // True once per loaded font when some of its glyphs could not be read and are left blank.
  static bool takeDamageNotice() { return damageNotice_.exchange(false); }

  struct File;

 private:
  struct Style {
    std::shared_ptr<File> file;
    uint32_t cacheKey = 0;
    uint8_t pixels = 0, number = 0;
    EpdFontData data{};
    EpdFont font{&data};
    std::vector<EpdLigaturePair> ligatures;
    // Tables that join and reorder the letters of an Indic script. Null if the file has none.
    std::unique_ptr<ComplexShaper> shaper;
    uint32_t tablesOffset = 0, tablesLength = 0, tablesKey = 0;
    const freeink::inktype::CardFace& card() const;

    enum class Result : uint8_t { Kept, NoRoom, Damaged };
    // Reads `ahead` bytes if that is more than the letter: its neighbours are then there without reading.
    bool readOutline(HalFile& file, bool& open, unsigned index, unsigned ahead = 0) const;
    Result keep(unsigned index, freeink::inktype::Metrics& box) const;
  };
  static void metrics(void* context, unsigned index, EpdGlyph& out);
  static uint16_t advance(void* context, unsigned index);
  static void prewarm(void* context, const char* text);
  static const uint8_t* bitmap(void* context, const EpdGlyph* glyph);
  static int8_t kerning(void* context, uint32_t left, uint32_t right);
  static bool shape(void* context, const char* text, std::string* out);
  static bool loadTables(void* context, ComplexShaper::Blob* out);
  static void findLigatures(Style& style);

  static inline std::atomic<bool> damageNotice_{false};
  static inline Stop* stop_ = nullptr;
  Style styles_[STYLES];
  uint32_t hash_ = 0;
};
