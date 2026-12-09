import importlib.util
import pathlib

import pytest

_PATH = pathlib.Path(__file__).resolve().parents[2] / "scripts" / "dcna" / "dcna_version.py"
_spec = importlib.util.spec_from_file_location("dcna_version", _PATH)
dcna_version = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(dcna_version)


def test_version_string_uses_env_value():
    assert dcna_version.version_string("2.1.0", {"DCNA_VERSION": "0.1.0"}) == "2.1.0-dcna.0.1.0"


def test_version_string_falls_back_when_unset_or_blank():
    assert dcna_version.version_string("2.1.0", {}) == "2.1.0-dcna.0.0.0-dev"
    assert dcna_version.version_string("2.1.0", {"DCNA_VERSION": " "}) == "2.1.0-dcna.0.0.0-dev"


def test_version_string_rejects_unsafe_value():
    with pytest.raises(ValueError):
        dcna_version.version_string("2.1.0", {"DCNA_VERSION": '1.0"; evil'})


def test_replace_define_drops_every_old_form_and_adds_one():
    defines = [
        "FOO",
        ("CROSSPOINT_VERSION", '\\"2.1.0-metalio_eink4_plus\\"'),
        'CROSSPOINT_VERSION=\\"x\\"',
        ("BAR", "1"),
    ]
    out = dcna_version.replace_version_define(defines, "2.1.0-dcna.0.1.0")
    assert out[:2] == ["FOO", ("BAR", "1")]
    assert out[2] == ("CROSSPOINT_VERSION", '\\"2.1.0-dcna.0.1.0\\"')
    assert len(out) == 3
