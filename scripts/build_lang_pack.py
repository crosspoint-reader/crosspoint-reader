#!/usr/bin/env python3
"""Build an SD language pack from a translation YAML.

The firmware can leave languages out of flash (`custom_i18n_builtin_langs`)
and read them from the SD card instead:

    /.crosspoint/lang/<CODE>.txt

A pack lists one translated string per line, in the StrId order of the firmware
it will run on. That order depends on the build (unused keys are stripped, and
device-specific keys come and go), so the pack is generated from the
`lib/I18n/I18nKeys.h` that the build produced, and carries a hash of that key
set. The firmware refuses a pack whose hash does not match, which turns a
mismatch into "no translation" instead of text under the wrong labels.

An empty line means "not translated" and reads as English. Escapes stay in the
YAML form (\\n, \\", \\\\) and are decoded on the device.

Usage:
    # after a build, so lib/I18n/I18nKeys.h exists
    python3 scripts/build_lang_pack.py lib/I18n/translations/zh-CN.yaml build/lang
"""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

ENTRY = re.compile(r'^(STR_[A-Z0-9_]+):\s*"(.*)"$')
ENUM_KEY = re.compile(r"^  (STR_[A-Z0-9_]+),$")


def read_entries(path: Path) -> dict[str, str]:
    entries: dict[str, str] = {}
    for raw in path.read_text(encoding="utf-8").splitlines():
        match = ENTRY.match(raw)
        if match:
            entries[match.group(1)] = match.group(2)
    return entries


def read_metadata(path: Path) -> dict[str, str]:
    metadata: dict[str, str] = {}
    for raw in path.read_text(encoding="utf-8").splitlines():
        if raw.startswith("_") and ":" in raw:
            key, value = raw.split(":", 1)
            metadata[key.strip()] = value.strip().strip('"')
    return metadata


def read_key_order(header: Path) -> list[str]:
    keys: list[str] = []
    for raw in header.read_text(encoding="utf-8").splitlines():
        match = ENUM_KEY.match(raw)
        if match:
            keys.append(match.group(1))
    return keys


def key_set_hash(keys: list[str]) -> int:
    value = 2166136261
    for key in keys:
        for byte in key.encode("ascii") + b"\0":
            value = ((value ^ byte) * 16777619) & 0xFFFFFFFF
    return value


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("translation", type=Path, help="translation YAML, e.g. lib/I18n/translations/zh-CN.yaml")
    parser.add_argument("output_dir", type=Path, help="directory to write <CODE>.txt into")
    parser.add_argument(
        "--keys",
        type=Path,
        default=None,
        help="I18nKeys.h from the build (default: lib/I18n/I18nKeys.h next to the translation)",
    )
    args = parser.parse_args()

    if not args.translation.is_file():
        sys.exit(f"missing translation: {args.translation}")

    header = args.keys or args.translation.parent.parent / "I18nKeys.h"
    if not header.is_file():
        sys.exit(f"missing {header}; build once so gen_i18n.py writes the key order")

    key_order = read_key_order(header)
    if not key_order:
        sys.exit(f"no StrId entries in {header}")

    values = read_entries(args.translation)
    metadata = read_metadata(args.translation)
    code = metadata.get("_language_code")
    if not code:
        sys.exit(f"{args.translation} has no _language_code")

    unknown = sorted(set(values) - set(key_order))
    if unknown:
        # Keys that this build does not carry (unused or device-specific) are
        # simply left out, the same way gen_i18n.py drops them.
        print(f"note: {len(unknown)} keys are not in this build and are skipped (first: {unknown[0]})")

    missing = [key for key in key_order if not values.get(key)]
    if missing:
        print(f"warning: {len(missing)} keys fall back to English (first: {missing[0]})")

    args.output_dir.mkdir(parents=True, exist_ok=True)
    out_path = args.output_dir / f"{code}.txt"
    with out_path.open("w", encoding="utf-8", newline="\n") as out:
        out.write(f"# i18n-key-set {len(key_order)} {key_set_hash(key_order):08x}\n")
        for key in key_order:
            out.write(values.get(key, ""))
            out.write("\n")

    print(f"{out_path}: {len(key_order)} keys, {out_path.stat().st_size} bytes")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
