#pragma once

#if CUSTOM_DCNA_FEATURES

#include <I18n.h>

#include <cstdint>
#include <string>

class OptionPopup;

namespace dcna {

using ApplyCallback = void (*)(void* ctx);

void saveSettingsCallback(void* ctx);

std::string formatLineSpacingPercent();
void showLineSpacingPopup(OptionPopup& popup, ApplyCallback onApplied, void* ctx = nullptr);
void showMarginPopup(OptionPopup& popup, StrId title, uint8_t& field, ApplyCallback onApplied, void* ctx = nullptr);

}  // namespace dcna

#endif
