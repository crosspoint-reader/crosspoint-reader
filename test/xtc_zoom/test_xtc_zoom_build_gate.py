"""The zoom feature is compiled only into X3/X4 firmware profiles."""

import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


class ZoomBuildGateTest(unittest.TestCase):
    def preprocess_production_header(self, header, flags):
        with tempfile.TemporaryDirectory(prefix="xtc-zoom-gate-") as directory:
            stub_root = Path(directory)
            for name in [
                "ArduinoJson.h",
                "BlePageTurner.h",
                "BoardConfig.h",
                "Epub/ReaderRenderSpec.h",
                "PersistableStore.h",
                "SdCardFontRegistry.h",
                "VectorFontSupport.h",
                "util/HomeButtonInput.h",
                "util/PowerButtonInput.h",
                "activities/UiListActivity.h",
            ]:
                stub = stub_root / name
                stub.parent.mkdir(parents=True, exist_ok=True)
                stub.write_text("")
            result = subprocess.run(
                [
                    "c++",
                    "-E",
                    "-P",
                    "-x",
                    "c++",
                    f"-I{stub_root}",
                    f"-I{ROOT / 'src'}",
                    *flags,
                    "-",
                ],
                input=f'#include "{header}"\n',
                text=True,
                capture_output=True,
                check=True,
            )
            return result.stdout

    def test_device_flags_select_zoom(self):
        for flags, expected in [
            ([], "0"),
            (["-DFREEINK_DEVICE_X3=1"], "1"),
            (["-DFREEINK_DEVICE_X4=1"], "1"),
            (["-DFREEINK_DEVICE_X3=0", "-DFREEINK_DEVICE_X4=0"], "0"),
            (["-DFREEINK_DEVICE_X4PRO=1"], "0"),
        ]:
            with self.subTest(flags=flags):
                result = subprocess.run(
                    ["c++", "-E", "-P", "-x", "c++", f"-I{ROOT / 'src'}", *flags, "-"],
                    input='#include "XtcZoomBuild.h"\nXTC_ZOOM_SUPPORTED\n',
                    text=True,
                    capture_output=True,
                    check=True,
                )
                self.assertEqual(result.stdout.strip(), expected)

    def test_production_menu_and_preference_are_gated(self):
        for flags, expected in [
            (["-DFREEINK_DEVICE_X3=1"], True),
            (["-DFREEINK_DEVICE_X4=1"], True),
            (["-DFREEINK_DEVICE_X4PRO=1"], False),
        ]:
            with self.subTest(flags=flags):
                menu = self.preprocess_production_header(
                    "activities/reader/XtcReaderMenuActivity.h", flags
                )
                settings = self.preprocess_production_header("CrossPointSettings.h", flags)
                self.assertEqual("class XtcReaderMenuActivity" in menu, expected)
                self.assertEqual("xtcLongConfirmAction" in settings, expected)


if __name__ == "__main__":
    unittest.main()
