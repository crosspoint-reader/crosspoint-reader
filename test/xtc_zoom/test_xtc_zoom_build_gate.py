"""The zoom feature is compiled only into X3/X4 firmware profiles."""

import subprocess
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


class ZoomBuildGateTest(unittest.TestCase):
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


if __name__ == "__main__":
    unittest.main()
