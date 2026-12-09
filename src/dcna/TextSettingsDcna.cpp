#include "dcna/TextSettingsDcna.h"

#if CUSTOM_DCNA_FEATURES

#include <string>
#include <vector>

#include "CrossPointSettings.h"
#include "components/OptionPopup.h"
#include "dcna/ReaderLayoutSettings.h"

namespace dcna {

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

}  // namespace dcna

#endif
