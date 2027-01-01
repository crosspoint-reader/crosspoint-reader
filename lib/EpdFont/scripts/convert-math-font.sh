#!/bin/bash
# Builds math.cpfont, the optional SD-card font that MathML takes Greek, operators,
# arrows, script, fraktur and double-struck letters from. Copy the result to
# /.fonts/math.cpfont or /fonts/math.cpfont on the SD card.
# Usage: convert-math-font.sh [output file]
set -e

# A relative output path is the caller's, so resolve it before changing directory.
OUTPUT="${1:-math.cpfont}"
case "$OUTPUT" in
  /*) ;;
  *) OUTPUT="$PWD/$OUTPUT" ;;
esac

cd "$(dirname "$0")"

MATH_INTERVALS=(
  "(0x002B-0x002B)"     # plus
  "(0x003C-0x003E)"     # less than, equals, greater than
  "(0x00B1-0x00B1)"     # plus-minus
  "(0x00B7-0x00B7)"     # middle dot
  "(0x00D7-0x00D7)"     # multiplication sign
  "(0x00F7-0x00F7)"     # division sign
  "(0x0391-0x03F5)"     # Greek
  "(0x2016-0x2016)"     # double vertical line
  "(0x2020-0x2022)"     # dagger, double dagger, bullet
  "(0x2026-0x2026)"     # ellipsis
  "(0x2032-0x2034)"     # primes
  "(0x2100-0x214F)"     # letterlike symbols
  "(0x2190-0x21FF)"     # arrows
  "(0x2200-0x22FF)"     # mathematical operators
  "(0x2300-0x2300)"     # diameter sign
  "(0x2308-0x230B)"     # ceiling and floor
  "(0x25A0-0x25A1)"     # squares
  "(0x25AA-0x25AB)"
  "(0x25B3-0x25B3)"
  "(0x25CB-0x25CB)"
  "(0x25FB-0x25FC)"
  "(0x27C2-0x27C2)"     # perpendicular
  "(0x27E6-0x27EB)"     # white, angle and double angle brackets
  "(0x27F5-0x27FC)"     # long arrows
  "(0x2A00-0x2A06)"     # n-ary operators
  "(0x2A7D-0x2A7E)"     # slanted inequalities
  "(0x2AAF-0x2AB0)"     # precedes or equal, succeeds or equal
  "(0x1D49C-0x1D4CF)"   # script
  "(0x1D504-0x1D56B)"   # fraktur and double-struck
  "(0x1D6A8-0x1D71B)"   # bold and italic Greek
  "(0x1D7D8-0x1D7E1)"   # double-struck digits
)

python fontconvert_sdcard.py ../builtinFonts/source/STIXTwoMath/STIXTwoMath-Regular.otf \
  --size 18 --name math --no-shaping --intervals "$(IFS=,; echo "${MATH_INTERVALS[*]}")" -o "$OUTPUT"
echo "Generated $OUTPUT"
