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
  // True when the current UI language reads right to left. Screens are then mirrored:
  // see UITheme::mirrorX() and freeink::ui::DeviceContext::rtl.
  bool isRtl() const;
  static Language languageFromCode(const char* code);

 private:
  I18n() : _language(Language::EN) {}

  Language _language;
};

// Convenience macros
#define tr(id) I18n::getInstance().get(StrId::id)
#define I18N I18n::getInstance()
