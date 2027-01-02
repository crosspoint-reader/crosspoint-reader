"""Check the offline exporter used by both reader build systems."""

import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
BUILDER = ROOT / "lib/EpdFont/scripts/freeink_type.py"


class FreeInkTypeExportTest(unittest.TestCase):
    def test_export_reuses_matching_files_and_repairs_changed_sources(self):
        with tempfile.TemporaryDirectory() as directory:
            run = [sys.executable, "-I", "-B", BUILDER, "build", directory]
            subprocess.run(run, check=True)
            library = Path(directory) / "FreeInkNeural"
            report = json.loads((library / "freeinktype.json").read_text())
            self.assertEqual(report["profile"], "regional")
            self.assertIn("HangulSerif.krp", report["assets"])
            self.assertIn("Menu.net", report["assets"])
            self.assertIn("Menu.gpos", report["assets"])
            header = library / "src/FreeInkNeuralData.inc"
            original = header.read_bytes()
            modified = header.stat().st_mtime_ns
            subprocess.run(run, check=True)
            self.assertEqual(header.stat().st_mtime_ns, modified)
            header.write_bytes(b"bad output")
            subprocess.run(run, check=True)
            self.assertEqual(header.read_bytes(), original)

    def test_missing_submodule_does_not_use_an_installed_package(self):
        with tempfile.TemporaryDirectory() as directory:
            builder = Path(directory) / BUILDER.relative_to(ROOT)
            builder.parent.mkdir(parents=True)
            builder.write_bytes(BUILDER.read_bytes())
            run = [sys.executable, "-B", builder, "build", directory]
            result = subprocess.run(run, capture_output=True, text=True)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("git submodule update", result.stderr)


if __name__ == "__main__":
    unittest.main()
