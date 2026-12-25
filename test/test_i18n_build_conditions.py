"""Strings used only inside #if blocks disabled for a build are left out of it."""
from pathlib import Path
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
from gen_i18n import (
    BOARD_CONFIG_HEADER,
    MAYBE,
    NO,
    YES,
    eval_condition,
    find_used_string_keys,
    load_config_macros,
    parse_build_defines,
)


class ConditionTest(unittest.TestCase):
    def check(self, expr, expected):
        self.assertEqual(eval_condition(expr, {"ON": YES, "OFF": NO}, MAYBE), expected, expr)

    def test_supported_conditions(self):
        self.check("ON && !OFF", YES)
        self.check("(OFF || ON) && !(ON && OFF)", YES)
        self.check("OFF || ON && OFF", NO)
        self.check("defined(ON) && defined OFF", YES)
        self.check("0", NO)

    def test_anything_else_is_maybe(self):
        for expr in ("UNKNOWN", "!defined(UNKNOWN)", "ON == 1", "ON + OFF", "F(1)", "ON ? 1 : 0", "2", "ON &&", "(ON", ""):
            self.check(expr, MAYBE)


class ConfigMacrosTest(unittest.TestCase):
    CONFIG = (
        "#ifndef DEV_X\n#define DEV_X 0\n#endif\n"
        "#ifndef DEV_Y\n#define DEV_Y 0\n#endif\n"
        "#ifndef CAP_A\n#define CAP_A (DEV_X || \\\n  DEV_Y)  // comment\n#endif\n"
        "#if DEV_Y\n#define CAP_B 1\n#else\n#define CAP_B 0\n#endif\n"
        "#define HELPER(x) (x)\n"
    )

    def load(self, flags):
        with tempfile.TemporaryDirectory() as tmp:
            header = Path(tmp) / "Config.h"
            header.write_text(self.CONFIG)
            return load_config_macros(str(header), flags)

    def test_defaults_follow_the_selected_device(self):
        self.assertEqual(self.load("-DDEV_X=1"), {"DEV_X": YES, "DEV_Y": NO, "CAP_A": YES, "CAP_B": NO})

    def test_build_flag_overrides_default(self):
        self.assertEqual(self.load("-DDEV_X=1 -DCAP_A=0")["CAP_A"], NO)

    def test_relative_includes_are_read_in_place(self):
        with tempfile.TemporaryDirectory() as tmp:
            (Path(tmp) / "boards").mkdir()
            (Path(tmp) / "boards/X.h").write_text(
                '#include "../Config.h"\n#ifndef DEV_X\n#define DEV_X 0\n#endif\n#if DEV_X\n#define BOARD_A 1\n#endif\n'
            )
            header = Path(tmp) / "Config.h"
            header.write_text(
                '#include <Missing.h>\n#include "boards/X.h"\n#ifndef BOARD_A\n#define BOARD_A 0\n#endif\n#define CAP_A BOARD_A\n'
            )
            self.assertEqual(load_config_macros(str(header), "-DDEV_X=1")["CAP_A"], YES)
            self.assertEqual(load_config_macros(str(header), ""), {"DEV_X": NO, "BOARD_A": NO, "CAP_A": NO})

    def test_build_defines(self):
        self.assertEqual(
            parse_build_defines('-DA -DB=0 -D C=2 -DV=\\"1.0\\" -Os -DGONE=1 -UGONE -U ALSO -DALSO'),
            {"A": "1", "B": "0", "C": "2", "V": '"1.0"'},
        )


class ScanTest(unittest.TestCase):
    def scan(self, text, macros):
        with tempfile.TemporaryDirectory() as tmp:
            (Path(tmp) / "a.cpp").write_text(text)
            return find_used_string_keys([tmp], macros)

    def test_disabled_key_is_referenced_but_not_used(self):
        text = "#if CAP\nSTR_A\n#else\nSTR_NOT_A\n#endif\nSTR_ALWAYS\n"
        referenced, used = self.scan(text, {"CAP": NO})
        self.assertEqual(referenced, {"STR_A", "STR_NOT_A", "STR_ALWAYS"})
        self.assertEqual(used, {"STR_NOT_A", "STR_ALWAYS"})

    def test_elif_chain(self):
        text = "#if A\nSTR_1\n#elif B\nSTR_2\n#elif C\nSTR_3\n#else\nSTR_4\n#endif\n"
        self.assertEqual(self.scan(text, {"A": NO, "B": YES, "C": YES})[1], {"STR_2"})
        self.assertEqual(self.scan(text, {"A": NO, "B": NO, "C": NO})[1], {"STR_4"})
        self.assertEqual(self.scan(text, {"B": YES, "C": YES})[1], {"STR_1", "STR_2"})

    def test_unknown_condition_keeps_keys(self):
        text = "#ifndef A_H\n#define A_H\nSTR_U\n#if CAP\nSTR_NESTED\n#endif\n#endif\n#if 0\nSTR_DEAD\n#endif\n"
        self.assertEqual(self.scan(text, {"CAP": NO})[1], {"STR_U"})
        self.assertEqual(self.scan(text, {})[1], {"STR_U", "STR_NESTED"})

    def test_comments_and_literals(self):
        text = '/*\n#if 0\n*/\nauto p = "/* //"; STR_A\n// \\\n#if 0\nSTR_B\n'
        self.assertEqual(self.scan(text, {})[1], {"STR_A", "STR_B"})


class FirmwareSourcesTest(unittest.TestCase):
    def test_touch_strings_follow_the_board(self):
        for flags, expected in (("-DFREEINK_DEVICE_X4=1 -DFREEINK_DEVICE_X3=1", False), ("-DFREEINK_DEVICE_X4PRO=1", True)):
            macros = load_config_macros(str(ROOT / BOARD_CONFIG_HEADER), flags)
            self.assertIn(macros["FREEINK_CAP_TOUCH"], (NO, YES))
            _, used = find_used_string_keys([str(ROOT / "src"), str(ROOT / "lib")], macros)
            self.assertEqual("STR_HOME_BUTTON_TAP" in used, expected, flags)
            self.assertIn("STR_READER_MENU", used, flags)


if __name__ == "__main__":
    unittest.main()
