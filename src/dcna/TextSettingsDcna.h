#pragma once

#if CUSTOM_DCNA_FEATURES

#include <Epub/LineGuide.h>
#include <I18n.h>

#include <cstdint>
#include <string>

class GfxRenderer;
class OptionPopup;

namespace dcna {

using ApplyCallback = void (*)(void* ctx);

void saveSettingsCallback(void* ctx);

std::string formatLineSpacingPercent();
void showLineSpacingPopup(OptionPopup& popup, ApplyCallback onApplied, void* ctx = nullptr);
void showMarginPopup(OptionPopup& popup, StrId title, uint8_t& field, ApplyCallback onApplied, void* ctx = nullptr);

// TextSettingsActivity dispatchers (keep upstream hooks compact).
bool handleLayoutRowConfirm(int row, int lineSpacingRow, int marginHRow, int marginVRow, OptionPopup& popup);
bool formatLayoutRowValue(int row, int lineSpacingRow, int marginHRow, int marginVRow, std::string& out);
bool handleStyleRowConfirm(int row, int lineGuideFirstRow, OptionPopup& popup);
std::string lineGuideRowValue(int guideRowIndex);

lineguide::Config makeLineGuideConfig(const GfxRenderer& renderer, int fontId);

}  // namespace dcna

#endif
