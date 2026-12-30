"""The UI direction of each language comes from the script of its native name."""
from pathlib import Path
import sys
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
from gen_i18n import is_rtl_name, load_translations


class LanguageDirectionTest(unittest.TestCase):
    def test_first_letter_decides(self):
        for name, expected in (("English", False), ("\u05d0\u05d1", True), ("(\u0627)", True), ("1 A\u05d0", False), ("", False)):
            self.assertEqual(is_rtl_name(name), expected, ascii(name))

    def test_shipped_languages(self):
        codes, names = load_translations(str(ROOT / "lib/I18n/translations"))[:2]
        self.assertEqual({c for c, n in zip(codes, names) if is_rtl_name(n)}, {"AR", "FA", "HE"})


if __name__ == "__main__":
    unittest.main()
