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
  const char* getLanguageName(Language lang) const;
  static Language languageFromCode(const char* code);

  // A translation table loaded at runtime (e.g. from the SD card) for a language
  // this build does not compile in. `offsets` has one entry per StrId; 0xFFFF
  // marks a key the pack does not translate, which falls back to English.
  // The caller owns both buffers and must outlive the table.
  void setExternalStrings(Language lang, const char* data, const uint16_t* offsets);
  void clearExternalStrings();
  bool hasExternalStrings(Language lang) const {
    return _externalData != nullptr && _externalLang == lang;
  }

 private:
  I18n() : _language(Language::EN) {}

  Language _language;
  const char* _externalData = nullptr;
  const uint16_t* _externalOffsets = nullptr;
  Language _externalLang = Language::EN;
};

// Convenience macros
#define tr(id) I18n::getInstance().get(StrId::id)
#define I18N I18n::getInstance()
