import importlib.util
import pathlib

_PATH = pathlib.Path(__file__).resolve().parents[2] / "scripts" / "dcna" / "check_i18n.py"
_spec = importlib.util.spec_from_file_location("check_i18n", _PATH)
ci = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(ci)

GLOSSARY_MD = """
# Thuật ngữ

| Dùng (VI) | Không dùng | EN |
|---|---|---|
| tệp | file | file |
| Wi-Fi | WiFi, Wifi, wifi | Wi-Fi |
| đồng bộ | đồng bộ hoá, sync | sync |
"""


def test_parse_yaml_lines():
    text = '_language_name: "Tiếng Việt"\nSTR_A: "Một"\n# comment\nSTR_B: "Hai \\"x\\""\n'
    assert ci.parse_strings(text) == {"STR_A": "Một", "STR_B": 'Hai "x"'}


def test_parse_glossary_table():
    forbidden = ci.parse_glossary(GLOSSARY_MD)
    assert forbidden["WiFi"] == "Wi-Fi"
    assert forbidden["sync"] == "đồng bộ"
    assert "tệp" not in forbidden


def test_clean_dcna_strings_pass():
    en = {"STR_DCNA_LIGHTS": "Lights", "STR_OTHER": "x"}
    vi = {"STR_DCNA_LIGHTS": "Đèn", "STR_OTHER": "y"}
    assert ci.check(en, vi, ci.parse_glossary(GLOSSARY_MD)) == []


def test_missing_translation_is_reported():
    problems = ci.check({"STR_DCNA_A": "A"}, {}, {})
    assert any("STR_DCNA_A" in p and "vietnamese" in p for p in problems)
    problems = ci.check({}, {"STR_DCNA_B": "B"}, {})
    assert any("STR_DCNA_B" in p and "english" in p for p in problems)


def test_style_rules():
    g = ci.parse_glossary(GLOSSARY_MD)
    vi = {
        "STR_DCNA_SPACES": " Lề ",
        "STR_DCNA_ELLIPSIS": "Đang tải…",
        "STR_DCNA_ONOFF": "Bật",
        "STR_DCNA_TERM": "Kết nối WiFi",
        "STR_DCNA_LONG": "x" * 41,
        "STR_DCNA_LONG_MSG": "x" * 41,
    }
    en = {k: "ok" for k in vi}
    problems = "\n".join(ci.check(en, vi, g))
    assert "STR_DCNA_SPACES" in problems
    assert "STR_DCNA_ELLIPSIS" in problems and "..." in problems
    assert "STR_DCNA_ONOFF" in problems and "STR_STATE_ON" in problems
    assert "STR_DCNA_TERM" in problems and "Wi-Fi" in problems
    assert "STR_DCNA_LONG:" in problems
    assert "STR_DCNA_LONG_MSG" not in problems  # messages may be longer


def test_glossary_matches_whole_words_only():
    g = ci.parse_glossary(GLOSSARY_MD)
    assert ci.check({"STR_DCNA_X": "x"}, {"STR_DCNA_X": "Profile"}, g) == []  # "file" inside a word is fine
