#pragma once

#include <I18n.h>

#include <cstddef>

/**
 * Translations loaded from the SD card.
 *
 * A build can leave languages out of flash with `custom_i18n_builtin_langs`.
 * Their enum value, code and display name stay, but no string table is
 * compiled. This module reads a pack from the card instead:
 *
 *   /.crosspoint/lang/<CODE>.txt
 *
 * One translated string per line, in StrId order (see
 * scripts/build_lang_pack.py). An empty line means "not translated" and falls
 * back to English.
 */
namespace sdtranslation {

/// Directory holding the packs, relative to the SD card root.
constexpr const char* kDirectory = "/.crosspoint/lang";

/// Largest pack we accept. The offset table indexes with 16 bits, and a
/// translated UI is roughly 25-60 KB of UTF-8 text.
constexpr size_t kMaxPackBytes = 60 * 1024;

/// True when a pack for `lang` exists on the card.
bool isAvailable(Language lang);

/// True when this build compiles `lang`'s strings into flash.
bool isCompiled(Language lang);

/// Load the pack for `lang` if it is not the active table yet. Returns true
/// when the table now serves `lang` (either the pack or a compiled language).
bool ensureLoaded(Language lang);

/// Drop the runtime table. The next I18n lookup uses the compiled data.
void unload();

/// Make the selected language readable: nothing to do for a compiled language,
/// the pack for one that is not. Returns false when the language has no pack, in
/// which case the caller should fall back to English.
bool refreshForCurrentLanguage();

}  // namespace sdtranslation
