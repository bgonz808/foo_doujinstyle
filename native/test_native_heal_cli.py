"""Playback heals the reference library through the worker.

Owner direction (2026-12-04): the catalog is the source of truth and each .djt its projection;
playback is the heal signal. A seek map measured while a CUE image plays is recorded in the
catalog (--heal-seek-map), and the release's references are republished from it, so each track
carries its own bitrate and any later regeneration reaches the same conclusion. Only references
whose text changed are announced (\\x19<release>\\t<file>) for foobar2000 to reload.
"""
from contextlib import closing
import json
import os
from pathlib import Path
import sqlite3
import struct
import subprocess
import tempfile
import unittest
import zlib
from native.reference_publisher import ReferencePublisher

NATIVE = os.getenv("DOUJINSTYLE_TEST_PUBLISHER")
SHARE = "https://www.mediafire.com/file/abc/Album.zip/file"
MEMBER = "a/Disc.flac"
CRC = 0x1234ABCD
SIZE = 8234 + 2125000 + 1000000
START1, START2, START3 = (0, 0, 4096), (107 * 4096, 625000, 4096), (215 * 4096, 2125000, 4096)


def seek_map(points, rate=44100, total=1323000, audio_offset=8234, padding=(42, 8192)):
    """The component's saved map (flac::encode_seek_map): bound to its stream, CRC-protected."""
    body = b"DJSK" + bytes([1]) + struct.pack(">IQQQIH", rate, total, audio_offset, padding[0], padding[1],
                                              len(points))
    for sample, offset, frame in points:
        body += struct.pack(">QQH", sample, offset, frame)
    return body + struct.pack(">I", zlib.crc32(body))


ARCHIVE = {
    "format": "zip",
    "inventory": [
        {"path": "a/disc.cue", "suffix": ".cue", "kind": "metadata"},
        {"path": MEMBER, "suffix": ".flac", "kind": "audio_candidate", "zip_method": 0,
         "uncompressed_bytes": SIZE, "compressed_bytes": SIZE, "crc32": "1234abcd", "zip_header_offset": 0},
    ],
    "audio_probes": {MEMBER: {"metadata": {"sample_rate_hz": 44100, "channels": 2, "bits_per_sample": 16,
                                           "codec": "FLAC", "duration_seconds": 30.0,
                                           "file_average_bitrate_bps": 900000}}},
    "cue_sheets": {"a/disc.cue": {"status": "parsed", "files": [{"member": MEMBER, "tracks": [
        {"number": 1, "start": 0, "end": 750}, {"number": 2, "start": 750, "end": 1500},
        {"number": 3, "start": 1500}]}]}},
}


