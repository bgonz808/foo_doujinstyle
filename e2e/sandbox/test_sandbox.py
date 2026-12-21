"""Portable tests of the sandbox runner's lists and reports (no player, no network)."""
from __future__ import annotations

import json
from pathlib import Path
import sqlite3
import tempfile
import unittest

from e2e.sandbox import drops, lists, report


def start(stem: str, microseconds: int, requests: int, link: int = 0, outcome: str = "completed", kind: str = "Whole file") -> dict:
    return {"kind": kind, "outcome": outcome, "value": str(microseconds), "requests": str(requests), "bytes": "0",
            "stages": f"{link},0,0,0,0,0,0,0", "reference": f"C:\\tracks\\2024\\{stem}.djt", "category": "Start known"}


def request(megabytes: float, category: str = "New connection") -> dict:
    return {"kind": "Request", "outcome": "completed", "value": "1", "requests": "0", "bytes": str(int(megabytes * report.MIB)),
            "stages": "", "reference": "", "category": category}


class Lists(unittest.TestCase):
    library = {"12": ["12-a", "12-b", "12-c"], "7": ["7-only"], "300": ["300-a", "300-b"], "45": ["45-a", "45-b", "45-c", "45-d"]}

    def test_a_seed_gives_the_same_list_and_another_seed_another(self):
        first = lists.choose(self.library, 5, 3)
        self.assertEqual(first, lists.choose(dict(reversed(list(self.library.items()))), 5, 3))
        self.assertNotEqual([a.release for a in first], [a.release for a in lists.choose(self.library, 6, 3)])

    def test_each_album_plays_its_first_track_then_another(self):
        for album in lists.choose(self.library, 5, 4):
            tracks = self.library[album.release]
            self.assertEqual(album.play[0], tracks[0])
            self.assertEqual(len(album.play), 1 if len(tracks) == 1 else 2)
            self.assertTrue(all(stem in tracks[1:] for stem in album.play[1:]))

    def test_tracks_play_in_disc_then_track_order(self):
        texts = {"9-x": "DISCNUMBER=2\nTRACKNUMBER=1\n", "9-y": "DISCNUMBER=1\nTRACKNUMBER=10/12\n", "9-z": "DISCNUMBER=1\nTRACKNUMBER=2\n"}
        self.assertEqual(lists.playing_order(texts), ["9-z", "9-y", "9-x"])

    def test_the_starting_state_has_no_healed_fields(self):
        content = b"DOUJIN-TRACK 1\nMEMBER=a.flac\nMEMBER_AT=65:16\nFILENAME=a.flac\n"
        self.assertEqual(lists.without_healed_fields(content), b"DOUJIN-TRACK 1\nMEMBER=a.flac\nFILENAME=a.flac\n")
        self.assertEqual(lists.release_of("17024-abc.djt"), "17024")


class Reports(unittest.TestCase):
    def test_a_run_is_summarised(self):
        rows = [start("1-a", 400_000, 1), start("1-b", 900_000, 2, link=300_000), start("2-a", 3_000_000, 4),
                start("3-a", 9_000_000, 0, outcome="cancelled"), request(2), request(3, "Streamed")]
        summary = report.summarise(rows)
        self.assertEqual((summary.starts, summary.outcomes), (4, {"completed": 3, "cancelled": 1}))
        self.assertEqual((summary.median_us, summary.worst_us, summary.median_after_link_us), (900_000, 3_000_000, 600_000))
        self.assertEqual(summary.bands, {"<=0.5s": 1, "<=1s": 1, "<=5s": 1})
        self.assertEqual((summary.requests, summary.megabytes, summary.streams, summary.median_requests), (2, 5.0, 1, 2))
        self.assertIn("cancelled 1", summary.lines()[0])

    def test_a_run_with_no_completed_start_still_reports(self):
        summary = report.summarise([start("1-a", 5_000_000, 0, outcome="failed")])
        self.assertIsNone(summary.median_us)
        self.assertEqual(len(summary.lines()), 2)

    def test_two_runs_are_compared_by_track_and_position(self):
        first = [start("1-a", 700_000, 2, link=100_000), start("1-b", 100_000, 1), start("2-a", 650_000, 2), start("2-b", 50_000, 1)]
        second = [start("1-a", 500_000, 1, link=100_000), start("1-b", 300_000, 1), start("2-a", 450_000, 1), start("2-b", 60_000, 1)]
        pairs = {p.group: p for p in report.pair(first, second, [["1-a", "1-b"], ["2-a", "2-b"], ["3-a"]])}
        opening, following = pairs["first track of its album"], pairs["a following track"]
        self.assertEqual((opening.count, opening.median_a_us, opening.median_b_us, opening.slower), (2, 625_000, 425_000, 0))
        self.assertEqual((opening.median_requests_a, opening.median_requests_b), (2, 1))
        # 100 -> 300 ms is slower; 50 -> 60 ms is within the margin.
        self.assertEqual((following.count, following.slower), (2, 1))

    def test_a_track_started_twice_counts_its_first_completed_start(self):
        rows = [start("1-a", 9_000_000, 0, outcome="cancelled"), start("1-a", 800_000, 2), start("1-a", 5_000, 0)]
        self.assertEqual(report.first_starts(rows), {"1-a": (800_000, 2)})


