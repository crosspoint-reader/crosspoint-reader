#!/usr/bin/env python3
"""Maintain firmware/index.json on the gh-pages flasher site, and read CHANGELOG versions."""

import argparse
import json
import re
import shutil
import sys
from pathlib import Path

KEEP = 5


def update_index(index: dict, entry: dict, keep: int = KEEP) -> tuple:
    old = [r for r in index.get("releases", []) if r.get("version") != entry["version"]]
    releases = [entry] + old
    dropped = [r["version"] for r in releases[keep:]]
    return {"releases": releases[:keep]}, dropped


def changelog_top(text: str) -> tuple:
    """Version and notes of the first '## X.Y.Z' section."""
    match = re.search(r"^## (\d+\.\d+\.\d+)[ \t]*\n(.*?)(?=^## |\Z)", text, re.M | re.S)
    if not match:
        sys.exit("CHANGELOG không có mục '## X.Y.Z'")
    return match.group(1), match.group(2).strip()


def main(argv=None) -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_mutually_exclusive_group(required=True)
    sub.add_argument("--site-dir", type=Path, help="update <site>/firmware/index.json")
    sub.add_argument("--changelog", type=Path, help="print 'version<TAB>notes-file' for the top entry")
    parser.add_argument("--entry-json", help="release entry to add (with --site-dir)")
    parser.add_argument("--notes-out", type=Path, help="where to write notes (with --changelog)")
    args = parser.parse_args(argv)

    if args.changelog:
        version, notes = changelog_top(args.changelog.read_text(encoding="utf-8"))
        if args.notes_out:
            args.notes_out.write_text(notes + "\n", encoding="utf-8")
        print(version)
        return

    fw_dir = args.site_dir / "firmware"
    index_path = fw_dir / "index.json"
    index = json.loads(index_path.read_text(encoding="utf-8")) if index_path.is_file() else {}
    new_index, dropped = update_index(index, json.loads(args.entry_json))
    for version in dropped:
        shutil.rmtree(fw_dir / version, ignore_errors=True)
    fw_dir.mkdir(parents=True, exist_ok=True)
    index_path.write_text(json.dumps(new_index, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
