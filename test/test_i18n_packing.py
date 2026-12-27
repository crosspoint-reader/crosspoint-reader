"""Packed translations must read back as the text in the YAML files."""
import ast
from pathlib import Path
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
from gen_i18n import generate_strings_cpp, load_translations, pack_strings


def compiled_blobs(cpp):
    """The bytes a compiler makes of each STRINGS_*_DATA array."""
    blobs = {}
    for part in cpp.split("const char STRINGS_")[1:]:
        code, body = part.split("_DATA[] =", 1)
        literals = body[: body.index("\n;")].strip().splitlines()
        blobs[code] = b"".join(ast.literal_eval("b" + line.strip()) for line in literals)
    return blobs


class PackingTest(unittest.TestCase):
    def check(self, rows):
        packed = pack_strings(rows)
        with tempfile.TemporaryDirectory() as folder:
            output = Path(folder) / "strings.cpp"
            generate_strings_cpp(list(rows), list(rows), packed, str(output))
            blobs = compiled_blobs(output.read_text(encoding="utf-8"))
        for code, texts in rows.items():
            offsets = packed[code][1]
            self.assertEqual(len(offsets), len(texts))
            for text, offset in zip(texts, offsets):
                blob = blobs["EN" if offset & 0x8000 else code]
                start = offset & 0x7FFF
                self.assertEqual(blob[start : blob.index(b"\0", start)].decode("utf-8"), text)

    def test_escapes_do_not_move_shared_endings(self):
        self.check({"EN": ["n", "a\\n", "b\nc", "c", 'say "é1"', '"'], "DE": ["n", "ä\\", "\\", "", "x\n", "c"]})

    def test_all_translations(self):
        codes, _, _, keys, translations, _ = load_translations(str(ROOT / "lib/I18n/translations"))
        self.check({code: [translations[k][i] for k in keys] for i, code in enumerate(codes)})


if __name__ == "__main__":
    unittest.main()
