#pragma once

#include <BuiltinFonts.h>
#include <HalStorage.h>
#include <SdCardFontMap.h>

#include <atomic>
#include <cstdint>

// A neural family on the card. All point sizes share a single read-only mapping.
// The firmware supplies the shared scripts and shaping for every family.
class InkFont {
 public:
  static_assert(builtinFonts::MIN_POINT_SIZE == INKFONT_MIN_POINT_SIZE &&
                builtinFonts::MAX_POINT_SIZE == INKFONT_MAX_POINT_SIZE);
  static constexpr uint8_t STYLES = 4;
  InkFont() = default;
  ~InkFont();
  InkFont(const InkFont&) = delete;
  InkFont& operator=(const InkFont&) = delete;

  bool load(const char* path, uint8_t pointSize, builtinFonts::Use use = builtinFonts::Use::Book);
  const EpdFont* font(uint8_t style) const { return file_ && style < STYLES ? &styles_[style].font : nullptr; }
  uint32_t contentHash() const { return hash_; }
  // For explicit installs only. May retry a failed map. Hold the render lock as for load().
  static bool supports(HalFile& file);

  struct Stop {
    bool (*ask)(void* context);
    void* context;
    Stop(bool (*ask)(void*), void* context) : ask(ask), context(context) { stop_ = this; }
    ~Stop() { stop_ = nullptr; }
    Stop(const Stop&) = delete;
    Stop& operator=(const Stop&) = delete;
  };
  static bool cancelled() { return stop_ && stop_->ask(stop_->context); }
  static bool takeDamageNotice() { return damageNotice_.exchange(false); }
  static void reportDamage() { damageNotice_ = true; }

 private:
  struct File;
  struct Style {
    builtinFonts::CardFace face{};
    EpdFontData data{};
    EpdFont font{&data};
  };
  static inline std::atomic<bool> damageNotice_{false};
  static inline Stop* stop_ = nullptr;
  File* file_ = nullptr;
  Style styles_[STYLES];
  uint32_t hash_ = 0;
};
