#!/usr/bin/env python3
"""Collect the M4P build output into a web-flasher bundle with manifest.json."""

import argparse
import datetime
import hashlib
import json
import re
import sys
from pathlib import Path

CHIP = "ESP32-S31"
CHIP_ID = 32
FLASH_SIZE = 16 * 1024 * 1024
APP_MAX = 0x640000  # app0/app1 slot size in partitions.csv

FULL = [("bootloader.bin", 0x2000), ("partitions.bin", 0x8000), ("boot_app0.bin", 0xE000), ("firmware.bin", 0x10000)]
UPDATE = [("boot_app0.bin", 0xE000), ("firmware.bin", 0x10000)]


def _check_image(path: Path, label: str) -> None:
    head = path.read_bytes()[:16]
    if len(head) < 16 or head[0] != 0xE9:
        sys.exit(f"{label} không phải ảnh ESP hợp lệ: {path}")
    chip_id = int.from_bytes(head[12:14], "little")
    if chip_id != CHIP_ID:
        sys.exit(f"{label} build cho chip id {chip_id}, không phải {CHIP} ({CHIP_ID})")


def build_bundle(build_dir: Path, boot_app0: Path, version: str, out_dir: Path) -> dict:
    if not re.fullmatch(r"\d+\.\d+\.\d+", version):
        sys.exit(f"Version phải dạng X.Y.Z, nhận được: {version!r}")
    sources = {
        "bootloader.bin": Path(build_dir) / "bootloader.bin",
        "partitions.bin": Path(build_dir) / "partitions.bin",
        "boot_app0.bin": Path(boot_app0),
        "firmware.bin": Path(build_dir) / "firmware.bin",
    }
    for name, src in sources.items():
        if not src.is_file():
            sys.exit(f"Thiếu file {name}: {src}")
    _check_image(sources["bootloader.bin"], "bootloader.bin")
    _check_image(sources["firmware.bin"], "firmware.bin")
    app_size = sources["firmware.bin"].stat().st_size
    if app_size > APP_MAX:
        sys.exit(f"firmware.bin dài {app_size} byte, vượt 0x640000 ({APP_MAX}) của phân vùng app")

    out_dir = Path(out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    info = {}
    for name, src in sources.items():
        data = src.read_bytes()
        (out_dir / name).write_bytes(data)
        info[name] = {"size": len(data), "sha256": hashlib.sha256(data).hexdigest()}

    def entries(layout):
        return [{"file": name, "offset": offset, **info[name]} for name, offset in layout]

    manifest = {
        "version": version,
        "chip": CHIP,
        "chipId": CHIP_ID,
        "flashSize": FLASH_SIZE,
        "builtAt": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
        "full": entries(FULL),
        "update": entries(UPDATE),
    }
    (out_dir / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    return manifest


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", required=True, type=Path)
    parser.add_argument("--boot-app0", required=True, type=Path)
    parser.add_argument("--version", required=True)
    parser.add_argument("--out", required=True, type=Path)
    args = parser.parse_args()
    manifest = build_bundle(args.build_dir, args.boot_app0, args.version, args.out)
    print(json.dumps(manifest, indent=2))


if __name__ == "__main__":
    main()
