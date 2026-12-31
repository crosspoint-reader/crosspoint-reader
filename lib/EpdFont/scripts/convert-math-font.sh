#!/bin/bash
# Builds the math symbol font that MathML draws the glyphs a reader font lacks from.
set -e

cd "$(dirname "$0")"

MATH_INTERVALS=(
  --additional-intervals 0x002B,0x002B    # plus
  --additional-intervals 0x003C,0x003E    # less than, equals, greater than
  --additional-intervals 0x00B1,0x00B1    # plus-minus
  --additional-intervals 0x00B7,0x00B7    # middle dot
  --additional-intervals 0x00D7,0x00D7    # multiplication sign
  --additional-intervals 0x00F7,0x00F7    # division sign
  --additional-intervals 0x0391,0x03F5    # Greek
  --additional-intervals 0x2016,0x2016    # double vertical line
  --additional-intervals 0x2020,0x2022    # dagger, double dagger, bullet
  --additional-intervals 0x2026,0x2026    # ellipsis
  --additional-intervals 0x2032,0x2034    # primes
  --additional-intervals 0x2100,0x214F    # letterlike symbols
  --additional-intervals 0x2190,0x21FF    # arrows
  --additional-intervals 0x2200,0x22FF    # mathematical operators
  --additional-intervals 0x2300,0x2300    # diameter sign
  --additional-intervals 0x2308,0x230B    # ceiling and floor
  --additional-intervals 0x25A0,0x25A1    # squares
  --additional-intervals 0x25AA,0x25AB
  --additional-intervals 0x25B3,0x25B3
  --additional-intervals 0x25CB,0x25CB
  --additional-intervals 0x25FB,0x25FC
  --additional-intervals 0x27C2,0x27C2    # perpendicular
  --additional-intervals 0x27E6,0x27EB    # white, angle and double angle brackets
  --additional-intervals 0x27F5,0x27FC    # long arrows
  --additional-intervals 0x2A00,0x2A06    # n-ary operators
  --additional-intervals 0x2A7D,0x2A7E    # slanted inequalities
  --additional-intervals 0x2AAF,0x2AB0    # precedes or equal, succeeds or equal
  --additional-intervals 0x1D49C,0x1D4CF  # script
  --additional-intervals 0x1D504,0x1D56B  # fraktur and double-struck
  --additional-intervals 0x1D6A8,0x1D71B  # bold and italic Greek
  --additional-intervals 0x1D7D8,0x1D7E1  # double-struck digits
)

python fontconvert.py stixmath_18_regular 18 ../builtinFonts/source/STIXTwoMath/STIXTwoMath-Regular.otf \
  --2bit --compress --zopfli --group-max-bytes 12288 --only-intervals "${MATH_INTERVALS[@]}" > ../builtinFonts/stixmath_18_regular.h
echo "Generated ../builtinFonts/stixmath_18_regular.h"
