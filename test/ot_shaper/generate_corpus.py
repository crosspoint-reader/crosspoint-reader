#!/usr/bin/env python3
"""Generate syllable test strings for compare_harfbuzz.py.

For each Indic script: every assigned character alone, every consonant with
every dependent sign, every two-consonant conjunct (with and without a
pre-base vowel sign), reph forms, joiner variants, three-consonant clusters,
and a seeded random sample of arbitrary character sequences (broken
clusters, stray marks, repeated signs).

For Thai, Lao, Myanmar and Khmer: every character alone, every consonant
with every sign and with pairs of signs, stacked consonants (Myanmar
stacker, Khmer coeng), each script's special cases (SARA AM after tone
marks, kinzi and medials, Coeng Ro and split vowels), and the same random
sample.

    python3 test/ot_shaper/generate_corpus.py <out dir>
"""

import random
import sys
import unicodedata
from pathlib import Path

SCRIPTS = ["devanagari", "bengali", "gurmukhi", "gujarati", "oriya", "tamil", "telugu", "kannada", "malayalam",
           "sinhala"]
ZWJ, ZWNJ = "‍", "‌"
VIRAMA = {"sinhala": "්"}


def block(i):
    first = 0x0900 + 0x80 * i
    return [chr(c) for c in range(first, first + 0x80) if unicodedata.category(chr(c)) != "Cn"]


# Thai, Lao, Myanmar and Khmer: their blocks and the sign that stacks the
# next consonant (None for Thai and Lao).
SEA_SCRIPTS = {
    "thai": ([(0x0E00, 0x0E7F)], None),
    "lao": ([(0x0E80, 0x0EFF)], None),
    "myanmar": ([(0x1000, 0x109F), (0xA9E0, 0xA9FF), (0xAA60, 0xAA7F)], "္"),
    "khmer": ([(0x1780, 0x17FF)], "្"),
}


def sea_lines(name, rng):
    blocks, stacker = SEA_SCRIPTS[name]
    chars = [chr(c) for a, b in blocks for c in range(a, b + 1) if unicodedata.category(chr(c)) != "Cn"]
    signs = [c for c in chars if unicodedata.category(c) in ("Mn", "Mc")]
    consonants = [c for c in chars if unicodedata.category(c) == "Lo" and "LETTER" in unicodedata.name(c, "")
                  and "VOWEL" not in unicodedata.name(c, "")]
    letters = [c for c in chars if unicodedata.category(c) == "Lo"]
    common = consonants[:12]
    lines = set(chars)
    lines.update(c + s for c in consonants for s in signs)
    lines.update(c + s for c in letters for s in signs)
    lines.update(c + s + t for c in common for s in signs for t in signs)
    if stacker:
        lines.update(a + stacker + b for a in consonants for b in consonants)
        lines.update(a + stacker + b + s for a in common for b in consonants for s in signs[:24])
        lines.update(a + stacker + b + stacker + c for a in common[:6] for b in common for c in consonants)
        lines.update(c + stacker for c in consonants)
        lines.update(a + ZWJ + stacker + b for a in common for b in common)
        lines.update(a + stacker + ZWNJ + b for a in common for b in common)
    if name in ("thai", "lao"):
        base = 0x0E00 if name == "thai" else 0x0E80
        am, tones = chr(base + 0x33), [chr(base + 0x48 + i) for i in range(4)]
        above = [chr(base + 0x31)] + [chr(base + 0x34 + i) for i in range(4)]
        below = [chr(base + 0x38 + i) for i in range(2)]
        leading = [chr(base + 0x40 + i) for i in range(5)]
        lines.update(c + t + am for c in consonants for t in tones)
        lines.update(c + a + t + am for c in common for a in above for t in tones)
        lines.update(c + b + t for c in consonants for b in below for t in tones)
        lines.update(c + a + t for c in consonants for a in above for t in tones)
        lines.update(l + c + t + chr(base + 0x32) for l in leading for c in common for t in tones)
        lines.update(c + am + t for c in common for t in tones)
    if name == "myanmar":
        kinzi = "င်္"
        medials = ["ျ", "ြ", "ွ", "ှ", "ၞ", "ၟ", "ၠ", "ႂ"]
        vowels = ["ေ", "ါ", "ာ", "ိ", "ီ", "ု", "ူ", "ဲ", "ံ"]
        lines.update(kinzi + c + s for c in consonants for s in [""] + signs[:20])
        lines.update(c + m + v for c in common for m in medials for v in vowels)
        lines.update(c + m + n + v for c in common for m in medials[:4] for n in medials[:4] for v in vowels[:4])
        lines.update(c + "ေ" + m + "ာ" + "်" for c in common for m in medials)
        lines.update(c + "ေ" + "ေ" for c in common)
    if name == "khmer":
        ro, split = "រ", ["ើ", "ឿ", "ៀ", "ោ", "ៅ"]
        lines.update(c + stacker + ro + s for c in consonants for s in [""] + signs)
        lines.update(c + stacker + ro + stacker + b for c in common for b in consonants)
        lines.update(c + stacker + b + stacker + ro for c in common for b in consonants)
        lines.update(c + stacker + b + v for c in common for b in common for v in split)
        lines.update(c + "៌" + s for c in common for s in signs)
        lines.update(c + ZWJ + "៌" for c in common)
    pool = chars + [ZWJ, ZWNJ, "◌"]
    for _ in range(4000):
        lines.add("".join(rng.choice(pool) for _ in range(rng.randint(2, 7))))
    return lines


