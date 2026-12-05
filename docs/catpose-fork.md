# CAT Pose fork notes

This branch is upstream CrossPoint `master` (2.x) plus the fork's own features. The games from the 1.2.x fork
(Tretis, Sudoku, Cat Run) are not carried over.

## Thai

- **UI and reading fonts**: the built-in Ubuntu UI fonts and the Noto Sans reading fonts include Thai
  (U+0E01–U+0E5B) from Noto Sans Thai, so menus and books render Thai without an SD font.
  Regenerate with `lib/EpdFont/scripts/convert-builtin-fonts.sh`.
- **SD fonts**: `fontconvert_sdcard.py --intervals latin-ext,thai --sizes 8,10,12,14,16,18` builds a Thai
  `.cpfont` family; Thai is a UI-fallback probe script, so sizes 8/10/12 also cover Thai UI text.
- **Line breaking**: Thai runs are split at dictionary word boundaries (`ThaiWordBreaker`, ~37k words from
  PyThaiNLP's ORST list, `scripts/generate_thai_word_dawg.py`) and pushed as gap-less breakable tokens, the
  same model CJK uses. U+200B (zero-width space) in EPUBs is honoured as a break opportunity.
- **User dictionary**: optional `/crosspoint/thai_dict.txt` on the SD card, one word per line (`#` comments),
  up to 200 words, loaded at boot.
- **Mark placement**: Thai vowel signs and tone marks are zero-advance combining marks drawn at the font's own
  offsets from the pen; a tone mark over an upper vowel (or before Sara Am) is raised so they don't collide.
- **Language**: Thai UI translation in `lib/I18n/translations/thai.yaml`.

## Lock screen

Settings → System → Lock Screen: on/off, 4-digit PIN and two message lines. While enabled, every boot and wake
asks for the PIN before Home or the reader opens; Back on the lock screen goes back to sleep. Opening the lock
settings asks for the current PIN.

## CatPose theme

Settings → Display → UI Theme → CatPose (the default for fresh settings): sleeping-cat welcome band, a carousel of
up to five recent books with the selected cover enlarged, and a two-column menu grid. Boot and sleep screens use
the CAT Pose logos (`src/images/Logo120.h`, `src/images/BootLogo.h`, `scripts/gen_boot_logo.py`).

## Updates

OTA reads `https://api.github.com/repos/teerarattanapon/crosspoint-reader/releases/latest` and downloads the
asset named `crosspoint-<tag>-<device>.bin` (`-x3-x4` for the X4/X3 build), which `.github/workflows/release.yml`
uploads when a release is published. Devices still on the 1.2.x fork look for an asset named `firmware.bin`, so
attach the X4 build under that name too until they have moved over.
