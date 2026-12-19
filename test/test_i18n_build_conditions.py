"""Strings used only inside #if blocks disabled for a build are left out of it."""
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
from gen_i18n import (
    BOARD_CONFIG_HEADER,
    eval_condition,
    find_used_string_keys,
    load_config_macros,
    parse_build_defines,
)


def evaluate(expr, values):
    """Evaluate with *values*; names missing from it are unknown."""
    return eval_condition(expr, values.get, lambda n: True if n in values else None)


class ConditionTest(unittest.TestCase):
    def test_known_values(self):
        self.assertEqual(evaluate("A && !B", {"A": 1, "B": 0})[0], True)
        self.assertEqual(evaluate("(A || B) && C == 2", {"A": 0, "B": 1, "C": 2})[0], True)
        self.assertEqual(evaluate("0x10 > 010", {})[0], True)
        self.assertEqual(evaluate("-1 < 1", {})[0], True)
        self.assertEqual(evaluate("2L == 2", {})[0], True)
        self.assertEqual(evaluate("defined(A) && defined B", {"A": 1, "B": 0})[0], True)

    def test_unknown_only_matters_when_it_decides(self):
        self.assertEqual(evaluate("A && U", {"A": 0})[0], False)
        self.assertEqual(evaluate("A || U", {"A": 1})[0], True)
        self.assertEqual(evaluate("A && U", {"A": 1}), (None, {"U"}))
        self.assertEqual(evaluate("!defined(U)", {}), (None, {"U"}))

    def test_unsupported_syntax_is_unknown(self):
        self.assertIsNone(evaluate("F(1)", {"F": 1})[0])
        self.assertIsNone(evaluate("A & B", {"A": 1, "B": 1})[0])
        self.assertIsNone(evaluate("A ? 1 : 0", {"A": 1})[0])
        self.assertIsNone(evaluate("-1 < 1u", {})[0])  # unsigned: false for the compiler
        self.assertIsNone(evaluate("0xFFFFFFFFFFFFFFFF > 0", {})[0])

    def test_signed_overflow_is_unknown(self):
        self.assertIsNone(evaluate("A + 1 > 0", {"A": 2**63 - 1})[0])
        self.assertIsNone(evaluate("A - 2 < 0", {"A": -(2**63) + 1})[0])
        self.assertIsNone(evaluate("-A > 0", {"A": -(2**63)})[0])

    def test_build_defines(self):
        self.assertEqual(
            parse_build_defines('-DA -DB=0 -D C=0x2 -DV=\\"1.0\\" -Os -Wno-Dx'),
            {"A": "1", "B": "0", "C": "0x2", "V": '"1.0"'},
        )

    def test_quoted_value_is_one_argument(self):
        self.assertEqual(parse_build_defines('-DA=1 \'-DNAME="x -DA=0"\''), {"A": "1", "NAME": '"x -DA=0"'})

    def test_undefine_wins_wherever_it_appears(self):
        self.assertEqual(parse_build_defines("-DA=1 -UA -UB -DB=2 -DC"), {"C": "1"})