@unittest.skipUnless(NATIVE, "Compiled native helper is required")
class NativeHealCLI(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.db = self.root / "catalog.sqlite"
        self.out = self.root / "references"
        self.out.mkdir()
        with closing(ReferencePublisher(executable=NATIVE)) as worker:
            worker.request(self.db, "initialize", wal=True, legacy=[])
        with closing(sqlite3.connect(self.db)) as db, db:
            db.execute("INSERT INTO releases(id,listing,seen) VALUES(5,?,1)",
                       (json.dumps({"id": 5, "url": "https://doujinstyle.com/?p=page&type=1&id=5", "title": "Album", "album": "Album"}),))
            db.execute("INSERT INTO copies(id,destination,share_url,host,offer,archive) VALUES(1,'d',?,?,'{}',?)",
                       (SHARE, "mediafire.com", json.dumps(ARCHIVE)))
            db.execute("INSERT INTO release_copies VALUES(5,1,'doujinstyle',1,1,1)")
        self.map = self.root / "map.bin"

    def url(self):
        """The reference URL exactly as a published .djt carries it (what playback reports)."""
        with closing(ReferencePublisher(executable=NATIVE)) as worker:
            worker.request(self.db, "publish_release", id=5, output=str(self.root / "probe"), root="")
        text = next((self.root / "probe").rglob("*.djt")).read_text(encoding="utf-8")
        return next(line[4:] for line in text.splitlines() if line.startswith("URL="))

    def heal(self, points, *, crc=CRC, size=SIZE, url=None, extra=()):
        self.map.write_bytes(seek_map(points))
        return subprocess.run([NATIVE, "--heal-seek-map", "--cache", str(self.db), "--output", str(self.out),
                               "--release", "5", "--map", str(self.map), "--crc", str(crc), "--size", str(size),
                               "--url", url or self.url(), "--member", MEMBER, *extra],
                              capture_output=True, timeout=30, check=False, stdin=subprocess.DEVNULL)

    def bitrates(self):
        found = {}
        for path in self.out.rglob("*.djt"):
            fields = dict(line.split("=", 1) for line in path.read_text(encoding="utf-8").splitlines() if "=" in line)
            found[fields["TRACKNUMBER"]] = fields.get("BITRATE_KBPS")
        return found

    @staticmethod
    def announced(result):
        return [line for line in result.stdout.decode("utf-8").splitlines() if line.startswith("\x19")]

    def test_playback_measurements_heal_every_resolvable_track(self):
        url = self.url()
        first = self.heal([START1, START2], url=url)
        self.assertEqual(first.returncode, 0, first.stderr)
        self.assertEqual(len(self.announced(first)), 3)
        self.assertEqual(self.bitrates(), {"1": "500", "2": "836", "3": "836"})
        self.assertTrue(all(line.startswith("\x195\t") for line in self.announced(first)))

        # More points (merged with the catalog's): only the tracks that changed are announced.
        second = self.heal([START2, START3], url=url)
        self.assertEqual(second.returncode, 0, second.stderr)
        self.assertEqual(len(self.announced(second)), 2)
        self.assertEqual(self.bitrates(), {"1": "500", "2": "1200", "3": "800"})

        # Nothing new: nothing written, nothing announced.
        third = self.heal([START2, START3], url=url)
        self.assertEqual(third.returncode, 0, third.stderr)
        self.assertEqual(self.announced(third), [])

        # A regeneration (any other publication from the catalog) reaches the same conclusion.
        for path in self.out.rglob("*.djt"):
            path.unlink()
        with closing(ReferencePublisher(executable=NATIVE)) as worker:
            worker.request(self.db, "publish_release", id=5, output=str(self.out), root="")
        self.assertEqual(self.bitrates(), {"1": "500", "2": "1200", "3": "800"})

    def test_other_member_identity_never_changes_the_bitrates(self):
        result = self.heal([START1, START2, START3], crc=CRC ^ 1)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(self.bitrates(), {"1": "836", "2": "836", "3": "836"})

    def test_arguments_fail_closed(self):
        url = self.url()
        self.map.write_bytes(seek_map([START1]))
        good = ["--cache", str(self.db), "--output", str(self.out), "--release", "5", "--map", str(self.map),
                "--crc", str(CRC), "--size", str(SIZE), "--url", url, "--member", MEMBER]
        corrupt = self.root / "corrupt.bin"
        corrupt.write_bytes(seek_map([START1])[:-1] + b"\x00")
        missing = self.root / "missing.sqlite"
        cases = {
            "no arguments": [],
            "missing value": good[:-1],
            "relative cache": ["--cache", "catalog.sqlite"] + good[2:],
            "missing catalog": ["--cache", str(missing)] + good[2:],
            "bad release": good[:5] + ["canary"] + good[6:],
            "bad crc": good[:9] + ["canary"] + good[10:],
            "corrupt map": good[:7] + [str(corrupt)] + good[8:],
            "unknown flag": good + ["--extra", "canary"],
        }
        for name, args in cases.items():
            with self.subTest(name):
                result = subprocess.run([NATIVE, "--heal-seek-map", *args], capture_output=True, timeout=30, stdin=subprocess.DEVNULL,
                                        check=False)
                self.assertNotEqual(result.returncode, 0)
                self.assertNotIn(b"canary", result.stdout + result.stderr)
                self.assertFalse(list(self.out.rglob("*.djt")))
        self.assertFalse(missing.exists())


if __name__ == "__main__":
    unittest.main()
