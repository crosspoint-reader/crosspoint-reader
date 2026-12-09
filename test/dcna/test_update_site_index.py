import importlib.util
import json
import pathlib

_PATH = pathlib.Path(__file__).resolve().parents[2] / "scripts" / "dcna" / "update_site_index.py"
_spec = importlib.util.spec_from_file_location("update_site_index", _PATH)
usi = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(usi)


def test_newest_first_and_keep_five():
    idx = {"releases": [{"version": f"0.0.{i}"} for i in range(5, 0, -1)]}
    new, dropped = usi.update_index(idx, {"version": "0.1.0"})
    assert [r["version"] for r in new["releases"]][:2] == ["0.1.0", "0.0.5"]
    assert len(new["releases"]) == 5 and dropped == ["0.0.1"]


def test_republish_same_version_replaces_not_duplicates():
    new, dropped = usi.update_index({"releases": [{"version": "0.1.0", "notes": "a"}]}, {"version": "0.1.0", "notes": "b"})
    assert new["releases"] == [{"version": "0.1.0", "notes": "b"}]
    assert dropped == []


def test_empty_or_missing_index_starts_fresh():
    new, _ = usi.update_index({}, {"version": "0.1.0"})
    assert new == {"releases": [{"version": "0.1.0"}]}


def test_changelog_top_version_and_notes():
    text = "# Changelog\n\n## 0.2.0\n\n- Thước dòng\n- Lề\n\n## 0.1.0\n\nBản gốc.\n"
    assert usi.changelog_top(text) == ("0.2.0", "- Thước dòng\n- Lề")


def test_cli_removes_dropped_firmware_dirs(tmp_path):
    site = tmp_path / "site"
    for v in ["0.0.1", "0.0.2", "0.0.3", "0.0.4", "0.0.5"]:
        (site / "firmware" / v).mkdir(parents=True)
    (site / "firmware" / "index.json").write_text(json.dumps(
        {"releases": [{"version": v} for v in ["0.0.5", "0.0.4", "0.0.3", "0.0.2", "0.0.1"]]}))
    (site / "firmware" / "0.1.0").mkdir()
    usi.main(["--site-dir", str(site), "--entry-json", json.dumps({"version": "0.1.0"})])
    assert not (site / "firmware" / "0.0.1").exists()
    assert (site / "firmware" / "0.0.2").exists()
    saved = json.loads((site / "firmware" / "index.json").read_text())
    assert saved["releases"][0]["version"] == "0.1.0"


def test_skip_only_when_tag_exists_and_site_lists_version():
    listed = json.dumps({"releases": [{"version": "0.1.0"}]})
    assert usi.already_published(True, listed, "0.1.0") is True
    assert usi.already_published(True, json.dumps({"releases": []}), "0.1.0") is False  # site update failed last time
    assert usi.already_published(True, "", "0.1.0") is False  # no gh-pages yet
    assert usi.already_published(False, listed, "0.1.0") is False  # release step failed last time