class Drops(unittest.TestCase):
    address = "https://doujinstyle.com/?p=search&source=1&type=blanket&result=x&page=0"

    def data(self, folder: Path) -> None:
        (folder / "Tracks" / "2024").mkdir(parents=True)
        (folder / "Artwork").mkdir()
        for name in ("5-" + "a" * 24 + ".djt", "50-" + "b" * 24 + ".djt"):
            (folder / "Tracks" / "2024" / name).write_bytes(b"x")
        for name in ("5.jpg", "5-page.img", "50.jpg", "site-icon.img"):
            (folder / "Artwork" / name).write_bytes(b"x")
        (folder / "site-requests.tsv").write_bytes(b"old rows\n")
        db = sqlite3.connect(folder / "doujin.sqlite")
        db.executescript("""
            CREATE TABLE pages(url TEXT PRIMARY KEY, snapshot TEXT, fetched INTEGER);
            CREATE TABLE releases(id INTEGER PRIMARY KEY, listing TEXT);
            CREATE TABLE copies(id INTEGER PRIMARY KEY, destination TEXT);
            CREATE TABLE release_copies(release_id INTEGER, copy_id INTEGER, current INTEGER);
            CREATE TABLE published_references(root TEXT, filename TEXT, path TEXT);
            CREATE TABLE site_allowance(kind TEXT PRIMARY KEY, credit INTEGER);
            INSERT INTO releases VALUES (5,'{}'),(50,'{}');
            INSERT INTO copies VALUES (1,'a'),(2,'b'),(3,'shared');
            INSERT INTO release_copies VALUES (5,1,1),(50,2,1),(5,3,1),(50,3,1);
            INSERT INTO published_references VALUES ('r','5-aaaa.djt','2024/5-aaaa.djt'),('r','50-bbbb.djt','2024/50-bbbb.djt');
            INSERT INTO site_allowance VALUES ('lookup', 1);
        """)
        db.execute("INSERT INTO pages VALUES (?,?,1)", (self.address, json.dumps({"releases": [{"id": 5}]})))
        db.commit()
        db.close()

    def test_a_fixture_loses_the_listed_releases_and_nothing_else(self):
        with tempfile.TemporaryDirectory() as temporary:
            folder = Path(temporary)
            self.data(folder)
            self.assertEqual(drops.releases_listed(folder / "doujin.sqlite", self.address), [5])
            self.assertEqual(drops.take_out(folder, self.address, [5]), 3)
            db = sqlite3.connect(folder / "doujin.sqlite")
            self.assertEqual([row[0] for row in db.execute("SELECT id FROM releases")], [50])
            self.assertEqual(sorted(row[0] for row in db.execute("SELECT id FROM copies")), [2, 3])   # 3 still serves release 50
            self.assertEqual([row[0] for row in db.execute("SELECT filename FROM published_references")], ["50-bbbb.djt"])
            self.assertEqual(db.execute("SELECT count(*) FROM pages").fetchone()[0], 0)
            self.assertEqual(db.execute("SELECT count(*) FROM site_allowance").fetchone()[0], 0)
            db.close()
            self.assertEqual(sorted(path.name for path in (folder / "Artwork").iterdir()), ["50.jpg", "site-icon.img"])
            self.assertEqual([path.name[:3] for path in (folder / "Tracks").rglob("*.djt")], ["50-"])
            self.assertEqual((folder / "site-requests.tsv").read_bytes(), b"")

    def test_a_pass_is_summed_from_its_rows_of_the_request_record(self):
        rows = ["1000\t5\tplayer\t1\tlist page\tGET\t200\t0\t9\t/?p=search",
                "2000\t5\tworker\t2\trelease page\tGET\t200\t0\t9\t/?p=page\t1\t1\t1",
                "2500\t5\tworker\t2\tlookup\tPOST\t302\t0\t0\t/\t0\t0\t1",
                "2600\t5\tworker\t2\tpicture\tGET\t304\t0\t0\t/thumbs/5.jpg\t0\t0\t0",
                "2700\t5\tworker\t2\tlookup\tPOST\t0\t12030\t0\t/\t0\t0\t1",
                "2800\t40\tworker\t2\tlookup job\t-\t0\t0\t0\trelease 5: waited 1 ms",
                "2900\t0\tworker\t2\tnot asked\t-\t0\t0\t0\tpicture still fresh",
                "not a row"]
        told = drops.asked(rows)
        self.assertEqual(told.requests, 5)
        self.assertEqual(told.by_kind, {"list page": 1, "release page": 1, "lookup": 2, "picture": 1})
        self.assertEqual((told.refused, told.connections, told.not_modified, told.named_page), (1, 1, 1, 3))
        self.assertEqual(told.not_asked, {"picture still fresh": 1})
        self.assertAlmostEqual(told.spread_seconds, 0.7)
        self.assertIsNone(drops.asked(rows[:1]).named_page)   # a build that does not record it


if __name__ == "__main__":
    unittest.main()
