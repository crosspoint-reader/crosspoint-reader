#include "dcna/TextSettingsDcna.h"

#if CUSTOM_DCNA_FEATURES

#include <algorithm>
#include <iterator>
#include <string>
#include <vector>

#include "CrossPointSettings.h"
#include "components/OptionPopup.h"
#include "dcna/ReaderLayoutSettings.h"

namespace dcna {

namespace {

constexpr StrId GUIDE_MODE_IDS[] = {StrId::STR_STATE_OFF, StrId::STR_DCNA_LINE_GUIDE_DOTS,
                                    StrId::STR_DCNA_LINE_GUIDE_DASHES};
constexpr StrId GUIDE_TONE_IDS[] = {StrId::STR_DCNA_TONE_LIGHT, StrId::STR_DCNA_TONE_MEDIUM};

}  // namespace

void saveSettingsCallback(void*) { SETTINGS.saveToFile(); }

std::string formatLineSpacingPercent() { return std::to_string(SETTINGS.lineSpacingPercent) + "%"; }

void showLineSpacingPopup(OptionPopup& popup, const ApplyCallback onApplied, void* const ctx) {
  constexpr int count = (LINE_PCT_MAX - LINE_PCT_MIN) / LINE_PCT_STEP + 1;
  std::vector<std::string> options;
  options.reserve(count);
  for (int pct = LINE_PCT_MIN; pct <= LINE_PCT_MAX; pct += LINE_PCT_STEP) {
    options.push_back(std::to_string(pct) + "%");
  }
  const int cur = (clampLinePercent(SETTINGS.lineSpacingPercent) - LINE_PCT_MIN) / LINE_PCT_STEP;
  popup.show(StrId::STR_LINE_SPACING, options, cur, [onApplied, ctx](const int idx) {
    SETTINGS.lineSpacingPercent = static_cast<uint8_t>(LINE_PCT_MIN + idx * LINE_PCT_STEP);
    if (onApplied) onApplied(ctx);
  });
}

void showMarginPopup(OptionPopup& popup, const StrId title, uint8_t& field, const ApplyCallback onApplied,
                     void* const ctx) {
  constexpr int count = (MARGIN_MAX - MARGIN_MIN) / MARGIN_STEP + 1;
  std::vector<std::string> options;
  options.reserve(count);
  for (int px = MARGIN_MIN; px <= MARGIN_MAX; px += MARGIN_STEP) {
    options.push_back(std::to_string(px));
  }
  const int cur = (clampMargin(field) - MARGIN_MIN) / MARGIN_STEP;
  popup.show(title, options, cur, [&field, onApplied, ctx](const int idx) {
    field = static_cast<uint8_t>(MARGIN_MIN + idx * MARGIN_STEP);
    if (onApplied) onApplied(ctx);
  });
}

bool handleLayoutRowConfirm(const int row, const int lineSpacingRow, const int marginHRow, const int marginVRow,
                            OptionPopup& popup) {
  if (row == lineSpacingRow) {
    showLineSpacingPopup(popup, saveSettingsCallback);
    return true;
  }
  if (row == marginHRow) {
    showMarginPopup(popup, StrId::STR_DCNA_MARGIN_H, SETTINGS.screenMarginH, saveSettingsCallback);
    return true;
  }
  if (row == marginVRow) {
    showMarginPopup(popup, StrId::STR_DCNA_MARGIN_V, SETTINGS.screenMarginV, saveSettingsCallback);
    return true;
  }
  return false;
}

bool formatLayoutRowValue(const int row, const int lineSpacingRow, const int marginHRow, const int marginVRow,
                          std::string& out) {
  if (row == lineSpacingRow) {
    out = formatLineSpacingPercent();
    return true;
  }
  if (row == marginHRow) {
    out = std::to_string(SETTINGS.screenMarginH);
    return true;
  }
  if (row == marginVRow) {
    out = std::to_string(SETTINGS.screenMarginV);
    return true;
  }
  return false;
}

std::string lineGuideRowValue(const int guideRowIndex) {
  switch (guideRowIndex) {
    case 0: {
      const uint8_t v = SETTINGS.lineGuideMode;
      return I18N.get(v < std::size(GUIDE_MODE_IDS) ? GUIDE_MODE_IDS[v] : StrId::STR_STATE_OFF);
    }
    case 1: {
      const int v = std::clamp<int>(SETTINGS.lineGuideOffset, lineguide::OFFSET_MIN, lineguide::OFFSET_MAX);
      return v > 0 ? ("+" + std::to_string(v)) : std::to_string(v);
    }
    case 2: {
      const uint8_t v = SETTINGS.lineGuideTone;
      return I18N.get(v < std::size(GUIDE_TONE_IDS) ? GUIDE_TONE_IDS[v] : StrId::STR_DCNA_TONE_LIGHT);
    }
    default:
      return "";
  }
}

bool handleStyleRowConfirm(const int row, const int lineGuideFirstRow, OptionPopup& popup) {
  const int guideRowIndex = row - lineGuideFirstRow;
  switch (guideRowIndex) {
    case 0: {
      const int cur = SETTINGS.lineGuideMode < std::size(GUIDE_MODE_IDS) ? SETTINGS.lineGuideMode : 0;
      popup.show(StrId::STR_DCNA_LINE_GUIDE, GUIDE_MODE_IDS, static_cast<int>(std::size(GUIDE_MODE_IDS)), cur,
                 [](const int idx) {
                   SETTINGS.lineGuideMode = static_cast<uint8_t>(idx);
                   SETTINGS.saveToFile();
                 });
      return true;
    }
    case 1: {
      constexpr int count = lineguide::OFFSET_MAX - lineguide::OFFSET_MIN + 1;
      std::vector<std::string> options;
      options.reserve(count);
      for (int px = lineguide::OFFSET_MIN; px <= lineguide::OFFSET_MAX; ++px) {
        options.push_back(px > 0 ? ("+" + std::to_string(px)) : std::to_string(px));
      }
      const int cur = std::clamp<int>(SETTINGS.lineGuideOffset, lineguide::OFFSET_MIN, lineguide::OFFSET_MAX) -
                      lineguide::OFFSET_MIN;
      popup.show(StrId::STR_DCNA_LINE_GUIDE_OFFSET, options, cur, [](const int idx) {
        SETTINGS.lineGuideOffset = static_cast<int8_t>(lineguide::OFFSET_MIN + idx);
        SETTINGS.saveToFile();
      });
      return true;
    }
    case 2: {
      const int cur = SETTINGS.lineGuideTone < std::size(GUIDE_TONE_IDS) ? SETTINGS.lineGuideTone : 0;
      popup.show(StrId::STR_DCNA_LINE_GUIDE_TONE, GUIDE_TONE_IDS, static_cast<int>(std::size(GUIDE_TONE_IDS)), cur,
                 [](const int idx) {
                   SETTINGS.lineGuideTone = static_cast<uint8_t>(idx);
                   SETTINGS.saveToFile();
                 });
      return true;
    }
    default:
      return false;
  }
}

lineguide::Config makeLineGuideConfig(const bool bwOnly) {
  lineguide::Config cfg;
  const uint8_t mode = SETTINGS.lineGuideMode;
  cfg.mode =
      mode <= static_cast<uint8_t>(lineguide::Mode::Dashes) ? static_cast<lineguide::Mode>(mode) : lineguide::Mode::Off;
  cfg.offsetPx = std::clamp<int8_t>(SETTINGS.lineGuideOffset, lineguide::OFFSET_MIN, lineguide::OFFSET_MAX);
  cfg.tone = SETTINGS.lineGuideTone == static_cast<uint8_t>(lineguide::Tone::Medium) ? lineguide::Tone::Medium
                                                                                     : lineguide::Tone::Light;
  cfg.lineCompression = SETTINGS.getReaderLineCompression();
  cfg.bwOnly = bwOnly;
  return cfg;
}

}  // namespace dcna

#endif
