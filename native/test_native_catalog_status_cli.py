"""The Index status report comes from the worker, so the component DLL needs no SQLite.

Owner-approved size step (2026-12-04): the DLL's only SQLite user is the Index status dialog
(doujin::catalog_status, about 1 MB of every DLL); the worker already carries SQLite and the
catalog code. The worker's --catalog-status mode prints the same report lines.
"""
from contextlib import closing
import os
from pathlib import Path
import subprocess
import tempfile
import unittest
from native.reference_publisher import ReferencePublisher

NATIVE = os.getenv("DOUJINSTYLE_TEST_PUBLISHER")


@unittest.skipUnless(NATIVE, "Compiled native helper is required")
class NativeCatalogStatusCLI(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.db = self.root / "catalog.sqlite"
        with closing(ReferencePublisher(executable=NATIVE)) as worker:
            worker.request(self.db, "initialize", wal=True, legacy=[])

    def status(self, *args):
        return subprocess.run([NATIVE, "--catalog-status", *args], capture_output=True, timeout=15, check=False)

    def test_report_lines(self):
        result = self.status("--cache", str(self.db))
        self.assertEqual(result.returncode, 0, result.stderr)
        lines = result.stdout.decode("utf-8").splitlines()
        self.assertTrue(any(line.startswith("Archive layouts") for line in lines), lines)

    def test_missing_catalog_fails_without_creating_it(self):
        missing = self.root / "missing.sqlite"
        result = self.status("--cache", str(missing))
        self.assertNotEqual(result.returncode, 0)
        self.assertFalse(missing.exists())

    def test_arguments_fail_closed(self):
        for args in ((), ("--cache",), ("--cache", "relative.sqlite"),
                     ("--cache", str(self.db), "--extra", "canary")):
            with self.subTest(args=args):
                result = self.status(*args)
                self.assertNotEqual(result.returncode, 0)
                self.assertNotIn(b"canary", result.stdout + result.stderr)

    # The search window's tag suggestions are the DLL's other SQLite user (doujin::catalog_tags):
    # the worker prints them one per line, with the same fail-closed arguments.
    def tags(self, *args):
        return subprocess.run([NATIVE, "--catalog-tags", *args], capture_output=True, timeout=15, check=False)

    def test_tags(self):
        result = self.tags("--cache", str(self.db))
        self.assertEqual(result.returncode, 0, result.stderr)
        result.stdout.decode("utf-8")
        missing = self.root / "missing.sqlite"
        self.assertNotEqual(self.tags("--cache", str(missing)).returncode, 0)
        self.assertFalse(missing.exists())
        for args in ((), ("--cache", "relative.sqlite"), ("--cache", str(self.db), "--extra", "canary")):
            with self.subTest(args=args):
                result = self.tags(*args)
                self.assertNotEqual(result.returncode, 0)
                self.assertNotIn(b"canary", result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
