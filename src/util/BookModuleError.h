#pragma once

#include <BookModule.h>

#if CROSSPOINT_BOOK_MODULES

#include <functional>

class OptionPopup;

// Says why a book did not open. Any choice calls onClose.
void showBookModuleError(OptionPopup& popup, BookModule::Error error, std::function<void(int)> onClose);

#endif