def main():
    out = Path(sys.argv[1])
    out.mkdir(parents=True, exist_ok=True)
    rng = random.Random(1757)
    for name in SEA_SCRIPTS:
        lines = sea_lines(name, random.Random(f"{name}-1757"))
        (out / f"{name}.txt").write_text("\n".join(sorted(lines)) + "\n", encoding="utf-8")
        print(f"{name}: {len(lines)} strings")
    for i, name in enumerate(SCRIPTS):
        chars = block(i)
        consonants = [c for c in chars if unicodedata.category(c) == "Lo" and "LETTER" in unicodedata.name(c, "")
                      and not any(v in unicodedata.name(c) for v in (" A", " AA", " I", " II", " U", " UU", " E",
                                                                      " AI", " O", " AU", " VOCALIC"))]
        vowels = [c for c in chars if unicodedata.category(c) == "Lo" and c not in consonants]
        signs = [c for c in chars if unicodedata.category(c) in ("Mn", "Mc")]
        virama = VIRAMA.get(name) or next(c for c in signs if "VIRAMA" in unicodedata.name(c) or
                                          "SIGN HALANTA" in unicodedata.name(c) or "PULLI" in unicodedata.name(c))
        prebase = [c for c in signs if "VOWEL SIGN" in unicodedata.name(c)]
        ra = next((c for c in consonants if unicodedata.name(c).endswith("LETTER RA")), consonants[0])
        common = consonants[:12]

        lines = set(chars)
        lines.update(c + s for c in consonants for s in signs)
        lines.update(v + s for v in vowels for s in signs)
        lines.update(a + virama + b for a in consonants for b in consonants)
        lines.update(a + virama + b + s for a in common for b in consonants for s in prebase[:6])
        lines.update(ra + virama + c + s for c in consonants for s in [""] + signs)
        lines.update(ra + virama + ZWJ + c for c in consonants)
        lines.update(a + virama + ZWJ + b for a in common for b in consonants)
        lines.update(a + virama + ZWNJ + b for a in common for b in consonants)
        lines.update(a + ZWJ + virama + b for a in common for b in consonants)
        lines.update(a + virama + b + virama + c for a in common for b in common for c in consonants[:20])
        lines.update(ra + virama + a + virama + b + s for a in common for b in common for s in prebase[:3])
        lines.update(c + virama for c in consonants)
        lines.update(c + virama + ZWJ for c in consonants)
        lines.update(c + virama + ZWNJ for c in consonants)
        pool = chars + [ZWJ, ZWNJ, "◌", "।"]
        for _ in range(4000):
            lines.add("".join(rng.choice(pool) for _ in range(rng.randint(2, 7))))
        (out / f"{name}.txt").write_text("\n".join(sorted(lines)) + "\n", encoding="utf-8")
        print(f"{name}: {len(lines)} strings")


if __name__ == "__main__":
    main()