class ConfigMacrosTest(unittest.TestCase):
    def load(self, files, seeds):
        with tempfile.TemporaryDirectory() as tmp:
            for name, text in files.items():
                (Path(tmp) / name).write_text(text)
            return load_config_macros(str(Path(tmp) / "Config.h"), seeds)

    CONFIG = (
        "#ifndef DEV_X\n#define DEV_X 0\n#endif\n"
        "#ifndef DEV_Y\n#define DEV_Y 0\n#endif\n"
        "#ifndef CAP_A\n#define CAP_A (DEV_X || \\\n  DEV_Y)\n#endif\n"
        "#if DEV_Y\n#include \"Extra.h\"\n#endif\n"
        "#define HELPER(x) (x)\n"
    )
    EXTRA = "#define CAP_B 1\n"

    def test_defaults_follow_the_selected_device(self):
        macros = self.load({"Config.h": self.CONFIG, "Extra.h": self.EXTRA}, {"DEV_X": "1"})
        self.assertEqual((macros["DEV_Y"], macros["CAP_A"]), (0, 1))
        self.assertNotIn("CAP_B", macros)
        self.assertIsNone(macros["HELPER"])

    def test_build_flag_overrides_default(self):
        macros = self.load({"Config.h": self.CONFIG, "Extra.h": self.EXTRA}, {"DEV_X": "1", "CAP_A": "0"})
        self.assertEqual(macros["CAP_A"], 0)

    def test_missing_header_is_an_error(self):
        with self.assertRaises(FileNotFoundError):
            load_config_macros("/nonexistent/Config.h", {})

    def test_quoted_include_is_followed(self):
        macros = self.load({"Config.h": self.CONFIG, "Extra.h": self.EXTRA}, {"DEV_Y": "1"})
        self.assertEqual(macros["CAP_B"], 1)

    def test_macro_body_needing_context_is_unknown(self):
        config = "#define OR_BODY 1 || 0\n#define WRAPPED (1 || 0)\n#define NEG -1\n"
        macros = self.load({"Config.h": config}, {})
        self.assertIsNone(macros["OR_BODY"])
        self.assertEqual((macros["WRAPPED"], macros["NEG"]), (1, -1))

    def test_header_without_guard_is_read_again(self):
        config = '#include "Part.h"\n#undef CAP_A\n#define AGAIN 1\n#include "Part.h"\n'
        part = "#ifdef AGAIN\n#define CAP_A 2\n#else\n#define CAP_A 1\n#endif\n"
        self.assertEqual(self.load({"Config.h": config, "Part.h": part}, {})["CAP_A"], 2)

    def test_pragma_once_header_is_read_once(self):
        config = '#include "Part.h"\n#undef CAP_A\n#include "Part.h"\n'
        part = "#pragma once\n#define CAP_A 1\n"
        self.assertNotIn("CAP_A", self.load({"Config.h": config, "Part.h": part}, {}))

    def test_integer_values_are_kept(self):
        macros = self.load({"Config.h": "#define LEVEL_COPY LEVEL\n"}, {"LEVEL": "2"})
        self.assertEqual((macros["LEVEL"], macros["LEVEL_COPY"]), (2, 2))
        self.assertEqual(evaluate("LEVEL >= 2", macros)[0], True)


class ScanTest(unittest.TestCase):
    def scan(self, text, macros):
        with tempfile.TemporaryDirectory() as tmp:
            (Path(tmp) / "a.cpp").write_text(text)
            return find_used_string_keys([tmp], macros)

    def test_disabled_block_is_dropped_but_still_referenced(self):
        text = "#if CAP_A\ntr(STR_A);\n#else\ntr(STR_NOT_A);\n#endif\ntr(STR_ALWAYS);\n"
        referenced, used, unresolved = self.scan(text, {"CAP_A": 0})
        self.assertEqual(referenced, {"STR_A", "STR_NOT_A", "STR_ALWAYS"})
        self.assertEqual(used, {"STR_NOT_A", "STR_ALWAYS"})
        self.assertEqual(unresolved, {})

    def test_elif_chain(self):
        text = "#if A\nSTR_1\n#elif B\nSTR_2\n#elif C\nSTR_3\n#else\nSTR_4\n#endif\n"
        self.assertEqual(self.scan(text, {"A": 0, "B": 1, "C": 1})[1], {"STR_2"})
        self.assertEqual(self.scan(text, {"A": 0, "B": 0, "C": 0})[1], {"STR_4"})

    def test_unknown_condition_keeps_and_reports(self):
        text = "#if UNKNOWN\nSTR_U\n#if CAP_A\nSTR_NESTED\n#endif\n#endif\n#if 0\nSTR_DEAD\n#endif\n"
        _, used, unresolved = self.scan(text, {"CAP_A": 0})
        self.assertEqual(used, {"STR_U"})
        self.assertEqual(unresolved, {"STR_U": {"UNKNOWN"}})

    def test_unknown_after_known_false_elif_keeps_names(self):
        text = "#if UNKNOWN\nSTR_1\n#elif 0\nSTR_2\n#else\nSTR_3\n#endif\n"
        _, used, unresolved = self.scan(text, {})
        self.assertEqual(used, {"STR_1", "STR_3"})
        self.assertEqual(unresolved["STR_3"], {"UNKNOWN"})

    def test_definite_use_is_not_reported(self):
        text = "#if UNKNOWN\nSTR_X\n#endif\nSTR_X\n"
        self.assertEqual(self.scan(text, {})[2], {})

    def test_key_in_macro_body_is_used(self):
        text = "#define LABEL tr(STR_X)\n#if CAP_A\n#define OTHER tr(STR_Y)\n#endif\n"
        self.assertEqual(self.scan(text, {"CAP_A": 0})[1], {"STR_X"})

    def test_include_guard_is_not_unknown(self):
        text = "#ifndef A_H\n#define A_H\nSTR_X\n#endif\n"
        self.assertEqual(self.scan(text, {})[1:], ({"STR_X"}, {}))

    def test_ifndef_default_is_not_a_guard(self):
        text = "#include <x.h>\n#ifndef CAP_A\n#define CAP_A 0\n#else\nSTR_X\n#endif\n"
        self.assertEqual(self.scan(text, {"CAP_A": 1})[1], {"STR_X"})

    def test_directives_in_block_comments_are_ignored(self):
        text = "/* old code:\n#if 0\n*/\nSTR_AFTER\n#if 0\nSTR_DEAD\n#endif\nauto p = \"/*\";\nSTR_LAST\n"
        self.assertEqual(self.scan(text, {})[1], {"STR_AFTER", "STR_LAST"})

    def test_backslash_continues_a_line_comment(self):
        text = "// old: \\\n#if 0\nSTR_LIVE\n// \\\nSTR_IN_COMMENT\n"
        self.assertEqual(self.scan(text, {})[1], {"STR_LIVE"})

    def test_raw_strings_hide_quotes_and_comments(self):
        text = 'auto a = R"x(" // )x"; tr(STR_SAME_LINE);\nauto b = R"(\n/*\n)";\nSTR_NEXT\n'
        self.assertEqual(self.scan(text, {})[1], {"STR_SAME_LINE", "STR_NEXT"})

    def test_local_redefinition_is_unknown(self):
        text = "#undef CAP_A\n#define CAP_A 1\n#if CAP_A\nSTR_X\n#endif\n"
        self.assertEqual(self.scan(text, {"CAP_A": 0})[1], {"STR_X"})

    def test_without_build_values_only_literal_conditions_resolve(self):
        text = "#if CAP_A\nSTR_A\n#endif\n#if 0\nSTR_DEAD\n#endif\n"
        self.assertEqual(self.scan(text, {})[1], {"STR_A"})


