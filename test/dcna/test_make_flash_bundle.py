import hashlib
import importlib.util
import json
import pathlib

import pytest

_PATH = pathlib.Path(__file__).resolve().parents[2] / "scripts" / "dcna" / "make_flash_bundle.py"
_spec = importlib.util.spec_from_file_location("make_flash_bundle", _PATH)
mfb = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(mfb)


def _image(chip_id, size):
    data = bytearray(size)
    data[0] = 0xE9
    data[12:14] = chip_id.to_bytes(2, "little")
    return bytes(data)


@pytest.fixture
def build(tmp_path):
    build_dir = tmp_path / "build"
    build_dir.mkdir()
    (build_dir / "bootloader.bin").write_bytes(_image(32, 400))
    (build_dir / "partitions.bin").write_bytes(b"\xaa\x50" + bytes(3070))
    fw = _image(32, 1000)
    (build_dir / "firmware.bin").write_bytes(fw)
    boot_app0 = tmp_path / "boot_app0.bin"
    boot_app0.write_bytes(b"\xff" * 8192)
    return build_dir, boot_app0, fw, tmp_path / "out"


def test_manifest_offsets_and_hashes(build):
    build_dir, boot_app0, fw, out = build
    m = mfb.build_bundle(build_dir, boot_app0, "0.1.0", out)
    assert [e["offset"] for e in m["full"]] == [0x2000, 0x8000, 0xE000, 0x10000]
    assert [e["file"] for e in m["update"]] == ["boot_app0.bin", "firmware.bin"]
    assert m["full"][3]["sha256"] == hashlib.sha256(fw).hexdigest()
    assert m["full"][3]["size"] == 1000
    assert m["chip"] == "ESP32-S31" and m["chipId"] == 32 and m["flashSize"] == 16 * 1024 * 1024
    assert json.loads((out / "manifest.json").read_text()) == m
    assert sorted(p.name for p in out.iterdir()) == [
        "boot_app0.bin", "bootloader.bin", "firmware.bin", "manifest.json", "partitions.bin"]


def test_rejects_oversized_app(build):
    build_dir, boot_app0, _, out = build
    (build_dir / "firmware.bin").write_bytes(_image(32, 0x640001))
    with pytest.raises(SystemExit, match="vượt 0x640000"):
        mfb.build_bundle(build_dir, boot_app0, "0.1.0", out)


def test_rejects_wrong_chip_bootloader(build):
    build_dir, boot_app0, _, out = build
    (build_dir / "bootloader.bin").write_bytes(_image(9, 400))
    with pytest.raises(SystemExit, match="ESP32-S31"):
        mfb.build_bundle(build_dir, boot_app0, "0.1.0", out)


def test_rejects_bad_version(build):
    build_dir, boot_app0, _, out = build
    with pytest.raises(SystemExit):
        mfb.build_bundle(build_dir, boot_app0, "v0.1", out)
