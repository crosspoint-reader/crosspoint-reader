"""Run with python3 test/test_gpos_kerning.py (requires fontTools)."""

from io import BytesIO
from pathlib import Path
import sys

from fontTools.feaLib.builder import addOpenTypeFeaturesFromString
from fontTools.fontBuilder import FontBuilder

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "lib/EpdFont/scripts"))
from fontconvert_sdcard import extract_kerning_fonttools

font = FontBuilder(1024)
cmap = {ord(c): c for c in "AVWY"}
font.setupGlyphOrder([".notdef", *cmap.values()])
font.setupCharacterMap(cmap)
addOpenTypeFeaturesFromString(font.font, """
    feature kern {
        lookup First {
            pos A V -40;
            pos A W 0;
            pos [A] [V W Y] -20;
            subtable;
            pos [A] [A] -60;
        } First;
        lookup Second { pos A V -4; } Second;
    } kern;
""")
data = BytesIO()
font.save(data)
# At 64 ppem one design unit is one 4.4 fixed-point unit.
pairs = extract_kerning_fonttools(data, cmap, 64)
assert {chr(a) + chr(b): v for (a, b), v in pairs.items()} == {"AV": -44, "AY": -20}
