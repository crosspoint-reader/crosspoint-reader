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

UI_FONT_SIZES=(10 12)
UI_FONT_STYLES=("Regular" "Bold")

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

for size in ${UI_FONT_SIZES[@]}; do
  for style in ${UI_FONT_STYLES[@]}; do
    font_name="ubuntu_${size}_$(echo $style | tr '[:upper:]' '[:lower:]')"
    # UI text is heavy (SemiBold = 650, ExtraBold = 800, cut from the variable
    # fonts) so its strokes stay solid at the 1-bit cutoff in fontconvert.py.
    # The Noto fallbacks use the same weights so Hebrew, Arabic and other
    # scripts match the Latin text.
    ui_style=$([ "$style" = "Bold" ] && echo ExtraBold || echo SemiBold)
    font_path="../builtinFonts/source/Ubuntu/UbuntuSans-${ui_style}.ttf"
    latin_fallback_path="../builtinFonts/source/NotoSans/NotoSans-${ui_style}.ttf"
    hebrew_path="../builtinFonts/source/NotoSansHebrew/NotoSansHebrew-${ui_style}.ttf"
    arabic_path="../builtinFonts/source/NotoSansArabic/NotoSansArabic-${ui_style}.ttf"
    # Ubuntu lacks the Latin Extended Additional block (U+1EA0-U+1EF9) used for
    # Vietnamese tone marks. Append a Vietnamese-only Ubuntu cut so those glyphs
    # are filled from it while every glyph Ubuntu already has stays unchanged
    # (fontstack is ordered by descending priority).
    viet_path="../builtinFonts/source/Ubuntu/Ubuntu-Vietnamese-${style}.ttf"
    output_path="../builtinFonts/${font_name}.h"
    python fontconvert.py $font_name $size $font_path $latin_fallback_path $hebrew_path $arabic_path $viet_path \
      --additional-intervals 0x05D0,0x05EA "${ARABIC_INTERVALS[@]}" --force-autohint > $output_path
    echo "Generated $output_path"
  done
done

# The small UI face is Ubuntu Sans SemiBold too, so UI text stays in one family.
# At this size the stem of "1" sits across a pixel boundary and comes out 3 px
# wide next to the 2 px strokes of the other digits; a quarter-pixel nudge
# lands it on two pixels.
python fontconvert.py ubuntu_8_regular 8 \
  ../builtinFonts/source/Ubuntu/UbuntuSans-SemiBold.ttf \
  ../builtinFonts/source/NotoSans/NotoSans-SemiBold.ttf \
  ../builtinFonts/source/NotoSansHebrew/NotoSansHebrew-SemiBold.ttf \
  ../builtinFonts/source/NotoSansArabic/NotoSansArabic-SemiBold.ttf \
  ../builtinFonts/source/Ubuntu/Ubuntu-Vietnamese-Regular.ttf \
  --additional-intervals 0x05D0,0x05EA "${ARABIC_INTERVALS[@]}" \
  --glyph-x-nudge 0x31,16 --force-autohint > ../builtinFonts/ubuntu_8_regular.h

# 2-bit UI faces for boards with a UI scale above 1. Compressed 8, 10 and 12 pt
# faces are sources GfxRenderer scales at runtime (ScaledFont) for a scale with
# no native faces. The uncompressed 12, 15 and 18 pt faces are the 8, 10 and
# 12 pt UI sizes at 1.5x, drawn as they are on boards with that scale: UI text
# has no page prewarm, so compressed faces would decompress a group per glyph.
for spec in "8 Regular --compress" "10 Regular --compress" "10 Bold --compress" "12 Bold --compress" \
            "12 Regular" "15 Regular" "15 Bold" "18 Regular" "18 Bold"; do
  read -r size style compress <<< "$spec"
  font_name="ubuntu_${size}_$(echo $style | tr '[:upper:]' '[:lower:]')_2bit"
  python fontconvert.py $font_name $size \
    ../builtinFonts/source/Ubuntu/Ubuntu-${style}.ttf \
    ../builtinFonts/source/NotoSans/NotoSans-${style}.ttf \
    ../builtinFonts/source/NotoSansHebrew/NotoSansHebrew-${style}.ttf \
    ../builtinFonts/source/NotoSansArabic/NotoSansArabic-${style}.ttf \
    ../builtinFonts/source/Ubuntu/Ubuntu-Vietnamese-${style}.ttf \
    --2bit $compress --additional-intervals 0x05D0,0x05EA "${ARABIC_INTERVALS[@]}" > ../builtinFonts/${font_name}.h
  echo "Generated ../builtinFonts/${font_name}.h"
done

echo ""
echo "Running compression verification..."
python verify_compression.py ../builtinFonts/
