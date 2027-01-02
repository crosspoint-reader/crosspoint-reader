#!/usr/bin/env python3
"""Generate a fonts.json manifest from a directory of .cpfont or .inkpack files.

Scans the input directory (flat or nested by family) for font files, reads
their binary headers to extract style metadata, and produces a JSON manifest
suitable for device-initiated font downloads.

Usage:
    python3 scripts/generate-font-manifest.py \
        --input lib/EpdFont/scripts/output \
        --base-url "https://example.com/fonts/" \
        --output dist/fonts.json

Neural catalogs use <FamilyName>.inkpack. Bitmap catalogs use
<FamilyName>_<size>.cpfont.
"""

from __future__ import annotations

import argparse
import json
import os
import struct
import sys
import zlib
from pathlib import Path

# Import canonical version constants from the shared file in lib/EpdFont/scripts/.
sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "lib" / "EpdFont" / "scripts"))
from cpfont_version import CPFONT_VERSION, FONTS_MANIFEST_VERSION, INKPACK_VERSION

# --- .cpfont binary format constants ---
# Global header: 8s magic, H version, H flags, B styleCount, 19x reserved
GLOBAL_HEADER_FORMAT = "<8sHHB19x"
GLOBAL_HEADER_SIZE = struct.calcsize(GLOBAL_HEADER_FORMAT)  # 32 bytes

# Style TOC entry: B styleId, 3x pad, I intervalCount, I glyphCount, ...
# We only need the first byte (styleId) from each 32-byte entry.
STYLE_TOC_ENTRY_SIZE = 32
STYLE_TOC_ENTRY_FORMAT = "<B31x"

CPFONT_MAGIC = b"CPFONT\x00\x00"

STYLE_NAMES = {0: "regular", 1: "bold", 2: "italic", 3: "bolditalic"}

# Family descriptions and browser groups can be loaded from sd-fonts.yaml via
# --descriptions-from. Missing metadata keeps the existing flat-list fallback.
FAMILY_DESCRIPTIONS: dict[str, str] = {}
FAMILY_SCRIPTS: dict[str, list[str]] = {}
SCRIPT_GROUPS: list[tuple[str, str]] = []


def load_catalog_from_yaml(
    yaml_path: Path,
) -> tuple[dict[str, str], dict[str, list[str]], list[tuple[str, str]]]:
    """Load and validate download-catalog metadata from sd-fonts.yaml."""
    try:
        import yaml
    except ImportError:
        print("WARNING: pyyaml not installed, cannot load family metadata from YAML", file=sys.stderr)
        return {}, {}, []

    with open(yaml_path) as f:
        config = yaml.safe_load(f) or {}

    groups = []
    known_tags = set()
    for group in config.get("scriptGroups", []):
        tag = group.get("tag")
        label = group.get("label")
        if not isinstance(tag, str) or not tag or not isinstance(label, str) or not label:
            raise ValueError("sd-fonts.yaml: scriptGroups entries require non-empty tag and label strings")
        if tag in known_tags:
            raise ValueError(f"sd-fonts.yaml: duplicate script group tag '{tag}'")
        known_tags.add(tag)
        groups.append((tag, label))

    families = config.get("families", [])
    descriptions = {f["name"]: f["description"] for f in families if "description" in f}
    family_scripts = {}
    for family in families:
        scripts = family.get("scripts", [])
        if not isinstance(scripts, list) or not all(isinstance(tag, str) for tag in scripts):
            raise ValueError(f"sd-fonts.yaml: family '{family['name']}' scripts must be a list of tags")
        if len(scripts) != len(set(scripts)):
            raise ValueError(f"sd-fonts.yaml: family '{family['name']}' has duplicate script tags")
        unknown_tags = set(scripts) - known_tags
        if unknown_tags:
            raise ValueError(
                f"sd-fonts.yaml: family '{family['name']}' references unknown script groups: "
                f"{', '.join(sorted(unknown_tags))}"
            )
        family_scripts[family["name"]] = scripts

    return descriptions, family_scripts, groups


