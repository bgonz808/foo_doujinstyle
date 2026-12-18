"""Portable tests of the sandbox runner's lists and reports (no player, no network)."""
from __future__ import annotations

import unittest

from e2e.sandbox import lists, report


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


if __name__ == "__main__":
    unittest.main()
