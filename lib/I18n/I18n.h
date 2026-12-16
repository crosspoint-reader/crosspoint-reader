#pragma once

#include <cstdint>

#include "I18nKeys.h"
/**
 * Internationalization (i18n) system for CrossPoint Reader
 */

class I18n {
 public:
  static I18n& getInstance();

  // Disable copy
  I18n(const I18n&) = delete;
  I18n& operator=(const I18n&) = delete;

  // Get localized string by ID
  const char* get(StrId id) const;

  Language getLanguage() const { return _language; }
  void setLanguage(Language lang);
  // When the loaded fonts cannot draw the selected language's text, the whole UI
  // falls back to English instead of rendering missing-glyph placeholders.
  static void setEnglishFallback(bool enabled);
  static bool englishFallbackEnabled();
  const char* getLanguageName(Language lang) const;
  static Language languageFromCode(const char* code);

 private:
  I18n() : _language(Language::EN) {}

  Language _language;
};

// Convenience macros
#define tr(id) I18n::getInstance().get(StrId::id)
#define I18N I18n::getInstance()
