#!/usr/bin/env python3
"""Check DCNA UI strings (STR_DCNA_*) for consistency between English and Vietnamese.

Rules: present in both files, no stray spaces, "..." not "…", no own On/Off labels,
short labels (<= 40 chars; keys ending in _MSG/_HINT/_HELP may be longer), and the
"Không dùng" terms of docs/dcna/THUAT-NGU.md are not used in Vietnamese.
Exit code 1 when a problem is found.
"""

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
PREFIX = "STR_DCNA_"
LABEL_MAX = 40
LONG_SUFFIXES = ("_MSG", "_HINT", "_HELP")
OWN_STATE_WORDS = {"bật", "tắt", "ok"}

_LINE = re.compile(r'^(STR_[A-Z0-9_]+):\s*"((?:[^"\\]|\\.)*)"\s*$')


def parse_strings(text: str) -> dict:
    out = {}
    for line in text.splitlines():
        m = _LINE.match(line)
        if m:
            out[m.group(1)] = m.group(2).replace('\\"', '"').replace("\\\\", "\\")
    return out


def parse_glossary(md: str) -> dict:
    """Map each forbidden Vietnamese term to the preferred one, from the glossary table."""
    forbidden = {}
    for line in md.splitlines():
        cells = [c.strip() for c in line.strip().strip("|").split("|")]
        if len(cells) < 3 or cells[0] in ("", "Dùng (VI)") or set(cells[0]) <= {"-", " "}:
            continue
        for bad in (t.strip() for t in cells[1].split(",")):
            if bad and bad != "—":
                forbidden[bad] = cells[0]
    return forbidden


def check(en: dict, vi: dict, forbidden: dict) -> list:
    problems = []
    for key in sorted(k for k in en if k.startswith(PREFIX) and k not in vi):
        problems.append(f"{key}: thiếu trong vietnamese.yaml")
    for key in sorted(k for k in vi if k.startswith(PREFIX) and k not in en):
        problems.append(f"{key}: thiếu trong english.yaml")
    for key in sorted(k for k in vi if k.startswith(PREFIX)):
        value = vi[key]
        if value != value.strip() or "  " in value:
            problems.append(f"{key}: có khoảng trắng thừa")
        if "…" in value:
            problems.append(f'{key}: dùng "..." thay cho "…" (theo các chuỗi có sẵn)')
        if value.strip().lower() in OWN_STATE_WORDS:
            problems.append(f"{key}: dùng STR_STATE_ON/STR_STATE_OFF/STR_CONFIRM có sẵn thay vì tạo chuỗi riêng")
        if len(value) > LABEL_MAX and not key.endswith(LONG_SUFFIXES):
            problems.append(f"{key}: dài {len(value)} ký tự (> {LABEL_MAX}); rút gọn hoặc đặt tên khóa _MSG/_HINT")
        for bad, good in forbidden.items():
            if re.search(rf"(?<![\w-]){re.escape(bad)}(?![\w-])", value):
                problems.append(f'{key}: dùng "{good}" thay cho "{bad}" (docs/dcna/THUAT-NGU.md)')
    return problems


def main() -> int:
    tr = ROOT / "lib" / "I18n" / "translations"
    en = parse_strings((tr / "english.yaml").read_text(encoding="utf-8"))
    vi = parse_strings((tr / "vietnamese.yaml").read_text(encoding="utf-8"))
    forbidden = parse_glossary((ROOT / "docs" / "dcna" / "THUAT-NGU.md").read_text(encoding="utf-8"))
    problems = check(en, vi, forbidden)
    for p in problems:
        print(p)
    count = sum(1 for k in vi if k.startswith(PREFIX))
    print(f"check_i18n: {count} chuỗi DCNA, {len(problems)} lỗi")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