@unittest.skipUnless(shutil.which("c++"), "needs a host C++ compiler")
class SettingsListGuardTest(unittest.TestCase):
    """Load and save walk forEachBaseSetting, so the keys it compiles are the persisted ones."""

    TOUCH_KEYS = {"touchReaderControls", "pageTurnGesture", "previousPageGesture", "tapForReaderMenu"}

    def compiled(self, *devices):
        """Setting keys and whether the Home button entries are compiled for these devices."""
        seeds = {f"FREEINK_DEVICE_{device}": "1" for device in devices}
        macros = load_config_macros(str(ROOT / BOARD_CONFIG_HEADER), seeds)
        caps = [f"-D{name}={value}" for name, value in macros.items() if name.startswith("FREEINK_CAP_")]
        # Includes are dropped: only the #if guards matter, and every FREEINK_CAP_* comes from -D.
        source = "".join(
            re.sub(r"^\s*#\s*(include|pragma)\b.*$", "", (ROOT / name).read_text(), flags=re.M)
            for name in ("src/HomeButtonSettings.h", "src/SettingsList.cpp")
        )
        result = subprocess.run(
            ["c++", "-E", "-P", "-x", "c++", *caps, "-"], input=source, capture_output=True, text=True, check=True
        )
        return set(re.findall(r'"(\w+)"', result.stdout)), "home_button::KEYS[i]" in result.stdout

    def test_touch_builds_keep_touch_and_home_button_settings(self):
        buttons, buttons_home = self.compiled("X4", "X3")
        self.assertFalse(self.TOUCH_KEYS & buttons)
        self.assertFalse(buttons_home)
        self.assertNotIn("frontlightRestoreOnWake", buttons)
        for devices, frontlight in ((("X4PRO",), True), (("STICKY",), False)):
            keys, home = self.compiled(*devices)
            self.assertLessEqual(self.TOUCH_KEYS, keys, devices)
            self.assertTrue(home, devices)
            self.assertLessEqual(buttons, keys, devices)  # no button-board setting goes missing
            self.assertEqual("frontlightRestoreOnWake" in keys, frontlight, devices)


if __name__ == "__main__":
    unittest.main()
