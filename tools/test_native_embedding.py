"""The component carries the native worker's identity; the worker ships beside it (#179)."""
import hashlib
import struct
import tempfile
import unittest
from pathlib import Path
from native.embed_worker import embed, verify, source_inventory, render


class NativeEmbeddingTests(unittest.TestCase):
    def test_production_source_no_runtime_python(self):
        root = Path(__file__).resolve().parents[1]
        row = source_inventory(root)
        self.assertEqual(row["python_lines"], 0)
        self.assertEqual(row["python_files"], 0)
        self.assertEqual(row["embedding"], "worker-identity")
        self.assertFalse(row["worker_identity_verified"])

    def test_worker_identity_and_negative_cases(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            worker, header, dll = (root / name for name in ("worker.exe", "identity.inc", "component.dll"))
            data = bytearray(512)
            data[:2] = b"MZ"
            struct.pack_into("<I", data, 0x3C, 128)
            data[128:132] = b"PE\x00\x00"
            worker.write_bytes(data)
            embed(header, worker)
            # A snapshot build's identity (no commit); the source identity check has its own test below.
            (root / "doujinstyle_build_version.hpp").write_text(
                '#define DOUJIN_GIT_COMMIT ""\n#define DOUJIN_SOURCE_SHA256 ""\n', encoding="ascii")
            self.assertEqual(header.read_text(encoding="ascii"), render(data))
            self.assertIn("native_worker_sha256", header.read_text(encoding="ascii"))
            digest = hashlib.sha256(data).digest()
            dll.write_bytes(b"fixture-prefix" + digest + b"fixture-suffix")
            result = verify(header, worker, dll)
            self.assertTrue(result["worker_identity_verified"])
            self.assertEqual(result["worker_sha256"], digest.hex())
            self.assertEqual(result["worker_bytes"], len(data))
            # The worker ships beside the component, never inside it.
            dll.write_bytes(b"fixture-prefix" + digest + bytes(data) + b"fixture-suffix")
            with self.assertRaises(ValueError):
                verify(header, worker, dll)
            dll.write_bytes(b"fixture-prefix" + digest + b"native/search_worker.py")
            with self.assertRaises(ValueError):
                verify(header, worker, dll)
            dll.write_bytes(b"no identity")
            with self.assertRaises(ValueError):
                verify(header, worker, dll)
            dll.write_bytes(b"fixture-prefix" + digest)
            header.write_text("stale", encoding="ascii")
            with self.assertRaises(ValueError):
                verify(header, worker, dll)
            worker.write_bytes(b"not a PE")
            with self.assertRaises(ValueError):
                embed(header, worker)


class ComponentSourceIdentityTests(unittest.TestCase):
    def test_component_carries_its_source_identity(self):
        # The About text no longer shows the commit and source digest; the DLL must still carry both (the
        # reproducibility check looks for them in the binary).
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            worker, header, dll = (root / name for name in ("worker.exe", "identity.inc", "component.dll"))
            data = bytearray(512)
            data[:2] = b"MZ"
            struct.pack_into("<I", data, 0x3C, 128)
            data[128:132] = b"PE\x00\x00"
            worker.write_bytes(data)
            embed(header, worker)
            commit, source = "c" * 40, "d" * 64
            (root / "doujinstyle_build_version.hpp").write_text(
                f'#define DOUJIN_GIT_COMMIT "{commit}"\n#define DOUJIN_SOURCE_SHA256 "{source}"\n', encoding="ascii")
            digest = hashlib.sha256(data).digest()
            dll.write_bytes(b"prefix" + digest + commit.encode() + b"|" + source.encode())
            self.assertTrue(verify(header, worker, dll)["source_identity_verified"])
            for image in (b"prefix" + digest + commit.encode(), b"prefix" + digest + source.encode()):
                dll.write_bytes(image)
                with self.assertRaises(ValueError):
                    verify(header, worker, dll)


if __name__ == "__main__":
    unittest.main()
