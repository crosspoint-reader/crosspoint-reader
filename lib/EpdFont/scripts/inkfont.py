#!/usr/bin/env python3
"""Writes an .inkfont: outlines of up to four styles in one file, drawn by the reader at any size.

  inkfont.py Libron.inkfont --regular Libron-Regular.ttf [--bold ...] [--italic ...] [--bolditalic ...] --intervals latin-ext
  inkfont.py Hindi.inkfont --regular NotoSansDevanagari-Regular.ttf --fallback-regular NotoSans-Regular.ttf --intervals devanagari,latin-ext

Name it like its folder: /.fonts/Libron/Libron.inkfont
The intervals are those of fontconvert_sdcard.py. An Indic script is stored with every joined form
and the tables that shape it. A variable font can be given as FILE@wght=700.
"""
import argparse, struct, sys
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "freeink-sdk/libs/font/FreeInkType/tools"))
sys.path.insert(0, str(Path(__file__).resolve().parent))
import inktype_font  # noqa: E402
import shaping_blob  # noqa: E402
from cpfont_version import INKFONT_VERSION  # noqa: E402
from fontconvert_sdcard import resolve_intervals  # noqa: E402

MAGIC = b"INKFONT" + bytes([INKFONT_VERSION])
LIMIT = shaping_blob.FLASH_SLOT_BYTES
STYLES = ("regular", "bold", "italic", "bolditalic")
HEADER = 8 + 12 + 12 * 4 + 8 * 4 + 4 * 4


def convert(path, fallback, characters, scripts):
    """(index, records, shaping tables, left out) of one style."""
    extra, layout = None, b""
    scripts = [s for s in scripts if shaping_blob.font_supports_script(path, s)]
    if scripts:
        _, layout, count = shaping_blob.build(path, scripts)
        names = shaping_blob._subset(path, scripts).getGlyphOrder()
        assert len(names) == count
        extra = {shaping_blob.GLYPH_TOKEN_BASE + i: name for i, name in enumerate(names)}
    index, records, refused = inktype_font.card_face(path, characters, fallback, extra_glyphs=extra)
    return index, records, layout, refused


def write(output, fonts, fallbacks, intervals, shaping=True, say=lambda text: print(text, file=sys.stderr)):
    """fonts and fallbacks are {style: path}, intervals as resolve_intervals() returns them."""
    characters = [c for a, b in intervals for c in range(a, b + 1)]
    scripts = shaping_blob.scripts_in_intervals(intervals) if shaping else []
    chosen = [s for s in STYLES if s in fonts]
    with ProcessPoolExecutor() as pool:
        jobs = [pool.submit(convert, str(fonts[s]), fallbacks.get(s) and str(fallbacks[s]), characters, scripts) for s in chosen]
        done = dict(zip(chosen, (j.result() for j in jobs)))
    align = lambda data: data + bytes(-len(data) % 8)
    index, faces = b"", b""
    for s in STYLES:
        part = done[s][0] if s in done else b""
        faces += struct.pack("<2I", len(index), len(part))
        index += part
    if len(index) > LIMIT:
        raise SystemExit(f"{output}: the index takes {len(index)} bytes, the limit is {LIMIT}. Choose fewer characters or styles")
    entry = lambda at, data: struct.pack("<3I", at, len(data), shaping_blob.fnv1a32(data) | 1) if data else bytes(12)
    body = bytes(-HEADER % 8)
    where = lambda: HEADER + len(body)
    index_entry = entry(where(), index)
    body += align(index)
    tables = glyphs = b""
    for s in STYLES:
        layout = done[s][2] if s in done else b""
        if len(layout) > LIMIT:
            say(f"{s}: shaping tables take {len(layout)} bytes. Boards without PSRAM hold {LIMIT} and may not shape this font")
        tables += entry(where(), layout)
        body += align(layout)
    for s in STYLES:
        glyphs += struct.pack("<I", where() if s in done else 0)
        if s not in done:
            continue
        body += align(done[s][1])
        for c, why in done[s][3].items():
            say(f"{s}: left out U+{c:04X}: {why}")
        say(f"{s}: index {len(done[s][0])}, glyphs {len(done[s][1])}, shaping {len(done[s][2])} bytes")
    data = MAGIC + index_entry + tables + faces + glyphs + body
    Path(output).write_bytes(data)
    say(f"{output}: {len(data)} bytes")


def main():
    cli = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    cli.add_argument("output", type=Path)
    for s in STYLES:
        cli.add_argument("--" + s, required=s == "regular")
        cli.add_argument("--fallback-" + s, help=argparse.SUPPRESS if s != "regular" else "font for characters the style lacks (also -bold, -italic, -bolditalic)")
    cli.add_argument("--intervals", default="latin-ext", help="comma-separated presets and (0xA-0xB) ranges, as for fontconvert_sdcard.py")
    cli.add_argument("--no-shaping", action="store_true", help="leave out the shaping tables of Indic scripts")
    args = vars(cli.parse_args())
    write(args["output"], {s: args[s] for s in STYLES if args[s]}, {s: args["fallback_" + s] for s in STYLES if args["fallback_" + s]},
          resolve_intervals(args["intervals"]), not args["no_shaping"])


if __name__ == "__main__":
    main()
