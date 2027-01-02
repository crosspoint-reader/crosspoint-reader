#!/usr/bin/env python3
"""Train one .inkpack style pack. Unspecified characters use the reader's shared model."""

import argparse
from pathlib import Path

from fontconvert_sdcard import resolve_intervals
from freeink_type import neural_pack


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    for name in neural_pack.STYLES:
        parser.add_argument("--" + name, required=name == "regular")
    parser.add_argument("--serif", action="store_true", help="use serif edges and Han strokes")
    parser.add_argument("--intervals", help="optional Latin, Greek or Cyrillic presets or hex ranges")
    args = parser.parse_args()
    if args.output.suffix != ".inkpack":
        parser.error("Choose an output file ending in .inkpack")
    intervals = resolve_intervals(args.intervals) if args.intervals else neural_pack.LATIN_BOOK
    try:
        neural_pack.write(args.output, vars(args), intervals, args.serif)
    except (ValueError, OSError) as exc:
        parser.error(str(exc))


if __name__ == "__main__":
    main()