def read_cpfont_styles(filepath: Path) -> list[str]:
    """Read style names from a .cpfont file's binary header."""
    with open(filepath, "rb") as f:
        header_data = f.read(GLOBAL_HEADER_SIZE)
        if len(header_data) < GLOBAL_HEADER_SIZE:
            print(f"  WARNING: {filepath.name} too small, skipping", file=sys.stderr)
            return []

        magic, version, _flags, style_count = struct.unpack(
            GLOBAL_HEADER_FORMAT, header_data
        )

        if magic != CPFONT_MAGIC:
            print(
                f"  WARNING: {filepath.name} bad magic {magic!r}, skipping",
                file=sys.stderr,
            )
            return []

        if version != CPFONT_VERSION:
            print(
                f"  WARNING: {filepath.name} version {version} != {CPFONT_VERSION}, skipping",
                file=sys.stderr,
            )
            return []

        styles = []
        for _ in range(style_count):
            toc_data = f.read(STYLE_TOC_ENTRY_SIZE)
            if len(toc_data) < STYLE_TOC_ENTRY_SIZE:
                break
            (style_id,) = struct.unpack(STYLE_TOC_ENTRY_FORMAT, toc_data)
            name = STYLE_NAMES.get(style_id, f"unknown({style_id})")
            styles.append(name)

        return styles


def parse_filename(filename: str) -> tuple[str, str] | None:
    """Parse '<FamilyName>_<size>.cpfont' into (family, size_str).

    Returns None if the filename doesn't match the expected pattern.
    """
    if not filename.endswith(".cpfont"):
        return None
    stem = filename[: -len(".cpfont")]
    parts = stem.rsplit("_", 1)
    if len(parts) != 2:
        return None
    family, size_str = parts
    if not size_str.isdigit():
        return None
    return family, size_str


def read_inkpack_styles(filepath: Path) -> list[str]:
    """Validate the bounded pack and its checksum using the pinned FreeInkType writer."""
    from freeink_type import neural_pack

    if INKPACK_VERSION != neural_pack.MAGIC[-1]:
        raise ValueError("FreeInkType and reader disagree on pack version")
    with filepath.open("rb") as f:
        data = f.read(neural_pack.LIMIT + 1)
    try:
        return neural_pack.read_header(data)
    except ValueError as exc:
        raise ValueError(f"{filepath.name}: {exc}") from exc


def compute_crc32(filepath: Path) -> int:
    """Compute CRC32 of a file, matching esp_rom_crc32_le(0xFFFFFFFF, ...) ^ 0xFFFFFFFF."""
    crc = 0
    with open(filepath, "rb") as f:
        for chunk in iter(lambda: f.read(65536), b""):
            crc = zlib.crc32(chunk, crc)
    return crc & 0xFFFFFFFF


def scan_font_files(input_dir: Path, font_format: str) -> dict[str, list[Path]]:
    """Collect just the requested format, even after incremental builds."""
    families: dict[str, list[Path]] = {}

    for path in sorted(input_dir.rglob(f"*.{font_format}")):
        if not path.is_file():
            continue
        if font_format == "inkpack":
            families[path.stem] = [path]
            continue
        parsed = parse_filename(path.name)
        if parsed is None:
            print(f"  WARNING: skipping {path.name} (unexpected filename format)", file=sys.stderr)
            continue
        family_name = parsed[0]
        families.setdefault(family_name, []).append(path)

    return families


