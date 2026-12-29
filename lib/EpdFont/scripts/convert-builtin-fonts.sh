#!/bin/bash

set -e

cd "$(dirname "$0")"

READER_FONT_STYLES=("Regular" "Italic" "Bold" "BoldItalic")
NOTOSANS_FONT_SIZES=(12 14 16 18)

for size in ${NOTOSANS_FONT_SIZES[@]}; do
  for style in ${READER_FONT_STYLES[@]}; do
    font_name="notosans_${size}_$(echo $style | tr '[:upper:]' '[:lower:]')"
    font_path="../builtinFonts/source/NotoSans/NotoSans-${style}.ttf"
    output_path="../builtinFonts/${font_name}.h"
    python fontconvert.py $font_name $size $font_path --2bit --compress --pnum --zopfli --force-autohint > $output_path
    echo "Generated $output_path"
  done
done

# Arabic glyphs for UI text (menus, file browser titles). The built-in fonts
# must cover the *output* of MiniBidi's do_shape() — contextual presentation
# forms — not base letters, or shaped UI text silently drops glyphs.
# Curated for firmware-size budget: core Arabic (Presentation Forms-B,
# incl. the Lam-Alef ligature forms) plus the Farsi/Urdu extra letters'
# Presentation Forms-A blocks, the few characters shaping leaves at their
# base codepoint, Arabic punctuation, and both digit sets. No harakat and
# no Sindhi/Pashto/Kurdish forms — book text gets those from SD-card fonts.
ARABIC_INTERVALS=(
  --additional-intervals 0x060C,0x060C  # Arabic comma
  --additional-intervals 0x061B,0x061B  # Arabic semicolon
  --additional-intervals 0x061F,0x061F  # Arabic question mark
  --additional-intervals 0x0621,0x0621  # hamza (non-joining, never shaped)
  --additional-intervals 0x0640,0x0640  # tatweel
  --additional-intervals 0x0654,0x0654  # Persian/Urdu ezafe hamza, Arabic hamza carriers
  --additional-intervals 0x0660,0x0669  # Arabic-Indic digits
  --additional-intervals 0x06BA,0x06BA  # noon ghunna base (initial/medial keep base cp)
  --additional-intervals 0x06D4,0x06D4  # Urdu full stop
  --additional-intervals 0x06D5,0x06D5  # ae (isolated; Kurdish/Uyghur/Ottoman) — has no presentation form
  --additional-intervals 0x06F0,0x06F9  # extended Arabic-Indic digits (Farsi/Urdu)
  --additional-intervals 0xFB56,0xFB59  # peh (Farsi)
  --additional-intervals 0xFB66,0xFB69  # tteh (Urdu)
  --additional-intervals 0xFB7A,0xFB7D  # tcheh (Farsi)
  --additional-intervals 0xFB88,0xFB95  # ddal, jeh, rreh (Urdu), keheh, gaf (Farsi/Urdu)
  --additional-intervals 0xFB9E,0xFB9F  # noon ghunna isolated/final (Urdu)
  --additional-intervals 0xFBA6,0xFBB1  # heh goal, heh doachashmee, yeh barree(+hamza) (Urdu)
  --additional-intervals 0xFBFC,0xFBFF  # farsi yeh (Farsi/Urdu)
  --additional-intervals 0xFE80,0xFEFC  # Presentation Forms-B: core Arabic + Lam-Alef
)

# UI text is heavy (SemiBold = 600, ExtraBold = 800, cut from the variable
# fonts) so its strokes stay solid at the 1-bit cutoff in fontconvert.py. The
# Noto fallbacks are cut at similar weights so Hebrew, Arabic and other scripts
# match the Latin text.
SOURCE=../builtinFonts/source
ui_font() {  # name size primary-font style [fontconvert options...]
  local name=$1 size=$2 primary=$3 style=$4
  shift 4
  # Lexend backs up Outfit, which has no Vietnamese; for Lexend it is a no-op.
  python fontconvert.py "$name" "$size" \
    "$SOURCE/$primary" \
    "$SOURCE/Lexend/Lexend-${style}.ttf" \
    "$SOURCE/NotoSans/NotoSans-${style}.ttf" \
    "$SOURCE/NotoSansHebrew/NotoSansHebrew-${style}.ttf" \
    "$SOURCE/NotoSansArabic/NotoSansArabic-${style}.ttf" \
    --additional-intervals 0x05D0,0x05EA "${ARABIC_INTERVALS[@]}" --force-autohint "$@" > "../builtinFonts/${name}.h"
  echo "Generated ../builtinFonts/${name}.h"
}

ui_font lexend_8_regular 8 Lexend/Lexend-SemiBold.ttf SemiBold
for size in 10 12; do
  ui_font lexend_${size}_regular $size Lexend/Lexend-SemiBold.ttf SemiBold
  ui_font lexend_${size}_bold $size Lexend/Lexend-ExtraBold.ttf ExtraBold
done

# Screen titles in the Neo theme.
ui_font outfit_12_bold 12 Outfit/Outfit-Bold.ttf ExtraBold

# Clock, battery percent and other short figures in the Neo theme. ASCII and
# Latin only: these strings are never translated. The file is not named after
# the source font because "Plex" is a Reserved Font Name.
python fontconvert.py mono_8_bold 8 $SOURCE/IBMPlexMono/IBMPlexMono-Bold.ttf --force-autohint > ../builtinFonts/mono_8_bold.h

# Native 2-bit faces for the Plus at 1.5x. UI glyphs are drawn without prewarming.
ui_font lexend_12_regular_2bit 12 Lexend/Lexend-SemiBold.ttf SemiBold --2bit
for size in 15 18; do
  ui_font lexend_${size}_regular_2bit $size Lexend/Lexend-SemiBold.ttf SemiBold --2bit
  ui_font lexend_${size}_bold_2bit $size Lexend/Lexend-ExtraBold.ttf ExtraBold --2bit
done
ui_font outfit_18_bold_2bit 18 Outfit/Outfit-Bold.ttf ExtraBold --2bit
python fontconvert.py mono_12_bold_2bit 12 $SOURCE/IBMPlexMono/IBMPlexMono-Bold.ttf --2bit --force-autohint > ../builtinFonts/mono_12_bold_2bit.h

echo ""
echo "Running compression verification..."
python verify_compression.py ../builtinFonts/
