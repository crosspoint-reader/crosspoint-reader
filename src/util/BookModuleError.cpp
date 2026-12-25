#include "BookModuleError.h"

#if CROSSPOINT_BOOK_MODULES

#include <I18n.h>

#include "components/OptionPopup.h"

namespace {
StrId errorText(const BookModule::Error error) {
  switch (error) {
    case BookModule::Error::Missing:
      return StrId::STR_BOOK_MODULE_MISSING;
    case BookModule::Error::Incompatible:
      return StrId::STR_BOOK_MODULE_OUTDATED;
    case BookModule::Error::OutOfMemory:
      return StrId::STR_MEMORY_ERROR;
    case BookModule::Error::Protected:
      return StrId::STR_BOOK_PROTECTED;
    case BookModule::Error::Unsupported:
      return StrId::STR_BOOK_UNSUPPORTED;
    case BookModule::Error::ReadError:
      return StrId::STR_BOOK_READ_ERROR;
    case BookModule::Error::None:
    case BookModule::Error::Damaged:
      break;
  }
  return StrId::STR_BOOK_DAMAGED;
}
}  // namespace

void showBookModuleError(OptionPopup& popup, const BookModule::Error error, std::function<void(int)> onClose) {
  const char* options[] = {I18N.get(StrId::STR_OK_BUTTON)};
  popup.showMessage("", I18N.get(errorText(error)), options, 1, 0, std::move(onClose));
}

#endif
