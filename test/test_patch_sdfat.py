import hashlib
import importlib.util
from pathlib import Path
import tempfile
import unittest
from unittest import mock

REPO_ROOT = Path(__file__).resolve().parents[1]
SCRIPT = REPO_ROOT / "scripts" / "patch_sdfat.py"
SPEC = importlib.util.spec_from_file_location("patch_sdfat", SCRIPT)
PATCH = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(PATCH)


def sha256(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


class PatchSdFatTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.project = Path(self.temp.name)
        self.addCleanup(self.temp.cleanup)

    def _build_synthetic_fixture(self):
        patch_dir = self.project / "scripts" / "sdfat_patches"
        patch_dir.mkdir(parents=True)
        dep = self.project / ".pio" / "libdeps" / "test" / "SdFat"
        (dep / "src").mkdir(parents=True)
        (dep / "library.properties").write_text("name=SdFat\nversion=2.3.1\n", encoding="utf-8")

        a0 = b"int a = 0;\n"
        a1 = b"int a = 1;\n"
        b0 = b"int b = 0;\nint c = 0;\n"
        b1 = b"int b = 1;\nint c = 0;\n"
        b2 = b"int b = 1;\nint c = 2;\n"

        (dep / "src" / "a.cpp").write_bytes(a0)
        (dep / "src" / "b.h").write_bytes(b0)

        (patch_dir / "01-a.patch").write_bytes(
            b"--- a/src/a.cpp\n+++ b/src/a.cpp\n@@ -1 +1 @@\n-int a = 0;\n+int a = 1;\n"
        )
        (patch_dir / "02-b-first.patch").write_bytes(
            b"--- a/src/b.h\n+++ b/src/b.h\n@@ -1,2 +1,2 @@\n-int b = 0;\n+int b = 1;\n int c = 0;\n"
        )
        (patch_dir / "03-b-second.patch").write_bytes(
            b"--- a/src/b.h\n+++ b/src/b.h\n@@ -1,2 +1,2 @@\n int b = 1;\n-int c = 0;\n+int c = 2;\n"
        )

        patches = (
            ("01-a.patch", "src/a.cpp", sha256(a0), sha256(a1)),
            ("02-b-first.patch", "src/b.h", sha256(b0), sha256(b1)),
            ("03-b-second.patch", "src/b.h", sha256(b1), sha256(b2)),
        )
        return dep, patches, {"a0": a0, "a1": a1, "b0": b0, "b1": b1, "b2": b2}

    def test_repo_patch_manifest_and_files(self):
        grouped = PATCH._group_patches(PATCH.PATCHES)
        self.assertIn("src/FatLib/FatPartition.h", grouped)
        self.assertGreaterEqual(len(grouped["src/FatLib/FatPartition.h"]), 2)
        self.assertIn("src/FatLib/FatPartition.cpp", grouped)

        patch_dir = REPO_ROOT / "scripts" / "sdfat_patches"
        for name, relative, before, after in PATCH.PATCHES:
            path = patch_dir / name
            self.assertTrue(path.is_file(), f"Missing patch file: {name}")
            self.assertEqual(len(before), 64)
            self.assertEqual(len(after), 64)
            self.assertNotEqual(before, after)
            text = PATCH.lf_bytes(path).decode("utf-8")
            self.assertIn(f"--- a/{relative}\n", text)
            self.assertIn(f"+++ b/{relative}\n", text)

        # Ensure patch 4 preserves patch 3's FAT-before-data sync order and invokes
        # advisory syncFsInfo() before syncDevice() in both cacheSync() branches.
        p4 = PATCH.lf_bytes(
            patch_dir / "0004-fat32-fsinfo-and-recent-free-cache-header.patch"
        ).decode("utf-8")
        separate_branch = (
            "+    if (!m_fatCache.sync() || !m_cache.sync()) {\n"
            "+      return false;\n"
            "+    }\n"
            "+    syncFsInfo();\n"
            "+    return syncDevice();\n"
        )
        shared_branch = (
            "+  bool cacheSync() {\n"
            "+    if (!m_cache.sync()) {\n"
            "+      return false;\n"
            "+    }\n"
            "+    syncFsInfo();\n"
            "+    return syncDevice();\n"
            "+  }\n"
        )
        else_marker = "#else   // USE_SEPARATE_FAT_CACHE"
        self.assertIn(separate_branch, p4)
        self.assertIn(shared_branch, p4)
        self.assertLess(p4.index(separate_branch), p4.index(else_marker))
        self.assertGreater(p4.index(shared_branch), p4.index(else_marker))

    def test_multi_patch_chain_idempotence_and_progressive_upgrade(self):
        dep, patches, data = self._build_synthetic_fixture()
        with mock.patch.object(PATCH, "PATCHES", patches):
            # 1. Fresh upstream -> applies full chains.
            PATCH.apply_patches(self.project, dep)
            self.assertEqual((dep / "src" / "a.cpp").read_bytes(), data["a1"])
            self.assertEqual((dep / "src" / "b.h").read_bytes(), data["b2"])

            # 2. Idempotent re-run leaves timestamps untouched.
            targets = [dep / "src" / "a.cpp", dep / "src" / "b.h"]
            mtimes = [p.stat().st_mtime_ns for p in targets]
            PATCH.apply_patches(self.project, dep)
            self.assertEqual(mtimes, [p.stat().st_mtime_ns for p in targets])

            # 3. Progressive upgrade from intermediate state (e.g. post-0003, pre-0004).
            (dep / "src" / "b.h").write_bytes(data["b1"])
            PATCH.apply_patches(self.project, dep)
            self.assertEqual((dep / "src" / "b.h").read_bytes(), data["b2"])

    def test_crlf_sources_and_patches(self):
        dep, patches, data = self._build_synthetic_fixture()
        patch_dir = self.project / "scripts" / "sdfat_patches"
        (dep / "src" / "a.cpp").write_bytes(data["a0"].replace(b"\n", b"\r\n"))
        (dep / "src" / "b.h").write_bytes(data["b0"].replace(b"\n", b"\r\n"))
        (patch_dir / "02-b-first.patch").write_bytes(
            (patch_dir / "02-b-first.patch").read_bytes().replace(b"\n", b"\r\n")
        )
        with mock.patch.object(PATCH, "PATCHES", patches):
            PATCH.apply_patches(self.project, dep)
            self.assertEqual((dep / "src" / "a.cpp").read_bytes(), data["a1"])
            self.assertEqual((dep / "src" / "b.h").read_bytes(), data["b2"])

            # Already-patched CRLF file is accepted without rewriting.
            crlf_b2 = data["b2"].replace(b"\n", b"\r\n")
            (dep / "src" / "b.h").write_bytes(crlf_b2)
            PATCH.apply_patches(self.project, dep)
            self.assertEqual((dep / "src" / "b.h").read_bytes(), crlf_b2)

    def test_atomic_failure_and_safety_checks(self):
        dep, patches, data = self._build_synthetic_fixture()
        with mock.patch.object(PATCH, "PATCHES", patches):
            # Tampered later file must fail before modifying earlier files.
            (dep / "src" / "b.h").write_bytes(b"corrupt\n")
            with self.assertRaises(RuntimeError):
                PATCH.apply_patches(self.project, dep)
            self.assertEqual((dep / "src" / "a.cpp").read_bytes(), data["a0"])

            # Wrong SdFat version is rejected.
            (dep / "src" / "b.h").write_bytes(data["b0"])
            (dep / "library.properties").write_text("name=SdFat\nversion=2.4.0\n", encoding="utf-8")
            with self.assertRaises(RuntimeError):
                PATCH.apply_patches(self.project, dep)

            # Dependency outside .pio/libdeps is rejected.
            outside = self.project / "SdFat"
            outside.mkdir()
            with self.assertRaises(RuntimeError):
                PATCH.apply_patches(self.project, outside)

        # SDK-only PlatformIO pass is skipped without querying lib builders.
        class SdkPass(dict):
            def GetLibBuilders(self):
                raise AssertionError("SDK-only pass must not resolve app dependencies")

        PATCH.patch_selected_dependency(SdkPass(ARDUINO_LIB_COMPILE_FLAG="Build"))


if __name__ == "__main__":
    unittest.main()