def build_manifest(
    families: dict[str, list[Path]], base_url: str
) -> dict:
    """Build the manifest dict from discovered font families."""
    manifest_families = []
    used_script_tags: set[str] = set()

    for family_name in sorted(families.keys()):
        files = families[family_name]

        # Read styles from the first file (all files in a family have the
        # same styles since they're generated from the same source fonts).
        read_styles = read_inkpack_styles if files[0].suffix == ".inkpack" else read_cpfont_styles
        styles = read_styles(files[0])

        # Get description
        description = FAMILY_DESCRIPTIONS.get(family_name)
        if description is None:
            print(
                f"  WARNING: no description for family '{family_name}', "
                f"consider adding one to sd-fonts.yaml (--descriptions-from)",
                file=sys.stderr,
            )
            description = family_name

        scripts = FAMILY_SCRIPTS.get(family_name, [])
        if files[0].suffix == ".inkpack" and "latin" in scripts:
            # Catalog packs style Latin. The shared model covers the rest.
            scripts = ["latin"]
            description = description.partition(" (")[0]
        used_script_tags.update(scripts)

        file_entries = []
        for filepath in sorted(files, key=lambda p: p.name):
            file_entries.append(
                {
                    "name": filepath.name,
                    "size": filepath.stat().st_size,
                    "crc32": compute_crc32(filepath),
                }
            )

        manifest_families.append(
            {
                "name": family_name,
                "description": description,
                "styles": styles,
                "scripts": scripts,
                "files": file_entries,
            }
        )

    # Top-level script-group display metadata (tag + English label), emitted in
    # catalog order and limited to groups actually used by ≥1 family. The device
    # is fully data-driven from this — it holds no hardcoded script list.
    script_groups = [
        {"tag": tag, "label": label}
        for tag, label in SCRIPT_GROUPS
        if tag in used_script_tags
    ]

    return {
        "version": FONTS_MANIFEST_VERSION,
        "baseUrl": base_url,
        "scriptGroups": script_groups,
        "families": manifest_families,
    }


def main():
    parser = argparse.ArgumentParser(
        description="Generate fonts.json from .inkpack or .cpfont families"
    )
    parser.add_argument("--format", choices=("inkpack", "cpfont"), default="inkpack",
                        help="File type for this catalog (default: inkpack)")
    parser.add_argument(
        "--input",
        required=True,
        help="Directory containing font files (flat or nested by family)",
    )
    parser.add_argument(
        "--base-url",
        required=True,
        help="URL prefix for font downloads (device concatenates baseUrl + filename)",
    )
    parser.add_argument(
        "--output",
        required=True,
        help="Output path for fonts.json",
    )
    parser.add_argument(
        "--descriptions-from",
        default=None,
        help="Path to sd-fonts.yaml to load family descriptions (default: use family name)",
    )
    args = parser.parse_args()

    input_dir = Path(args.input)
    if not input_dir.is_dir():
        print(f"ERROR: {input_dir} is not a directory", file=sys.stderr)
        sys.exit(1)

    # Ensure base URL ends with /
    base_url = args.base_url
    if not base_url.endswith("/"):
        base_url += "/"

    # Load catalog metadata from YAML config if provided
    global FAMILY_DESCRIPTIONS, FAMILY_SCRIPTS, SCRIPT_GROUPS
    if args.descriptions_from:
        desc_path = Path(args.descriptions_from)
        if desc_path.exists():
            FAMILY_DESCRIPTIONS, FAMILY_SCRIPTS, SCRIPT_GROUPS = load_catalog_from_yaml(desc_path)
            print(
                f"Loaded {len(FAMILY_DESCRIPTIONS)} descriptions, "
                f"{len(FAMILY_SCRIPTS)} script memberships from {desc_path}"
            )
        else:
            print(f"WARNING: {desc_path} not found, using family names as descriptions", file=sys.stderr)

    print(f"Scanning {input_dir} for font files...")
    families = scan_font_files(input_dir, args.format)

    if not families:
        print("ERROR: no font files found", file=sys.stderr)
        sys.exit(1)

    print(f"Found {len(families)} font families:")
    for name, files in sorted(families.items()):
        print(f"  {name}: {len(files)} files")

    manifest = build_manifest(families, base_url)

    output_path = Path(args.output)
    output_path.parent.mkdir(parents=True, exist_ok=True)
    with open(output_path, "w") as f:
        json.dump(manifest, f, indent=2)
        f.write("\n")

    print(f"Wrote {output_path}")


if __name__ == "__main__":
    main()
